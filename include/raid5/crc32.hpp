#pragma once

#include <cstddef>
#include <cstdint>

namespace raid5 {

inline uint32_t crc32_update(uint32_t crc, const void* data, std::size_t size) {
    static uint32_t table[256];
    static bool initialized = false;
    if (!initialized) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t value = i;
            for (int bit = 0; bit < 8; ++bit) {
                value = (value & 1U) ? (0xEDB88320U ^ (value >> 1)) : (value >> 1);
            }
            table[i] = value;
        }
        initialized = true;
    }

    const auto* bytes = static_cast<const uint8_t*>(data);
    for (std::size_t i = 0; i < size; ++i) {
        crc = table[(crc ^ bytes[i]) & 0xFFU] ^ (crc >> 8);
    }
    return crc;
}

inline uint32_t crc32(const void* data, std::size_t size) {
    return crc32_update(0xFFFFFFFFU, data, size) ^ 0xFFFFFFFFU;
}

inline uint32_t crc32(const std::vector<uint8_t>& bytes) {
    return crc32(bytes.data(), bytes.size());
}

}  // namespace raid5
