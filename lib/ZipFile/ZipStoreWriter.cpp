#include "ZipStoreWriter.h"

#include <cstring>

namespace {

constexpr uint32_t kLocalSig = 0x04034b50u;
constexpr uint32_t kCentralSig = 0x02014b50u;
constexpr uint32_t kEocdSig = 0x06054b50u;

}  // namespace

uint32_t ZipStoreWriter::crc32(uint32_t crc, const uint8_t* data, size_t len) {
  crc = ~crc;
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit) {
      const uint32_t mask = static_cast<uint32_t>(-(static_cast<int>(crc) & 1));
      crc = (crc >> 1) ^ (0xEDB88320u & mask);
    }
  }
  return ~crc;
}

ZipStoreWriter::ZipStoreWriter(Io io) : io(io), count(0), offset(0), failed(false) {}

bool ZipStoreWriter::writeBytes(const void* data, size_t len) {
  if (failed || !io.write) {
    return false;
  }
  if (len == 0) {
    return true;
  }
  if (!io.write(io.ctx, static_cast<const uint8_t*>(data), len)) {
    failed = true;
    return false;
  }
  offset += static_cast<uint32_t>(len);
  return true;
}

bool ZipStoreWriter::writeU16(uint16_t value) {
  const uint8_t bytes[2] = {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8)};
  return writeBytes(bytes, 2);
}

bool ZipStoreWriter::writeU32(uint32_t value) {
  const uint8_t bytes[4] = {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8),
                            static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 24)};
  return writeBytes(bytes, 4);
}

bool ZipStoreWriter::writeLocalHeader(const char* name, uint32_t crc, uint32_t size) {
  const size_t nameLen = strlen(name);
  if (nameLen == 0 || nameLen >= sizeof(entries[0].name)) {
    failed = true;
    return false;
  }
  if (!writeU32(kLocalSig) || !writeU16(20) || !writeU16(0) || !writeU16(0) || !writeU16(0) || !writeU16(0) ||
      !writeU32(crc) || !writeU32(size) || !writeU32(size) || !writeU16(static_cast<uint16_t>(nameLen)) ||
      !writeU16(0) || !writeBytes(name, nameLen)) {
    return false;
  }
  return true;
}

bool ZipStoreWriter::add(const char* name, const uint8_t* data, size_t len) {
  const uint32_t crc = crc32(0, data, len);
  if (!beginStored(name, crc, static_cast<uint32_t>(len))) {
    return false;
  }
  if (len > 0) {
    if (!data || !writePayload(data, len)) {
      return false;
    }
  }
  return true;
}

bool ZipStoreWriter::beginStored(const char* name, uint32_t crc, uint32_t size) {
  if (failed || count >= MAX_ENTRIES || !name) {
    failed = true;
    return false;
  }
  const uint32_t localOffset = offset;
  if (!writeLocalHeader(name, crc, size)) {
    return false;
  }
  Entry& entry = entries[count++];
  strncpy(entry.name, name, sizeof(entry.name) - 1);
  entry.name[sizeof(entry.name) - 1] = '\0';
  entry.localOffset = localOffset;
  entry.size = size;
  entry.crc = crc;
  return true;
}

bool ZipStoreWriter::writePayload(const uint8_t* data, size_t len) { return writeBytes(data, len); }

bool ZipStoreWriter::finish() {
  if (failed) {
    return false;
  }
  const uint32_t cdStart = offset;
  for (int i = 0; i < count; ++i) {
    const Entry& entry = entries[i];
    const size_t nameLen = strlen(entry.name);
    if (!writeU32(kCentralSig) || !writeU16(20) || !writeU16(20) || !writeU16(0) || !writeU16(0) || !writeU16(0) ||
        !writeU16(0) || !writeU32(entry.crc) || !writeU32(entry.size) || !writeU32(entry.size) ||
        !writeU16(static_cast<uint16_t>(nameLen)) || !writeU16(0) || !writeU16(0) || !writeU16(0) || !writeU16(0) ||
        !writeU32(0) || !writeU32(entry.localOffset) || !writeBytes(entry.name, nameLen)) {
      return false;
    }
  }
  const uint32_t cdSize = offset - cdStart;
  if (!writeU32(kEocdSig) || !writeU16(0) || !writeU16(0) || !writeU16(static_cast<uint16_t>(count)) ||
      !writeU16(static_cast<uint16_t>(count)) || !writeU32(cdSize) || !writeU32(cdStart) || !writeU16(0)) {
    return false;
  }
  return !failed;
}
