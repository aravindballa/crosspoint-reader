#include "ReadwiseClient.h"

#include <Arduino.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <SecureHttpClient.h>
#include <ZipStoreWriter.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "HttpDownloader.h"
#include "ReadwiseCredentialStore.h"
#include "util/StringUtils.h"

namespace {

constexpr char AUTH_URL[] = "https://readwise.io/api/v2/auth/";
constexpr char LIST_URL[] = "https://readwise.io/api/v3/list/";
constexpr uint32_t MIN_FREE_FOR_TLS = 35000;
constexpr uint32_t MIN_BLOCK_FOR_TLS = 20000;

constexpr char MIME_TYPE[] = "application/epub+zip";
constexpr char CONTAINER_XML[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">\n"
    "  <rootfiles>\n"
    "    <rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/>\n"
    "  </rootfiles>\n"
    "</container>";
constexpr char CHAPTER_CSS[] =
    "body{font-family:Georgia,serif;font-size:1em;line-height:1.5;margin:1em;color:#111;}\n"
    "h1{font-size:1.6em;margin:0 0 0.4em;}\n"
    ".byline{font-style:italic;color:#444;margin:0 0 1.2em;}\n"
    "img{max-width:100%;height:auto;}\n";

bool insufficientHeap() {
  const uint32_t freeHeap = ESP.getFreeHeap();
  const uint32_t maxAlloc = ESP.getMaxAllocHeap();
  if (freeHeap < MIN_FREE_FOR_TLS || maxAlloc < MIN_BLOCK_FOR_TLS) {
    LOG_ERR("RWISE", "Low heap for TLS: free=%u max=%u", freeHeap, maxAlloc);
    return true;
  }
  return false;
}

bool isSkipCategory(const char* category) {
  return strcmp(category, "highlight") == 0 || strcmp(category, "note") == 0 || strcmp(category, "video") == 0 ||
         strcmp(category, "tweet") == 0 || strcmp(category, "pdf") == 0;
}

bool urlEncode(const char* in, char* out, size_t outLen) {
  size_t used = 0;
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(in); *p; ++p) {
    const unsigned char c = *p;
    const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
                            c == '_' || c == '.' || c == '~';
    if (unreserved) {
      if (used + 1 >= outLen) {
        return false;
      }
      out[used++] = static_cast<char>(c);
    } else {
      if (used + 4 >= outLen) {
        return false;
      }
      static constexpr char hex[] = "0123456789ABCDEF";
      out[used++] = '%';
      out[used++] = hex[c >> 4];
      out[used++] = hex[c & 0x0F];
    }
  }
  out[used] = '\0';
  return true;
}

bool isVoidTag(const char* name) {
  return strcmp(name, "area") == 0 || strcmp(name, "base") == 0 || strcmp(name, "br") == 0 ||
         strcmp(name, "col") == 0 || strcmp(name, "embed") == 0 || strcmp(name, "hr") == 0 ||
         strcmp(name, "img") == 0 || strcmp(name, "input") == 0 || strcmp(name, "link") == 0 ||
         strcmp(name, "meta") == 0 || strcmp(name, "param") == 0 || strcmp(name, "source") == 0 ||
         strcmp(name, "track") == 0 || strcmp(name, "wbr") == 0;
}

bool writeAll(HalFile& file, const char* data, size_t len) { return file.write(data, len) == len; }

bool writeXmlEscaped(HalFile& file, const char* in) {
  while (*in) {
    const char* rep = nullptr;
    switch (*in) {
      case '&':
        rep = "&amp;";
        break;
      case '<':
        rep = "&lt;";
        break;
      case '>':
        rep = "&gt;";
        break;
      case '"':
        rep = "&quot;";
        break;
      default:
        break;
    }
    if (rep) {
      if (!writeAll(file, rep, strlen(rep))) {
        return false;
      }
    } else if (!writeAll(file, in, 1)) {
      return false;
    }
    ++in;
  }
  return true;
}

bool isWrapperTag(const char* name) {
  return strcmp(name, "html") == 0 || strcmp(name, "head") == 0 || strcmp(name, "body") == 0;
}

void lowerTagName(const char* tagBuf, size_t tagBufLen, char* name, size_t nameLen) {
  name[0] = '\0';
  if (nameLen == 0 || tagBufLen < 2 || tagBuf[0] != '<') {
    return;
  }
  size_t i = 1;
  if (tagBuf[i] == '/') {
    ++i;
  }
  size_t n = 0;
  for (; i < tagBufLen && n + 1 < nameLen; ++i) {
    const char c = tagBuf[i];
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
      name[n++] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    } else {
      break;
    }
  }
  name[n] = '\0';
}

