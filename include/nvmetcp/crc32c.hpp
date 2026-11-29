#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace nvmetcp {

namespace detail {

constexpr std::array<std::uint32_t, 256> make_crc32c_table() noexcept {
    std::array<std::uint32_t, 256> table{};
    for (std::size_t index = 0; index < table.size(); ++index) {
        std::uint32_t value = static_cast<std::uint32_t>(index);
        for (unsigned int bit = 0; bit < 8U; ++bit) {
            value = (value & 1U) != 0U
                        ? (value >> 1U) ^ 0x82F63B78U
                        : value >> 1U;
        }
        table[index] = value;
    }
    return table;
}

inline constexpr std::array<std::uint32_t, 256> kCrc32cTable =
    make_crc32c_table();

} // namespace detail

// Standard Castagnoli CRC32C (normal form 0x1EDC6F41, reflected
// polynomial 0x82F63B78), initialized and finalized with all ones.
inline std::uint32_t crc32c(const std::uint8_t* data,
                            std::size_t length,
                            std::uint32_t seed = 0) noexcept {
    std::uint32_t crc = ~seed;
    if (data != nullptr) {
        for (std::size_t index = 0; index < length; ++index) {
            const std::uint32_t table_index =
                (crc ^ static_cast<std::uint32_t>(data[index])) & 0xFFU;
            crc = detail::kCrc32cTable[table_index] ^ (crc >> 8U);
        }
    }
    return ~crc;
}

inline std::uint32_t crc32c(const std::vector<std::uint8_t>& data,
                            std::uint32_t seed = 0) noexcept {
    return crc32c(data.data(), data.size(), seed);
}

} // namespace nvmetcp
