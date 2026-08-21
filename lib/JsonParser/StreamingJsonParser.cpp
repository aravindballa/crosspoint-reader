#include "StreamingJsonParser.h"

#include <cstring>

StreamingJsonParser::StreamingJsonParser(const JsonCallbacks& callbacks) : cb(callbacks) { reset(); }

void StreamingJsonParser::reset() {
  tokenLen = 0;
  state = State::SCANNING;
  expectingValue = false;
  escaped = false;
  tokenOverflow = false;
  error = false;
  unicodeNibbles = 0;
  unicodeCode = 0;
  highSurrogate = 0;
  nestingDepth = 0;
  literalLen = 0;
  literalPos = 0;
}

void StreamingJsonParser::feed(const char* data, size_t len) {
  for (size_t i = 0; i < len && !error; ++i) {
    char c = data[i];
    switch (state) {
      case State::SCANNING:
        handleScanning(c);
        break;
      case State::IN_STRING_KEY:
      case State::IN_STRING_VALUE:
        handleStringChar(c);
        break;
      case State::IN_NUMBER:
        handleNumber(c);
        break;
      case State::IN_LITERAL:
        handleLiteral(c);
        break;
      case State::SKIP_STRING:
        handleSkipString(c);
        break;
    }
  }
}

void StreamingJsonParser::handleScanning(char c) {
  switch (c) {
    case '"':
      tokenLen = 0;
      tokenOverflow = false;
      if (expectingValue || inArray()) {
        state = State::IN_STRING_VALUE;
      } else {
        state = State::IN_STRING_KEY;
      }
      break;
    case '{':
      if (nestingDepth < MAX_NESTING) {
        nestingStack[nestingDepth++] = Container::OBJECT;
      } else {
        error = true;
        return;
      }
      if (cb.onObjectStart) cb.onObjectStart(cb.ctx);
      expectingValue = false;
      break;
    case '}':
      if (cb.onObjectEnd) cb.onObjectEnd(cb.ctx);
      if (nestingDepth > 0) --nestingDepth;
      expectingValue = false;
      break;
    case '[':
      if (nestingDepth < MAX_NESTING) {
        nestingStack[nestingDepth++] = Container::ARRAY;
      } else {
        error = true;
        return;
      }
      if (cb.onArrayStart) cb.onArrayStart(cb.ctx);
      expectingValue = false;
      break;
    case ']':
      if (cb.onArrayEnd) cb.onArrayEnd(cb.ctx);
      if (nestingDepth > 0) --nestingDepth;
      expectingValue = false;
      break;
    case ':':
      expectingValue = true;
      break;
    case ',':
      expectingValue = false;
      break;
    case 't':
      if (expectingValue || inArray()) {
        memcpy(literalExpected, "true", 4);
        literalLen = 4;
        literalPos = 1;
        state = State::IN_LITERAL;
      }
      break;
    case 'f':
      if (expectingValue || inArray()) {
        memcpy(literalExpected, "false", 5);
        literalLen = 5;
        literalPos = 1;
        state = State::IN_LITERAL;
      }
      break;
    case 'n':
      if (expectingValue || inArray()) {
        memcpy(literalExpected, "null", 4);
        literalLen = 4;
        literalPos = 1;
        state = State::IN_LITERAL;
      }
      break;
    default:
      if ((expectingValue || inArray()) && (c == '-' || (c >= '0' && c <= '9'))) {
        tokenLen = 0;
        tokenOverflow = false;
        appendToken(c);
        state = State::IN_NUMBER;
      }
      break;
  }
}

namespace {
int hexNibble(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}
}  // namespace

