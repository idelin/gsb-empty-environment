#include "jbd2/journal.hpp"

#include <array>

namespace jbd2 {
namespace {

constexpr std::array<std::uint32_t, 256> make_crc32c_table() noexcept {
  std::array<std::uint32_t, 256> table{};
  for (std::uint32_t i = 0u; i < 256u; ++i) {
    std::uint32_t value = i;
    for (int bit = 0; bit < 8; ++bit) {
      if ((value & 1u) != 0u) {
        value = (value >> 1u) ^ 0x82F63B78u;
      } else {
        value >>= 1u;
      }
    }
    table[i] = value;
  }
  return table;
}

constexpr std::array<std::uint32_t, 256> kCrc32cTable = make_crc32c_table();

}  // namespace

std::uint32_t crc32c(const void* data, std::size_t length,
                     std::uint32_t seed) {
  const auto* bytes = static_cast<const std::uint8_t*>(data);
  std::uint32_t crc = ~seed;
  for (std::size_t i = 0u; i < length; ++i) {
    const std::uint32_t index = (crc ^ bytes[i]) & 0xFFu;
    crc = kCrc32cTable[static_cast<std::size_t>(index)] ^ (crc >> 8u);
  }
  return ~crc;
}

std::uint32_t crc32c(const std::vector<std::uint8_t>& data,
                     std::uint32_t seed) {
  return crc32c(data.data(), data.size(), seed);
}

}  // namespace jbd2