// Copy HTML into an XHTML body, closing void tags so Expat can parse the chapter.
bool copyHtmlAsXhtml(HalFile& in, HalFile& out) {
  enum class State : uint8_t { TEXT, TAG };
  State state = State::TEXT;
  char tagBuf[96];
  size_t tagBufLen = 0;
  bool skipHead = false;
  uint8_t inBuf[128];
  char outBuf[64];
  size_t outLen = 0;

  auto flush = [&]() -> bool {
    if (outLen == 0) {
      return true;
    }
    if (!writeAll(out, outBuf, outLen)) {
      return false;
    }
    outLen = 0;
    return true;
  };
  auto put = [&](char c) -> bool {
    if (outLen == sizeof(outBuf) && !flush()) {
      return false;
    }
    outBuf[outLen++] = c;
    return true;
  };
  auto putRange = [&](const char* s, size_t n) -> bool {
    for (size_t i = 0; i < n; ++i) {
      if (!put(s[i])) {
        return false;
      }
    }
    return true;
  };

  while (in.available()) {
    const int n = in.read(inBuf, sizeof(inBuf));
    if (n <= 0) {
      break;
    }
    for (int i = 0; i < n; ++i) {
      const char c = static_cast<char>(inBuf[i]);
      if (state == State::TEXT) {
        if (c == '<') {
          state = State::TAG;
          tagBuf[0] = '<';
          tagBufLen = 1;
        } else if (!skipHead && !put(c)) {
          return false;
        }
        continue;
      }
      if (tagBufLen + 1 < sizeof(tagBuf)) {
        tagBuf[tagBufLen++] = c;
      }
      if (c != '>') {
        continue;
      }
      char name[16];
      lowerTagName(tagBuf, tagBufLen, name, sizeof(name));
      const bool closing = tagBufLen > 1 && tagBuf[1] == '/';
      const bool piOrDecl = tagBufLen > 1 && (tagBuf[1] == '!' || tagBuf[1] == '?');
      const bool wrapper = isWrapperTag(name);
      if (strcmp(name, "head") == 0) {
        skipHead = !closing;
      }
      const bool drop = skipHead || wrapper || piOrDecl;
      if (!drop) {
        bool slashSeen = false;
        for (size_t t = 1; t < tagBufLen; ++t) {
          if (tagBuf[t] == '/') {
            slashSeen = true;
          }
        }
        if (!slashSeen && isVoidTag(name)) {
          if (!putRange(tagBuf, tagBufLen - 1) || !putRange(" />", 3)) {
            return false;
          }
        } else if (!putRange(tagBuf, tagBufLen)) {
          return false;
        }
      }
      state = State::TEXT;
      tagBufLen = 0;
    }
  }
  return flush();
}

bool writeZipBytes(void* ctx, const uint8_t* data, size_t len) {
  auto* file = static_cast<HalFile*>(ctx);
  return file->write(data, len) == len;
}

