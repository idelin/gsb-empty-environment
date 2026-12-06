#pragma once

#include <cstddef>
#include <cstdint>

namespace ripauth {

inline uint16_t load_be16(const uint8_t* pointer) {
    return static_cast<uint16_t>((static_cast<uint16_t>(pointer[0]) << 8) |
                                 static_cast<uint16_t>(pointer[1]));
}

inline uint32_t load_be32(const uint8_t* pointer) {
    return (static_cast<uint32_t>(pointer[0]) << 24) |
           (static_cast<uint32_t>(pointer[1]) << 16) |
           (static_cast<uint32_t>(pointer[2]) << 8) |
           static_cast<uint32_t>(pointer[3]);
}

inline void store_be16(uint8_t* pointer, uint16_t value) {
    pointer[0] = static_cast<uint8_t>((value >> 8) & 0xFFU);
    pointer[1] = static_cast<uint8_t>(value & 0xFFU);
}

inline void store_be32(uint8_t* pointer, uint32_t value) {
    pointer[0] = static_cast<uint8_t>((value >> 24) & 0xFFU);
    pointer[1] = static_cast<uint8_t>((value >> 16) & 0xFFU);
    pointer[2] = static_cast<uint8_t>((value >> 8) & 0xFFU);
    pointer[3] = static_cast<uint8_t>(value & 0xFFU);
}

}  // namespace ripauth
