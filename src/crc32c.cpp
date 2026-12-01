#include "wiscdb/crc32c.h"

#include <array>

namespace wiscdb {
namespace {

constexpr std::uint32_t kPolynomial = 0x82F63B78U;

constexpr std::array<std::uint32_t, 256> MakeTable() noexcept {
  std::array<std::uint32_t, 256> table{};
  for (std::uint32_t i = 0U; i < 256U; ++i) {
    std::uint32_t crc = i;
    for (int bit = 0; bit < 8; ++bit) {
      if ((crc & 1U) != 0U) {
        crc = (crc >> 1U) ^ kPolynomial;
      } else {
        crc >>= 1U;
      }
    }
    table[static_cast<std::size_t>(i)] = crc;
  }
  return table;
}

constexpr std::array<std::uint32_t, 256> kTable = MakeTable();

}  // namespace

std::uint32_t Crc32CExtend(std::uint32_t state, const void* data,
                           std::size_t size) noexcept {
  const auto* bytes = static_cast<const std::uint8_t*>(data);
  std::uint32_t crc = state ^ 0xFFFFFFFFU;
  for (std::size_t i = 0; i < size; ++i) {
    const std::uint32_t index =
        (crc ^ static_cast<std::uint32_t>(bytes[i])) & 0xFFU;
    crc = (crc >> 8U) ^ kTable[static_cast<std::size_t>(index)];
  }
  return crc ^ 0xFFFFFFFFU;
}

std::uint32_t Crc32C(const void* data, std::size_t size) noexcept {
  return Crc32CExtend(0U, data, size);
}

}  // namespace wiscdb