bool addStoredFile(ZipStoreWriter& zip, const char* zipName, const char* path) {
  HalFile in;
  if (!Storage.openFileForRead("RWISE", path, in)) {
    LOG_ERR("RWISE", "open %s failed", path);
    return false;
  }
  uint8_t buf[256];
  uint32_t crc = 0;
  uint32_t size = 0;
  while (in.available()) {
    const int n = in.read(buf, sizeof(buf));
    if (n <= 0) {
      break;
    }
    crc = ZipStoreWriter::crc32(crc, buf, static_cast<size_t>(n));
    size += static_cast<uint32_t>(n);
  }
  in.close();
  if (!zip.beginStored(zipName, crc, size)) {
    return false;
  }
  if (size == 0) {
    return true;
  }
  if (!Storage.openFileForRead("RWISE", path, in)) {
    return false;
  }
  uint32_t copied = 0;
  while (copied < size) {
    const int n = in.read(buf, sizeof(buf));
    if (n <= 0) {
      break;
    }
    if (!zip.writePayload(buf, static_cast<size_t>(n))) {
      in.close();
      return false;
    }
    copied += static_cast<uint32_t>(n);
  }
  in.close();
  return copied == size;
}

}  // namespace

ReadwiseClient::Error ReadwiseClient::checkAuth() {
  if (!READWISE_STORE.hasConfig()) {
    return NO_CONFIG;
  }
  if (insufficientHeap()) {
    return NETWORK_ERROR;
  }
  freeink::SecureHttpClient http;
  http.setTimeout(60000);
  http.setInsecure();
  if (!http.begin(AUTH_URL)) {
    LOG_ERR("RWISE", "auth begin failed");
    return NETWORK_ERROR;
  }
  http.setUserAgent("CrossPoint-ESP32-" CROSSPOINT_VERSION);
  http.addHeader("Authorization", std::string("Token ") + READWISE_STORE.getApiKey());
  const int code = http.GET();
  http.end();
  LOG_DBG("RWISE", "auth HTTP %d", code);
  if (code == 204 || (code >= 200 && code < 300)) {
    return OK;
  }
  if (code == 401 || code == 403) {
    return AUTH_FAILED;
  }
  return NETWORK_ERROR;
}

ReadwiseClient::Error ReadwiseClient::fetchListPage(const char* pageCursor, ReadwiseListParser& parser,
                                                    bool* cancelFlag) {
  if (!READWISE_STORE.hasConfig()) {
    return NO_CONFIG;
  }
  if (insufficientHeap()) {
    return NETWORK_ERROR;
  }
  parser.reset();
  char encodedTag[96];
  if (!urlEncode(READWISE_STORE.getTag().c_str(), encodedTag, sizeof(encodedTag))) {
    return NETWORK_ERROR;
  }
  auto url = makeUniqueNoThrow<char[]>(512);
  if (!url) {
    LOG_ERR("RWISE", "OOM: list URL");
    return NETWORK_ERROR;
  }
  int n = snprintf(url.get(), 512, "%s?tag=%s&withRawSourceUrl=true&limit=%d", LIST_URL, encodedTag,
                   ReadwiseListParser::MAX_DOCS);
  if (n < 0 || static_cast<size_t>(n) >= 512) {
    return NETWORK_ERROR;
  }
  if (pageCursor && pageCursor[0]) {
    char encodedCursor[192];
    if (!urlEncode(pageCursor, encodedCursor, sizeof(encodedCursor))) {
      return NETWORK_ERROR;
    }
    const int used = n;
    n = snprintf(url.get() + used, 512 - static_cast<size_t>(used), "&pageCursor=%s", encodedCursor);
    if (n < 0 || static_cast<size_t>(used) + static_cast<size_t>(n) >= 512) {
      return NETWORK_ERROR;
    }
  }

  const bool ok = HttpDownloader::fetchUrl(
      url.get(),
      [&parser, cancelFlag](const uint8_t* data, size_t len) {
        if (cancelFlag && *cancelFlag) {
          return false;
        }
        parser.feed(reinterpret_cast<const char*>(data), len);
        return !parser.hasError();
      },
      "", "", READWISE_STORE.getApiKey());
  if (cancelFlag && *cancelFlag) {
    return ABORTED;
  }
  if (!ok || parser.hasError()) {
    LOG_ERR("RWISE", "list fetch failed");
    return ok ? PARSE_ERROR : NETWORK_ERROR;
  }
  return OK;
}

