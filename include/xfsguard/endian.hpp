// SPDX-License-Identifier: MIT
//
// endian.hpp - Big-endian load/store helpers and bounds-checked readers.

#pragma once

#include <cstddef>
#include <cstdint>

namespace xfsguard {

inline uint16_t beLoad16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) |
                                 static_cast<uint16_t>(p[1]));
}

inline uint32_t beLoad32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

inline uint64_t beLoad64(const uint8_t* p) {
    return (static_cast<uint64_t>(p[0]) << 56) |
           (static_cast<uint64_t>(p[1]) << 48) |
           (static_cast<uint64_t>(p[2]) << 40) |
           (static_cast<uint64_t>(p[3]) << 32) |
           (static_cast<uint64_t>(p[4]) << 24) |
           (static_cast<uint64_t>(p[5]) << 16) |
           (static_cast<uint64_t>(p[6]) << 8) |
           static_cast<uint64_t>(p[7]);
}

inline void beStore16(uint8_t* p, uint16_t value) {
    p[0] = static_cast<uint8_t>(value >> 8);
    p[1] = static_cast<uint8_t>(value);
}

inline void beStore32(uint8_t* p, uint32_t value) {
    p[0] = static_cast<uint8_t>(value >> 24);
    p[1] = static_cast<uint8_t>(value >> 16);
    p[2] = static_cast<uint8_t>(value >> 8);
    p[3] = static_cast<uint8_t>(value);
}

inline void beStore64(uint8_t* p, uint64_t value) {
    p[0] = static_cast<uint8_t>(value >> 56);
    p[1] = static_cast<uint8_t>(value >> 48);
    p[2] = static_cast<uint8_t>(value >> 40);
    p[3] = static_cast<uint8_t>(value >> 32);
    p[4] = static_cast<uint8_t>(value >> 24);
    p[5] = static_cast<uint8_t>(value >> 16);
    p[6] = static_cast<uint8_t>(value >> 8);
    p[7] = static_cast<uint8_t>(value);
}

// Bounds-checked readers over a byte buffer of length `length`.
inline bool readBe16(const uint8_t* buffer, size_t length, size_t offset,
                     uint16_t& out) {
    if (offset > length || length - offset < 2) return false;
    out = beLoad16(buffer + offset);
    return true;
}

inline bool readBe32(const uint8_t* buffer, size_t length, size_t offset,
                     uint32_t& out) {
    if (offset > length || length - offset < 4) return false;
    out = beLoad32(buffer + offset);
    return true;
}

inline bool readBe64(const uint8_t* buffer, size_t length, size_t offset,
                     uint64_t& out) {
    if (offset > length || length - offset < 8) return false;
    out = beLoad64(buffer + offset);
    return true;
}

inline bool readU8(const uint8_t* buffer, size_t length, size_t offset,
                   uint8_t& out) {
    if (offset >= length) return false;
    out = buffer[offset];
    return true;
}

// True if [offset, offset + size) fits inside [0, length) without overflow.
inline bool rangeFits(size_t length, size_t offset, size_t size) {
    return size <= length && offset <= length - size;
}

} // namespace xfsguard
