#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "lib/ZipFile/ZipStoreWriter.h"

namespace {

struct Buf {
  std::vector<uint8_t> bytes;
};

bool writeBuf(void* ctx, const uint8_t* data, size_t len) {
  auto* buf = static_cast<Buf*>(ctx);
  buf->bytes.insert(buf->bytes.end(), data, data + len);
  return true;
}

uint32_t readU32(const std::vector<uint8_t>& b, size_t off) {
  return static_cast<uint32_t>(b[off]) | (static_cast<uint32_t>(b[off + 1]) << 8) |
         (static_cast<uint32_t>(b[off + 2]) << 16) | (static_cast<uint32_t>(b[off + 3]) << 24);
}

}  // namespace

TEST(ZipStoreWriter, WritesStoredLocalHeadersAndEocd) {
  Buf buf;
  ZipStoreWriter zip({&buf, writeBuf});
  const char mime[] = "application/epub+zip";
  const char hello[] = "hello";
  ASSERT_TRUE(zip.add("mimetype", reinterpret_cast<const uint8_t*>(mime), sizeof(mime) - 1));
  ASSERT_TRUE(zip.add("hello.txt", reinterpret_cast<const uint8_t*>(hello), sizeof(hello) - 1));
  ASSERT_TRUE(zip.finish());
  ASSERT_GE(buf.bytes.size(), 30u);
  EXPECT_EQ(readU32(buf.bytes, 0), 0x04034b50u);
  const std::string blob(reinterpret_cast<const char*>(buf.bytes.data()), buf.bytes.size());
  EXPECT_EQ(blob.find("mimetype"), 30u);
  EXPECT_NE(blob.find("application/epub+zip"), std::string::npos);
  EXPECT_NE(blob.find("hello.txt"), std::string::npos);
  EXPECT_NE(blob.find("hello"), std::string::npos);
  EXPECT_NE(blob.find(std::string("\x50\x4b\x05\x06", 4)), std::string::npos);  // EOCD
}

TEST(ZipStoreWriter, Crc32MatchesKnownVector) {
  const uint8_t data[] = {'1', '2', '3'};
  // python3 -c "import zlib; print(hex(zlib.crc32(b'123') & 0xffffffff))"
  EXPECT_EQ(ZipStoreWriter::crc32(0, data, 3), 0x884863d2u);
}