bool ReadwiseClient::shouldSkip(const ReadwiseListParser::Document& doc) {
  if (doc.parentId[0] != '\0') {
    return true;
  }
  return isSkipCategory(doc.category);
}

const char* ReadwiseClient::errorString(Error err) {
  switch (err) {
    case OK:
      return "ok";
    case NO_CONFIG:
      return "missing config";
    case AUTH_FAILED:
      return "auth failed";
    case NETWORK_ERROR:
      return "network";
    case PARSE_ERROR:
      return "parse";
    case FILE_ERROR:
      return "file";
    case ABORTED:
      return "aborted";
    case SKIPPED:
      return "skipped";
    case EXISTS:
      return "exists";
  }
  return "error";
}

namespace {

bool writeMetaFileFailed() {
  Storage.remove(ReadwiseClient::META_TMP);
  return false;
}

bool writeOpfFile(const ReadwiseListParser::Document& doc) {
  const char* title = doc.title[0] ? doc.title : "Untitled";
  const char* author = doc.author[0] ? doc.author : "Unknown";
  if (Storage.exists(ReadwiseClient::META_TMP)) {
    Storage.remove(ReadwiseClient::META_TMP);
  }
  HalFile out;
  if (!Storage.openFileForWrite("RWISE", ReadwiseClient::META_TMP, out)) {
    return false;
  }
  static constexpr char kOpfHead[] =
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
      "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" unique-identifier=\"uid\">\n"
      "  <metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">\n"
      "    <dc:identifier id=\"uid\">readwise-";
  static constexpr char kOpfMid[] = "</dc:identifier>\n    <dc:title>";
  static constexpr char kOpfCreator[] = "</dc:title>\n    <dc:creator>";
  static constexpr char kOpfTail[] =
      "</dc:creator>\n    <dc:language>en</dc:language>\n  </metadata>\n"
      "  <manifest>\n"
      "    <item id=\"nav\" href=\"nav.xhtml\" media-type=\"application/xhtml+xml\" properties=\"nav\"/>\n"
      "    <item id=\"css\" href=\"style.css\" media-type=\"text/css\"/>\n"
      "    <item id=\"chapter1\" href=\"chapter1.xhtml\" media-type=\"application/xhtml+xml\"/>\n"
      "  </manifest>\n  <spine><itemref idref=\"chapter1\"/></spine>\n</package>";
  const bool ok = writeAll(out, kOpfHead, sizeof(kOpfHead) - 1) && writeXmlEscaped(out, doc.id) &&
                  writeAll(out, kOpfMid, sizeof(kOpfMid) - 1) && writeXmlEscaped(out, title) &&
                  writeAll(out, kOpfCreator, sizeof(kOpfCreator) - 1) && writeXmlEscaped(out, author) &&
                  writeAll(out, kOpfTail, sizeof(kOpfTail) - 1);
  out.close();
  return ok || writeMetaFileFailed();
}

bool writeNavFile(const ReadwiseListParser::Document& doc) {
  const char* title = doc.title[0] ? doc.title : "Untitled";
  if (Storage.exists(ReadwiseClient::META_TMP)) {
    Storage.remove(ReadwiseClient::META_TMP);
  }
  HalFile out;
  if (!Storage.openFileForWrite("RWISE", ReadwiseClient::META_TMP, out)) {
    return false;
  }
  static constexpr char kNavHead[] =
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
      "<html xmlns=\"http://www.w3.org/1999/xhtml\" xmlns:epub=\"http://www.idpf.org/2007/ops\">\n"
      "<head><title>";
  static constexpr char kNavMid[] = "</title></head>\n<body><nav epub:type=\"toc\"><ol><li><a href=\"chapter1.xhtml\">";
  static constexpr char kNavTail[] = "</a></li></ol></nav></body></html>";
  const bool ok = writeAll(out, kNavHead, sizeof(kNavHead) - 1) && writeXmlEscaped(out, title) &&
                  writeAll(out, kNavMid, sizeof(kNavMid) - 1) && writeXmlEscaped(out, title) &&
                  writeAll(out, kNavTail, sizeof(kNavTail) - 1);
  out.close();
  return ok || writeMetaFileFailed();
}

bool buildChapterFile(const ReadwiseListParser::Document& doc) {
  const char* title = doc.title[0] ? doc.title : "Untitled";
  const char* author = doc.author[0] ? doc.author : "Unknown";
  if (Storage.exists(ReadwiseClient::CHAPTER_TMP)) {
    Storage.remove(ReadwiseClient::CHAPTER_TMP);
  }
  HalFile out;
  if (!Storage.openFileForWrite("RWISE", ReadwiseClient::CHAPTER_TMP, out)) {
    return false;
  }
  static constexpr char kHead[] =
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
      "<!DOCTYPE html>\n"
      "<html xmlns=\"http://www.w3.org/1999/xhtml\">\n"
      "<head><title>";
  static constexpr char kAfterTitle[] =
      "</title>\n<link rel=\"stylesheet\" type=\"text/css\" href=\"style.css\"/>\n"
      "</head>\n<body>\n<h1>";
  static constexpr char kAfterH1[] = "</h1>\n<p class=\"byline\">";
  static constexpr char kAfterByline[] = "</p>\n";
  if (!writeAll(out, kHead, sizeof(kHead) - 1) || !writeXmlEscaped(out, title) ||
      !writeAll(out, kAfterTitle, sizeof(kAfterTitle) - 1) || !writeXmlEscaped(out, title) ||
      !writeAll(out, kAfterH1, sizeof(kAfterH1) - 1) || !writeXmlEscaped(out, author) ||
      !writeAll(out, kAfterByline, sizeof(kAfterByline) - 1)) {
    out.close();
    Storage.remove(ReadwiseClient::CHAPTER_TMP);
    return false;
  }
  HalFile in;
  if (!Storage.openFileForRead("RWISE", ReadwiseClient::HTML_TMP, in)) {
    out.close();
    Storage.remove(ReadwiseClient::CHAPTER_TMP);
    return false;
  }
  const bool copied = copyHtmlAsXhtml(in, out);
  in.close();
  static constexpr char footer[] = "\n</body>\n</html>\n";
  if (!copied || !writeAll(out, footer, sizeof(footer) - 1)) {
    out.close();
    Storage.remove(ReadwiseClient::CHAPTER_TMP);
    return false;
  }
  out.close();
  return true;
}

bool writeArticleEpub(const char* destPath, const ReadwiseListParser::Document& doc) {
  if (!buildChapterFile(doc)) {
    return false;
  }
  if (Storage.exists(destPath)) {
    Storage.remove(destPath);
  }
  HalFile out;
  if (!Storage.openFileForWrite("RWISE", destPath, out)) {
    return false;
  }
  ZipStoreWriter zip({&out, writeZipBytes});
  bool ok =
      zip.add("mimetype", reinterpret_cast<const uint8_t*>(MIME_TYPE), sizeof(MIME_TYPE) - 1) &&
      zip.add("META-INF/container.xml", reinterpret_cast<const uint8_t*>(CONTAINER_XML), sizeof(CONTAINER_XML) - 1) &&
      zip.add("OEBPS/style.css", reinterpret_cast<const uint8_t*>(CHAPTER_CSS), sizeof(CHAPTER_CSS) - 1);
  if (ok) {
    ok = writeNavFile(doc) && addStoredFile(zip, "OEBPS/nav.xhtml", ReadwiseClient::META_TMP);
  }
  if (ok) {
    ok = writeOpfFile(doc) && addStoredFile(zip, "OEBPS/content.opf", ReadwiseClient::META_TMP);
  }
  ok = ok && addStoredFile(zip, "OEBPS/chapter1.xhtml", ReadwiseClient::CHAPTER_TMP) && zip.finish();
  out.close();
  Storage.remove(ReadwiseClient::CHAPTER_TMP);
  Storage.remove(ReadwiseClient::HTML_TMP);
  Storage.remove(ReadwiseClient::META_TMP);
  if (!ok) {
    Storage.remove(destPath);
  }
  return ok;
}

bool fetchHtmlContent(const char* id, bool* cancelFlag) {
  if (Storage.exists(ReadwiseClient::HTML_TMP)) {
    Storage.remove(ReadwiseClient::HTML_TMP);
  }
  HalFile htmlFile;
  if (!Storage.openFileForWrite("RWISE", ReadwiseClient::HTML_TMP, htmlFile)) {
    return false;
  }
  auto extractor = makeUniqueNoThrow<ReadwiseHtmlExtractor>();
  if (!extractor) {
    LOG_ERR("RWISE", "OOM: html extractor");
    htmlFile.close();
    Storage.remove(ReadwiseClient::HTML_TMP);
    return false;
  }
  extractor->setSink({&htmlFile, [](void* ctx, const char* data, size_t len) {
                        return static_cast<HalFile*>(ctx)->write(data, len) == len;
                      }});
  char encodedId[80];
  if (!urlEncode(id, encodedId, sizeof(encodedId))) {
    htmlFile.close();
    Storage.remove(ReadwiseClient::HTML_TMP);
    return false;
  }
  char url[160];
  snprintf(url, sizeof(url), "%s?id=%s&withHtmlContent=true", LIST_URL, encodedId);
  const bool ok = HttpDownloader::fetchUrl(
      url,
      [&extractor, cancelFlag](const uint8_t* data, size_t len) {
        if (cancelFlag && *cancelFlag) {
          return false;
        }
        extractor->feed(reinterpret_cast<const char*>(data), len);
        return !extractor->hasError() && !extractor->writeFailed();
      },
      "", "", READWISE_STORE.getApiKey());
  htmlFile.close();
  if (!ok || extractor->writeFailed() || extractor->hasError()) {
    Storage.remove(ReadwiseClient::HTML_TMP);
    return false;
  }
  return true;
}

void makeDestPath(char* dest, size_t destLen, const ReadwiseListParser::Document& doc) {
  const char* title = doc.title[0] ? doc.title : "untitled";
  const std::string base = StringUtils::sanitizeFilename(title, 60);
  snprintf(dest, destLen, "%s/%s-%s.epub", ReadwiseClient::DEST_DIR, base.c_str(), doc.id);
}

}  // namespace

