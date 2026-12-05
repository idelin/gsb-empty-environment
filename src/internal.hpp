#pragma once

#include "vmdk_audit/vmdk_audit.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace vmdk_audit {

// Parse a hex CID (with optional 0x prefix) into a uint32.
bool parseCidValue(const std::string& text, uint32_t& value);

// Detect ".." path segments ( '/' and '\\' separators) or %2e%2e encodings.
// `hitOffset` is relative to the hint value.
bool detectPathTraversal(const std::string& hint, std::size_t& hitOffset);

// Overflow-checked unsigned arithmetic.
inline bool checkedMulU64(uint64_t a, uint64_t b, uint64_t& result) {
    if (a != 0 && b > UINT64_MAX / a) {
        return false;
    }
    result = a * b;
    return true;
}

inline bool checkedAddU64(uint64_t a, uint64_t b, uint64_t& result) {
    if (a > UINT64_MAX - b) {
        return false;
    }
    result = a + b;
    return true;
}

inline bool isPowerOfTwoU64(uint64_t value) {
    return value != 0 && (value & (value - 1)) == 0;
}

// Little-endian field readers over a bounded byte window.
inline uint32_t readLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline uint16_t readLe16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint64_t readLe64(const uint8_t* p) {
    uint64_t value = 0;
    for (int i = 7; i >= 0; --i) {
        value = (value << 8) | static_cast<uint64_t>(p[i]);
    }
    return value;
}

} // namespace vmdk_audit
