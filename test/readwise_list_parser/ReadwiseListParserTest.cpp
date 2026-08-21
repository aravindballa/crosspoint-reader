#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

#include "lib/JsonParser/ReadwiseListParser.h"
#include "lib/JsonParser/StreamingJsonParser.h"

namespace {

struct ChunkCtx {
  std::string value;
  int ends = 0;
};

void onKey(void* ctx, const char* key, size_t len) {
  static_cast<ChunkCtx*>(ctx)->value.append("K:").append(key, len).push_back(';');
}
void onChunk(void* ctx, const char* data, size_t len) { static_cast<ChunkCtx*>(ctx)->value.append(data, len); }
void onEnd(void* ctx) { static_cast<ChunkCtx*>(ctx)->ends++; }

}  // namespace

TEST(StreamingJsonParser, StringChunksLongValue) {
  std::string longVal(StreamingJsonParser::TOKEN_BUF_SIZE + 200, 'a');
  std::string json = std::string(R"({"body": ")") + longVal + R"("})";
  ChunkCtx ctx;
  StreamingJsonParser parser(JsonCallbacks{&ctx, onKey, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                           nullptr, onChunk, onEnd});
  parser.feed(json.c_str(), json.size());
  EXPECT_FALSE(parser.hasError());
  EXPECT_EQ(ctx.ends, 1);
  EXPECT_NE(ctx.value.find(longVal), std::string::npos);
}

TEST(ReadwiseListParser, ParsesPageAndSkipsNestedTags) {
  const char* json = R"({
    "count": 2,
    "nextPageCursor": "cursor-abc",
    "results": [
      {
        "id": "01abc",
        "title": "Hello World",
        "author": "Ada",
        "category": "article",
        "parent_id": null,
        "raw_source_url": "",
        "tags": {"x": "y"},
        "html_content": "<p>Hi</p>"
      },
      {
        "id": "01def",
        "title": "Book",
        "author": "Bob",
        "category": "epub",
        "parent_id": null,
        "raw_source_url": "https://s3.example/file.epub?sig=1"
      }
    ]
  })";

  std::string html;
  ReadwiseListParser parser;
  parser.setHtmlSink({&html, [](void* ctx, const char* data, size_t len) {
                        static_cast<std::string*>(ctx)->append(data, len);
                        return true;
                      }});
  parser.feed(json, strlen(json));
  ASSERT_FALSE(parser.hasError());
  EXPECT_EQ(parser.totalCount(), 2);
  EXPECT_STREQ(parser.nextPageCursor(), "cursor-abc");
  ASSERT_EQ(parser.documentCount(), 2);
  EXPECT_STREQ(parser.document(0).id, "01abc");
  EXPECT_STREQ(parser.document(0).title, "Hello World");
  EXPECT_STREQ(parser.document(0).author, "Ada");
  EXPECT_STREQ(parser.document(0).category, "article");
  EXPECT_STREQ(parser.document(0).parentId, "");
  EXPECT_EQ(html, "<p>Hi</p>");
  EXPECT_STREQ(parser.document(1).id, "01def");
  EXPECT_STREQ(parser.document(1).category, "epub");
  EXPECT_STREQ(parser.document(1).rawSourceUrl, "https://s3.example/file.epub?sig=1");
}

TEST(StreamingJsonParser, StringChunksDecodeUnicodeEscape) {
  ChunkCtx ctx;
  StreamingJsonParser parser(JsonCallbacks{&ctx, onKey, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                           nullptr, onChunk, onEnd});
  const char* json = R"({"body": "A\u0042C"})";
  parser.feed(json, strlen(json));
  EXPECT_FALSE(parser.hasError());
  EXPECT_EQ(ctx.ends, 1);
  EXPECT_NE(ctx.value.find("ABC"), std::string::npos);
}

TEST(ReadwiseHtmlExtractor, StreamsHtmlContent) {
  const char* json = R"({"count":1,"results":[{"id":"x","html_content":"<p>Hi\u0026lo</p>"}]})";
  std::string html;
  ReadwiseHtmlExtractor extractor;
  extractor.setSink({&html, [](void* ctx, const char* data, size_t len) {
                       static_cast<std::string*>(ctx)->append(data, len);
                       return true;
                     }});
  extractor.feed(json, strlen(json));
  ASSERT_FALSE(extractor.hasError());
  EXPECT_FALSE(extractor.writeFailed());
  EXPECT_EQ(html, "<p>Hi&lo</p>");
}

TEST(ReadwiseListParser, CapsPageAtMaxDocs) {
  std::string json = R"({"count":20,"results":[)";
  for (int i = 0; i < 12; ++i) {
    if (i) json += ',';
    json += R"({"id":"id)" + std::to_string(i) + R"(","title":"T","category":"article"})";
  }
  json += "]}";
  ReadwiseListParser parser;
  parser.feed(json.c_str(), json.size());
  ASSERT_FALSE(parser.hasError());
  EXPECT_EQ(parser.documentCount(), ReadwiseListParser::MAX_DOCS);
  EXPECT_STREQ(parser.document(0).id, "id0");
  EXPECT_STREQ(parser.document(ReadwiseListParser::MAX_DOCS - 1).id,
               ("id" + std::to_string(ReadwiseListParser::MAX_DOCS - 1)).c_str());
}
