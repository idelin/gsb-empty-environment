// SPDX-License-Identifier: MIT
#include "jbd2/crc32c.hpp"

namespace jbd2 {

namespace {

// Reflected Castagnoli polynomial (normal form 0x1EDC6F41).
constexpr uint32_t kCrc32cReflectedPoly = 0x82F63B78u;

struct Crc32cTable {
    uint32_t entry[256];

    constexpr Crc32cTable() : entry{} {
        for (uint32_t i = 0; i < 256u; ++i) {
            uint32_t crc = i;
            for (int bit = 0; bit < 8; ++bit) {
                if ((crc & 1u) != 0u) {
                    crc = kCrc32cReflectedPoly ^ (crc >> 1);
                } else {
                    crc = crc >> 1;
                }
            }
            entry[i] = crc;
        }
    }
};

constexpr Crc32cTable kTable{};

} // namespace

uint32_t crc32c_update_raw(uint32_t crc, const uint8_t* data,
                           std::size_t length) noexcept {
    if (data == nullptr || length == 0U) {
        return crc;
    }
    for (std::size_t i = 0; i < length; ++i) {
        const uint32_t index = (crc ^ static_cast<uint32_t>(data[i])) & 0xFFu;
        crc = (crc >> 8) ^ kTable.entry[index];
    }
    return crc;
}

uint32_t crc32c_castagnoli(const uint8_t* data, std::size_t length) noexcept {
    return crc32c_update_raw(0xFFFFFFFFu, data, length) ^ 0xFFFFFFFFu;
}

bool constant_time_equal_u32(uint32_t expected, uint32_t actual) noexcept {
    uint32_t diff = expected ^ actual;
    // Fold every bit into the low bit without branching on the difference.
    diff |= diff >> 16;
    diff |= diff >> 8;
    diff |= diff >> 4;
    diff |= diff >> 2;
    diff |= diff >> 1;
    return (diff & 1u) == 0u;
}

bool constant_time_equal_bytes(const uint8_t* expected, const uint8_t* actual,
                               std::size_t length) noexcept {
    if (expected == nullptr || actual == nullptr) {
        return expected == actual;
    }
    uint8_t difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference = static_cast<uint8_t>(difference |
                                         (expected[i] ^ actual[i]));
    }
    return difference == 0U;
}

} // namespace jbd2
