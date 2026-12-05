#pragma once

#include <cstddef>
#include <cstdint>

namespace szguard::detail {

// CRC-32/ISO-HDLC (identical to zlib / 7-Zip CRC32):
// polynomial 0xEDB88320 reflected, init/xorout 0xFFFFFFFF.
inline uint32_t crc32(const uint8_t* data, std::size_t length) {
    static uint32_t table[256];
    static bool tableInitialized = false;
    if (!tableInitialized) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int bit = 0; bit < 8; ++bit) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            table[i] = c;
        }
        tableInitialized = true;
    }

    uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < length; ++i) {
        crc = table[(crc ^ static_cast<uint32_t>(data[i])) & 0xFFu] ^
              (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

inline uint32_t loadLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline uint64_t loadLe64(const uint8_t* p) {
    uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<uint64_t>(p[i]) << (8 * i);
    }
    return value;
}

}  // namespace szguard::detail
