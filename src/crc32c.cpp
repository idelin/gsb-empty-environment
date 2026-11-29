#include "ext4_htree_audit/crc32c.hpp"

#include <array>

namespace ext4_htree_audit {
namespace {

constexpr std::uint32_t kReflectedCastagnoli = 0x82f63b78U;

constexpr std::array<std::uint32_t, 256> make_table() noexcept {
    std::array<std::uint32_t, 256> table{};
    for (std::size_t index = 0; index < table.size(); ++index) {
        auto value = static_cast<std::uint32_t>(index);
        for (int bit = 0; bit < 8; ++bit) {
            if ((value & 1U) != 0U) {
                value = (value >> 1U) ^ kReflectedCastagnoli;
            } else {
                value >>= 1U;
            }
        }
        table[index] = value;
    }
    return table;
}

constexpr auto kTable = make_table();

std::uint32_t update(std::uint32_t crc,
                     const std::uint8_t* data,
                     std::size_t size) noexcept {
    if (data == nullptr && size != 0U) {
        return crc;
    }
    for (std::size_t index = 0; index < size; ++index) {
        const auto byte = static_cast<std::uint32_t>(data[index]);
        crc = kTable[static_cast<std::size_t>((crc ^ byte) & 0xffU)] ^
              (crc >> 8U);
    }
    return crc;
}

}  // namespace

std::uint32_t crc32c(const std::uint8_t* data, std::size_t size) noexcept {
    return update(0xffffffffU, data, size) ^ 0xffffffffU;
}

std::uint32_t crc32c_ext4(std::uint32_t initial,
                          const std::uint8_t* data,
                          std::size_t size) noexcept {
    return update(initial, data, size);
}

}  // namespace ext4_htree_audit
