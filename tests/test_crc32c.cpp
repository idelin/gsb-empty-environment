#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "test_framework.h"
#include "wiscdb/crc32c.h"

TEST_CASE(Crc32CKnownVectors) {
  TEST_CHECK_EQ(wiscdb::Crc32C("", std::size_t{0}), 0x00000000U);
  TEST_CHECK_EQ(wiscdb::Crc32C("123456789"), 0xE3069283U);
  TEST_CHECK_EQ(wiscdb::Crc32C("The quick brown fox jumps over the lazy dog"),
                0x22620404U);
}

TEST_CASE(Crc32CIncremental) {
  const std::string first = "hello ";
  const std::string second = "value-log";
  const std::uint32_t chained =
      wiscdb::Crc32CExtend(wiscdb::Crc32C(first), second.data(),
                           second.size());
  TEST_CHECK_EQ(chained, wiscdb::Crc32C(first + second));
}

TEST_CASE(Crc32CBinary) {
  const std::array<std::uint8_t, 7> bytes{0U, 1U, 2U, 127U, 128U, 254U, 255U};
  const std::uint32_t first =
      wiscdb::Crc32C(bytes.data(), std::size_t{3});
  const std::uint32_t chained =
      wiscdb::Crc32CExtend(first, bytes.data() + 3U, std::size_t{4});
  TEST_CHECK_EQ(chained, wiscdb::Crc32C(bytes.data(), bytes.size()));
}