ReadwiseClient::Error ReadwiseClient::exportDocument(const ReadwiseListParser::Document& doc, bool* cancelFlag) {
  if (shouldSkip(doc)) {
    LOG_DBG("RWISE", "skip %s (%s)", doc.id, doc.category);
    return SKIPPED;
  }
  if (!Storage.exists(DEST_DIR) && !Storage.mkdir(DEST_DIR)) {
    LOG_ERR("RWISE", "mkdir %s failed", DEST_DIR);
    return FILE_ERROR;
  }
  char dest[180];
  makeDestPath(dest, sizeof(dest), doc);
  if (Storage.exists(dest)) {
    LOG_DBG("RWISE", "exists %s", dest);
    return EXISTS;
  }

  if (strcmp(doc.category, "epub") == 0 && doc.rawSourceUrl[0] != '\0') {
    const auto result = HttpDownloader::downloadToFile(doc.rawSourceUrl, dest, nullptr, cancelFlag);
    if (result == HttpDownloader::ABORTED) {
      return ABORTED;
    }
    if (result != HttpDownloader::OK) {
      LOG_ERR("RWISE", "epub download failed for %s", doc.id);
      return NETWORK_ERROR;
    }
    return OK;
  }

  if (!fetchHtmlContent(doc.id, cancelFlag)) {
    if (cancelFlag && *cancelFlag) {
      return ABORTED;
    }
    LOG_ERR("RWISE", "html fetch failed for %s", doc.id);
    return NETWORK_ERROR;
  }
  if (cancelFlag && *cancelFlag) {
    Storage.remove(ReadwiseClient::HTML_TMP);
    return ABORTED;
  }
  if (!writeArticleEpub(dest, doc)) {
    LOG_ERR("RWISE", "epub wrap failed for %s", doc.id);
    return FILE_ERROR;
  }
  return OK;
}
