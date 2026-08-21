#include "ReadwiseListParser.h"

#include <cstring>

namespace {

void zeroDoc(ReadwiseListParser::Document& doc) {
  doc.id[0] = '\0';
  doc.title[0] = '\0';
  doc.author[0] = '\0';
  doc.category[0] = '\0';
  doc.parentId[0] = '\0';
  doc.rawSourceUrl[0] = '\0';
}

bool keyIs(const char* key, size_t len, const char* expect) {
  const size_t n = strlen(expect);
  return len == n && memcmp(key, expect, n) == 0;
}

}  // namespace

ReadwiseListParser::ReadwiseListParser()
    : parser(JsonCallbacks{this, sOnKey, nullptr, sOnNumber, nullptr, sOnNull, sOnObjectStart, sOnObjectEnd,
                           sOnArrayStart, sOnArrayEnd, sOnStringChunk, sOnStringEnd}) {
  reset();
}

void ReadwiseListParser::reset() {
  parser.reset();
  htmlSink = {};
  count = 0;
  listedTotal = 0;
  nextCursor[0] = '\0';
  nextCursorUsed = 0;
  position = Position::TOP;
  lastKey = LastKey::NONE;
  depth = 0;
  resultsDepth = 0;
  docDepth = 0;
  skipDepth = 0;
  fieldUsed = 0;
  htmlFailed = false;
  for (int i = 0; i < MAX_DOCS; ++i) {
    zeroDoc(docs[i]);
  }
}

void ReadwiseListParser::setHtmlSink(HtmlSink sink) { htmlSink = sink; }

void ReadwiseListParser::feed(const char* data, size_t len) { parser.feed(data, len); }

bool ReadwiseListParser::hasError() const { return parser.hasError(); }

ReadwiseListParser::Document* ReadwiseListParser::currentDoc() {
  if (position != Position::IN_DOC || count <= 0) {
    return nullptr;
  }
  return &docs[count - 1];
}

void ReadwiseListParser::appendField(char* dest, size_t destSize, size_t& used, const char* data, size_t len) {
  if (destSize == 0) {
    return;
  }
  const size_t room = destSize - 1;
  if (used >= room) {
    dest[room] = '\0';
    return;
  }
  const size_t n = len < (room - used) ? len : (room - used);
  memcpy(dest + used, data, n);
  used += n;
  dest[used] = '\0';
}

void ReadwiseListParser::sOnKey(void* ctx, const char* key, size_t len) {
  auto* self = static_cast<ReadwiseListParser*>(ctx);
  if (self->skipDepth > 0 || (self->position == Position::IN_DOC && self->depth != self->docDepth)) {
    self->lastKey = LastKey::OTHER;
    return;
  }
  if (self->position == Position::IN_DOC) {
    if (keyIs(key, len, "id")) {
      self->lastKey = LastKey::ID;
    } else if (keyIs(key, len, "title")) {
      self->lastKey = LastKey::TITLE;
    } else if (keyIs(key, len, "author")) {
      self->lastKey = LastKey::AUTHOR;
    } else if (keyIs(key, len, "category")) {
      self->lastKey = LastKey::CATEGORY;
    } else if (keyIs(key, len, "parent_id")) {
      self->lastKey = LastKey::PARENT_ID;
    } else if (keyIs(key, len, "raw_source_url")) {
      self->lastKey = LastKey::RAW_SOURCE_URL;
    } else if (keyIs(key, len, "html_content")) {
      self->lastKey = LastKey::HTML_CONTENT;
    } else {
      self->lastKey = LastKey::OTHER;
    }
    self->fieldUsed = 0;
    return;
  }
  if (keyIs(key, len, "count")) {
    self->lastKey = LastKey::COUNT;
  } else if (keyIs(key, len, "nextPageCursor")) {
    self->lastKey = LastKey::NEXT_CURSOR;
    self->nextCursorUsed = 0;
    self->nextCursor[0] = '\0';
  } else if (keyIs(key, len, "results")) {
    self->lastKey = LastKey::RESULTS;
  } else {
    self->lastKey = LastKey::OTHER;
  }
}

void ReadwiseListParser::sOnStringChunk(void* ctx, const char* data, size_t len) {
  auto* self = static_cast<ReadwiseListParser*>(ctx);
  if (self->skipDepth > 0 || (self->position == Position::IN_DOC && self->depth != self->docDepth)) {
    return;
  }
  if (self->lastKey == LastKey::HTML_CONTENT) {
    if (self->htmlSink.write && !self->htmlFailed) {
      if (!self->htmlSink.write(self->htmlSink.ctx, data, len)) {
        self->htmlFailed = true;
      }
    }
    return;
  }
  if (self->position == Position::IN_DOC) {
    Document* doc = self->currentDoc();
    if (!doc) {
      return;
    }
    switch (self->lastKey) {
      case LastKey::ID:
        self->appendField(doc->id, ID_LEN, self->fieldUsed, data, len);
        break;
      case LastKey::TITLE:
        self->appendField(doc->title, TITLE_LEN, self->fieldUsed, data, len);
        break;
      case LastKey::AUTHOR:
        self->appendField(doc->author, AUTHOR_LEN, self->fieldUsed, data, len);
        break;
      case LastKey::CATEGORY:
        self->appendField(doc->category, CATEGORY_LEN, self->fieldUsed, data, len);
        break;
      case LastKey::PARENT_ID:
        self->appendField(doc->parentId, ID_LEN, self->fieldUsed, data, len);
        break;
      case LastKey::RAW_SOURCE_URL:
        self->appendField(doc->rawSourceUrl, URL_LEN, self->fieldUsed, data, len);
        break;
      default:
        break;
    }
    return;
  }
  if (self->lastKey == LastKey::NEXT_CURSOR) {
    self->appendField(self->nextCursor, CURSOR_LEN, self->nextCursorUsed, data, len);
  }
}

