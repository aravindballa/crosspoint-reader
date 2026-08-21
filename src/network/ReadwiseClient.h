#pragma once

#include <ReadwiseListParser.h>

#include <cstddef>
#include <cstdint>

class ReadwiseClient {
 public:
  enum Error {
    OK = 0,
    NO_CONFIG,
    AUTH_FAILED,
    NETWORK_ERROR,
    PARSE_ERROR,
    FILE_ERROR,
    ABORTED,
    SKIPPED,
    EXISTS,
  };

  static constexpr const char* DEST_DIR = "/Readwise";
  static constexpr const char* HTML_TMP = "/.crosspoint/readwise_html.tmp";
  static constexpr const char* CHAPTER_TMP = "/.crosspoint/readwise_chapter.tmp";
  static constexpr const char* META_TMP = "/.crosspoint/readwise_meta.tmp";

  static Error checkAuth();
  static Error fetchListPage(const char* pageCursor, ReadwiseListParser& parser, bool* cancelFlag = nullptr);
  static Error exportDocument(const ReadwiseListParser::Document& doc, bool* cancelFlag = nullptr);
  static bool shouldSkip(const ReadwiseListParser::Document& doc);

  static const char* errorString(Error err);
};
