#pragma once

#include <cstddef>
#include <cstdint>

#include "StreamingJsonParser.h"

// Streaming parser for GET https://readwise.io/api/v3/list/ JSON.
// Keeps one page of document metadata in fixed buffers (no heap). Optional
// html_content is streamed through onHtml so the body never sits in RAM.
class ReadwiseListParser {
 public:
  static constexpr int MAX_DOCS = 8;
  static constexpr size_t ID_LEN = 40;
  static constexpr size_t TITLE_LEN = 96;
  static constexpr size_t AUTHOR_LEN = 48;
  static constexpr size_t CATEGORY_LEN = 16;
  static constexpr size_t URL_LEN = 768;
  static constexpr size_t CURSOR_LEN = 128;

  struct Document {
    char id[ID_LEN];
    char title[TITLE_LEN];
    char author[AUTHOR_LEN];
    char category[CATEGORY_LEN];
    char parentId[ID_LEN];
    char rawSourceUrl[URL_LEN];
  };

  struct HtmlSink {
    void* ctx = nullptr;
    bool (*write)(void* ctx, const char* data, size_t len) = nullptr;
  };

  ReadwiseListParser();

  void reset();
  void setHtmlSink(HtmlSink sink);
  void feed(const char* data, size_t len);

  bool hasError() const;
  int documentCount() const { return count; }
  const Document& document(int i) const { return docs[i]; }
  const char* nextPageCursor() const { return nextCursor; }
  int totalCount() const { return listedTotal; }
  bool htmlWriteFailed() const { return htmlFailed; }

 private:
  enum class Position : uint8_t { TOP, IN_RESULTS, IN_DOC };
  enum class LastKey : uint8_t {
    NONE,
    COUNT,
    NEXT_CURSOR,
    RESULTS,
    ID,
    TITLE,
    AUTHOR,
    CATEGORY,
    PARENT_ID,
    RAW_SOURCE_URL,
    HTML_CONTENT,
    OTHER,
  };

  static void sOnKey(void* ctx, const char* key, size_t len);
  static void sOnStringChunk(void* ctx, const char* data, size_t len);
  static void sOnStringEnd(void* ctx);
  static void sOnNumber(void* ctx, const char* value, size_t len);
  static void sOnNull(void* ctx);
  static void sOnObjectStart(void* ctx);
  static void sOnObjectEnd(void* ctx);
  static void sOnArrayStart(void* ctx);
  static void sOnArrayEnd(void* ctx);

  void appendField(char* dest, size_t destSize, size_t& used, const char* data, size_t len);
  Document* currentDoc();

  StreamingJsonParser parser;
  HtmlSink htmlSink;
  Document docs[MAX_DOCS];
  int count;
  int listedTotal;
  char nextCursor[CURSOR_LEN];
  size_t nextCursorUsed;
  Position position;
  LastKey lastKey;
  uint8_t depth;
  uint8_t resultsDepth;
  uint8_t docDepth;
  uint8_t skipDepth;
  size_t fieldUsed;
  bool htmlFailed;
};

// Streams html_content from a list-by-id response without the 8-document
// metadata table (that table is ~8KB and belongs on the heap during paging).
class ReadwiseHtmlExtractor {
 public:
  using HtmlSink = ReadwiseListParser::HtmlSink;

  ReadwiseHtmlExtractor();
  void reset();
  void setSink(HtmlSink sink);
  void feed(const char* data, size_t len);
  bool hasError() const;
  bool writeFailed() const { return failed; }

 private:
  enum class LastKey : uint8_t { NONE, HTML, OTHER };

  static void sOnKey(void* ctx, const char* key, size_t len);
  static void sOnStringChunk(void* ctx, const char* data, size_t len);
  static void sOnStringEnd(void* ctx);

  StreamingJsonParser parser;
  HtmlSink sink;
  LastKey lastKey;
  bool failed;
};