void ReadwiseListParser::sOnStringEnd(void* ctx) {
  auto* self = static_cast<ReadwiseListParser*>(ctx);
  self->lastKey = LastKey::NONE;
  self->fieldUsed = 0;
}

void ReadwiseListParser::sOnNumber(void* ctx, const char* value, size_t len) {
  auto* self = static_cast<ReadwiseListParser*>(ctx);
  if (self->lastKey == LastKey::COUNT && value && len > 0) {
    int total = 0;
    for (size_t i = 0; i < len; ++i) {
      if (value[i] < '0' || value[i] > '9') {
        break;
      }
      total = total * 10 + (value[i] - '0');
    }
    self->listedTotal = total;
  }
  self->lastKey = LastKey::NONE;
}

void ReadwiseListParser::sOnNull(void* ctx) {
  auto* self = static_cast<ReadwiseListParser*>(ctx);
  self->lastKey = LastKey::NONE;
  self->fieldUsed = 0;
}

void ReadwiseListParser::sOnObjectStart(void* ctx) {
  auto* self = static_cast<ReadwiseListParser*>(ctx);
  ++self->depth;
  if (self->skipDepth > 0) {
    ++self->skipDepth;
    return;
  }
  if (self->position == Position::IN_RESULTS) {
    if (self->count < MAX_DOCS) {
      zeroDoc(self->docs[self->count]);
      ++self->count;
      self->position = Position::IN_DOC;
      self->docDepth = self->depth;
      self->fieldUsed = 0;
    } else {
      self->skipDepth = 1;
    }
    return;
  }
  if (self->position == Position::IN_DOC && self->depth > self->docDepth) {
    // Nested object (e.g. tags) — keys ignored until we return to docDepth.
    return;
  }
}

void ReadwiseListParser::sOnObjectEnd(void* ctx) {
  auto* self = static_cast<ReadwiseListParser*>(ctx);
  if (self->depth > 0) {
    --self->depth;
  }
  if (self->skipDepth > 0) {
    --self->skipDepth;
    self->lastKey = LastKey::NONE;
    return;
  }
  if (self->position == Position::IN_DOC && self->depth < self->docDepth) {
    self->position = Position::IN_RESULTS;
    self->docDepth = 0;
  }
  self->lastKey = LastKey::NONE;
}

void ReadwiseListParser::sOnArrayStart(void* ctx) {
  auto* self = static_cast<ReadwiseListParser*>(ctx);
  ++self->depth;
  if (self->lastKey == LastKey::RESULTS) {
    self->position = Position::IN_RESULTS;
    self->resultsDepth = self->depth;
  } else if (self->skipDepth > 0) {
    ++self->skipDepth;
  }
  self->lastKey = LastKey::NONE;
}

void ReadwiseListParser::sOnArrayEnd(void* ctx) {
  auto* self = static_cast<ReadwiseListParser*>(ctx);
  if (self->depth > 0) {
    --self->depth;
  }
  if (self->skipDepth > 1) {
    --self->skipDepth;
  } else if (self->position == Position::IN_RESULTS && self->depth < self->resultsDepth) {
    self->position = Position::TOP;
    self->resultsDepth = 0;
  }
  self->lastKey = LastKey::NONE;
}

ReadwiseHtmlExtractor::ReadwiseHtmlExtractor()
    : parser(JsonCallbacks{this, sOnKey, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                           sOnStringChunk, sOnStringEnd}) {
  reset();
}

void ReadwiseHtmlExtractor::reset() {
  parser.reset();
  sink = {};
  lastKey = LastKey::NONE;
  failed = false;
}

void ReadwiseHtmlExtractor::setSink(HtmlSink htmlSink) { sink = htmlSink; }

void ReadwiseHtmlExtractor::feed(const char* data, size_t len) { parser.feed(data, len); }

bool ReadwiseHtmlExtractor::hasError() const { return parser.hasError(); }

void ReadwiseHtmlExtractor::sOnKey(void* ctx, const char* key, size_t len) {
  auto* self = static_cast<ReadwiseHtmlExtractor*>(ctx);
  self->lastKey = keyIs(key, len, "html_content") ? LastKey::HTML : LastKey::OTHER;
}

void ReadwiseHtmlExtractor::sOnStringChunk(void* ctx, const char* data, size_t len) {
  auto* self = static_cast<ReadwiseHtmlExtractor*>(ctx);
  if (self->lastKey != LastKey::HTML || !self->sink.write || self->failed) {
    return;
  }
  if (!self->sink.write(self->sink.ctx, data, len)) {
    self->failed = true;
  }
}

void ReadwiseHtmlExtractor::sOnStringEnd(void* ctx) {
  auto* self = static_cast<ReadwiseHtmlExtractor*>(ctx);
  self->lastKey = LastKey::NONE;
}
