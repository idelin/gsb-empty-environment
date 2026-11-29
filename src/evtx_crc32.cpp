#include "evtx/evtx.h"

#include <array>
#include <cstdint>

namespace evtx {

namespace {

constexpr std::array<std::uint32_t, 256> makeCrcTable() {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t index = 0; index < 256U; ++index) {
        std::uint32_t crc = index;
        for (unsigned bit = 0; bit < 8U; ++bit) {
            const std::uint32_t mask = (crc & 1U) != 0U ? 0xEDB88320U : 0U;
            crc = (crc >> 1) ^ mask;
        }
        table[index] = crc;
    }
    return table;
}

constexpr auto kCrc32Table = makeCrcTable();

}  // namespace

std::uint32_t crc32Ieee(const std::uint8_t* data, std::size_t size,
                        std::uint32_t initial) noexcept {
    std::uint32_t crc = initial;
    for (std::size_t index = 0; index < size; ++index) {
        const std::uint8_t byte = data != nullptr ? data[index] : std::uint8_t{0};
        const std::uint32_t tableIndex = (crc ^ byte) & 0xFFU;
        crc = (crc >> 8) ^ kCrc32Table[tableIndex];
    }
    return crc;
}

}  // namespace evtx
