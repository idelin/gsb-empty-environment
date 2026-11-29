#include "jbd2audit/jbd2audit.hpp"

#include <array>

namespace jbd2audit {
namespace {

// Reflected Castagnoli polynomial: x^32+x^28+x^27+... (0x1EDC6F41).
constexpr uint32_t kCrc32CPoly = 0x82F63B78U;

constexpr std::array<uint32_t, 256> BuildTable() {
  std::array<uint32_t, 256> table{};
  for (uint32_t i = 0; i < table.size(); ++i) {
    uint32_t crc = i;
    for (int bit = 0; bit < 8; ++bit) {
      const uint32_t mask = static_cast<uint32_t>(-static_cast<int32_t>(crc & 1U));
      crc = (crc >> 1) ^ (kCrc32CPoly & mask);
    }
    table[i] = crc;
  }
  return table;
}

constexpr auto kCrcTable = BuildTable();

}  // namespace

uint32_t Crc32C(uint32_t crc, const uint8_t* data, std::size_t length) {
  if (data == nullptr) {
    return crc;
  }
  for (std::size_t i = 0; i < length; ++i) {
    crc = kCrcTable[(crc ^ data[i]) & 0xFFU] ^ (crc >> 8);
  }
  return crc;
}

uint32_t Crc32C(const std::vector<uint8_t>& data) {
  return Crc32C(0xFFFFFFFFU, data.data(), data.size());
}

}  // namespace jbd2audit
