// Internal low-level helpers: endianness, safe casts, byte layout constants.
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "isorr/isorr.hpp"

namespace isorr {

// --- Safe narrowing conversions (keeps -Wconversion quiet and explicit) ---
template <typename T, typename U>
constexpr T narrow(U value) {
    return static_cast<T>(value);
}

// --- ECMA-119 little/big endian primitive readers ---
inline uint16_t rd16le(const uint8_t* p) {
    return narrow<uint16_t>(
        static_cast<unsigned>(p[0]) | (static_cast<unsigned>(p[1]) << 8));
}
inline uint16_t rd16be(const uint8_t* p) {
    return narrow<uint16_t>(
        (static_cast<unsigned>(p[0]) << 8) | static_cast<unsigned>(p[1]));
}
inline uint32_t rd32le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0])
         | (static_cast<uint32_t>(p[1]) << 8)
         | (static_cast<uint32_t>(p[2]) << 16)
         | (static_cast<uint32_t>(p[3]) << 24);
}
inline uint32_t rd32be(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24)
         | (static_cast<uint32_t>(p[1]) << 16)
         | (static_cast<uint32_t>(p[2]) << 8)
         | static_cast<uint32_t>(p[3]);
}

// Both-Byte Order fields: LE and BE encodings must carry the same value.
inline bool rd16both(const uint8_t* p, uint16_t& value) {
    uint16_t le = rd16le(p);
    uint16_t be = rd16be(p + 2);
    if (le != be) return false;
    value = le;
    return true;
}
inline bool rd32both(const uint8_t* p, uint32_t& value) {
    uint32_t le = rd32le(p);
    uint32_t be = rd32be(p + 4);
    if (le != be) return false;
    value = le;
    return true;
}

// --- Primitive writers ---
inline void wr16le(uint8_t* p, uint16_t v) {
    p[0] = narrow<uint8_t>(v & 0xFFu);
    p[1] = narrow<uint8_t>((v >> 8) & 0xFFu);
}
inline void wr16be(uint8_t* p, uint16_t v) {
    p[0] = narrow<uint8_t>((v >> 8) & 0xFFu);
    p[1] = narrow<uint8_t>(v & 0xFFu);
}
inline void wr32le(uint8_t* p, uint32_t v) {
    p[0] = narrow<uint8_t>(v & 0xFFu);
    p[1] = narrow<uint8_t>((v >> 8) & 0xFFu);
    p[2] = narrow<uint8_t>((v >> 16) & 0xFFu);
    p[3] = narrow<uint8_t>((v >> 24) & 0xFFu);
}
inline void wr32be(uint8_t* p, uint32_t v) {
    p[0] = narrow<uint8_t>((v >> 24) & 0xFFu);
    p[1] = narrow<uint8_t>((v >> 16) & 0xFFu);
    p[2] = narrow<uint8_t>((v >> 8) & 0xFFu);
    p[3] = narrow<uint8_t>(v & 0xFFu);
}
inline void wr16both(uint8_t* p, uint16_t v) {
    wr16le(p, v);
    wr16be(p + 2, v);
}
inline void wr32both(uint8_t* p, uint32_t v) {
    wr32le(p, v);
    wr32be(p + 4, v);
}

// Align a byte count up to a 2048-byte block boundary.
inline uint32_t alignBlocks(uint64_t bytes) {
    return narrow<uint32_t>((bytes + kBlockSize - 1) / kBlockSize);
}
inline uint64_t bytesToBlocksCeil(uint64_t bytes) {
    return (bytes + kBlockSize - 1) / kBlockSize;
}

// Copy an ISO fixed-width, space-padded field and trim trailing spaces/NULs.
std::string trimField(const uint8_t* p, uint8_t len);
void fillField(uint8_t* dst, uint8_t cap, const std::string& value);

// Encode/decode the 7-byte directory-record date and 17-byte PVD date.
// The images use one fixed, reproducible timestamp.
void encodeDirDate(uint8_t* p);
void encodePvdDate(uint8_t* p);

// Deterministic test timestamp: 2026-01-01T00:00:00 UTC.
inline constexpr uint16_t kFixedYear = 2026;

}  // namespace isorr
