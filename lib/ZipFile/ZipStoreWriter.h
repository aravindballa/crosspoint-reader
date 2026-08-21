#pragma once

#include <cstddef>
#include <cstdint>

// Writes an uncompressed (ZIP method 0 / STORE) archive. EPUB 3 allows stored
// entries; mimetype must be stored uncompressed and first, which this matches.
// No deflate, no miniz archive APIs — the firmware miniz build compiles those out.
class ZipStoreWriter {
 public:
  static constexpr int MAX_ENTRIES = 8;

  struct Io {
    void* ctx = nullptr;
    bool (*write)(void* ctx, const uint8_t* data, size_t len) = nullptr;
  };

  explicit ZipStoreWriter(Io io);

  bool add(const char* name, const uint8_t* data, size_t len);
  // Writes a local header for a stored entry. Caller must then write exactly
  // `size` payload bytes via writePayload() before add()/finish().
  bool beginStored(const char* name, uint32_t crc, uint32_t size);
  bool writePayload(const uint8_t* data, size_t len);
  bool finish();

  static uint32_t crc32(uint32_t crc, const uint8_t* data, size_t len);

 private:
  struct Entry {
    char name[40];
    uint32_t localOffset;
    uint32_t size;
    uint32_t crc;
  };

  bool writeBytes(const void* data, size_t len);
  bool writeU16(uint16_t value);
  bool writeU32(uint32_t value);
  bool writeLocalHeader(const char* name, uint32_t crc, uint32_t size);

  Io io;
  Entry entries[MAX_ENTRIES];
  int count;
  uint32_t offset;
  bool failed;
};