void StreamingJsonParser::emitUtf8(uint32_t cp) {
  if (cp < 0x80) {
    appendToken(static_cast<char>(cp));
  } else if (cp < 0x800) {
    appendToken(static_cast<char>(0xC0 | (cp >> 6)));
    appendToken(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    appendToken(static_cast<char>(0xE0 | (cp >> 12)));
    appendToken(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    appendToken(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    appendToken(static_cast<char>(0xF0 | (cp >> 18)));
    appendToken(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    appendToken(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    appendToken(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

void StreamingJsonParser::finishUnicodeCodepoint() {
  const uint16_t cu = unicodeCode;
  if (cu >= 0xD800 && cu <= 0xDBFF) {
    highSurrogate = cu;
    return;
  }
  uint32_t cp = cu;
  if (cu >= 0xDC00 && cu <= 0xDFFF && highSurrogate != 0) {
    cp = 0x10000u + ((static_cast<uint32_t>(highSurrogate & 0x3FF) << 10) | (cu & 0x3FF));
  }
  highSurrogate = 0;
  emitUtf8(cp);
}

void StreamingJsonParser::handleStringChar(char c) {
  if (unicodeNibbles > 0) {
    const int nibble = hexNibble(c);
    if (nibble < 0) {
      error = true;
      unicodeNibbles = 0;
      return;
    }
    unicodeCode = static_cast<uint16_t>((unicodeCode << 4) | nibble);
    if (--unicodeNibbles == 0) {
      finishUnicodeCodepoint();
    }
    return;
  }

  if (escaped) {
    escaped = false;
    switch (c) {
      case '"':
      case '\\':
      case '/':
        appendToken(c);
        break;
      case 'b':
        appendToken('\b');
        break;
      case 'f':
        appendToken('\f');
        break;
      case 'n':
        appendToken('\n');
        break;
      case 'r':
        appendToken('\r');
        break;
      case 't':
        appendToken('\t');
        break;
      case 'u':
        // Streamed values decode \uXXXX so HTML bodies keep real UTF-8.
        // Keys and buffered onString values still pass the escape through —
        // those paths only need ASCII field matching.
        if (state == State::IN_STRING_VALUE && cb.onStringChunk) {
          unicodeNibbles = 4;
          unicodeCode = 0;
        } else {
          appendToken('\\');
          appendToken('u');
        }
        break;
      default:
        appendToken('\\');
        appendToken(c);
        break;
    }
    return;
  }

  if (c == '\\') {
    escaped = true;
    return;
  }

  if (c == '"') {
    emitToken();
    return;
  }

  appendToken(c);
}

void StreamingJsonParser::handleNumber(char c) {
  if ((c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+' || c == 'e' || c == 'E') {
    appendToken(c);
    return;
  }

  if (!tokenOverflow && cb.onNumber) {
    tokenBuf[tokenLen] = '\0';
    cb.onNumber(cb.ctx, tokenBuf, tokenLen);
  }
  state = State::SCANNING;
  expectingValue = false;

  handleScanning(c);
}

void StreamingJsonParser::handleLiteral(char c) {
  if (c == literalExpected[literalPos]) {
    ++literalPos;
    if (literalPos == literalLen) {
      if (literalExpected[0] == 't') {
        if (cb.onBool) cb.onBool(cb.ctx, true);
      } else if (literalExpected[0] == 'f') {
        if (cb.onBool) cb.onBool(cb.ctx, false);
      } else {
        if (cb.onNull) cb.onNull(cb.ctx);
      }
      state = State::SCANNING;
      expectingValue = false;
    }
  } else {
    error = true;
  }
}

void StreamingJsonParser::handleSkipString(char c) {
  if (escaped) {
    escaped = false;
    return;
  }
  if (c == '\\') {
    escaped = true;
    return;
  }
  if (c == '"') {
    state = State::SCANNING;
    expectingValue = false;
  }
}

void StreamingJsonParser::appendToken(char c) {
  if (state == State::IN_STRING_VALUE && cb.onStringChunk) {
    if (tokenLen >= TOKEN_BUF_SIZE - 1) {
      cb.onStringChunk(cb.ctx, tokenBuf, tokenLen);
      tokenLen = 0;
    }
    tokenBuf[tokenLen++] = c;
    return;
  }
  if (tokenLen < TOKEN_BUF_SIZE - 1) {
    tokenBuf[tokenLen++] = c;
  } else {
    tokenOverflow = true;
  }
}

void StreamingJsonParser::emitToken() {
  if (state == State::IN_STRING_KEY) {
    if (!tokenOverflow && cb.onKey) {
      tokenBuf[tokenLen] = '\0';
      cb.onKey(cb.ctx, tokenBuf, tokenLen);
    }
    state = State::SCANNING;
  } else {
    if (cb.onStringChunk) {
      if (tokenLen > 0) {
        cb.onStringChunk(cb.ctx, tokenBuf, tokenLen);
      }
      if (cb.onStringEnd) {
        cb.onStringEnd(cb.ctx);
      }
    } else if (!tokenOverflow && cb.onString) {
      tokenBuf[tokenLen] = '\0';
      cb.onString(cb.ctx, tokenBuf, tokenLen);
    }
    state = State::SCANNING;
    expectingValue = false;
  }
}
