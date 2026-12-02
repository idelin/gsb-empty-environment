#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace cxl {
namespace hdm {

using Byte = unsigned char;

// Little-endian memory accessors. All CXL HDM decoder registers are defined
// with little-endian bit numbering, so the load/store routines never rely on
// compiler-provided C bit-fields (whose layout is ABI defined).

inline std::uint16_t loadLe16(const Byte* p) {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(p[0]) |
        (static_cast<std::uint16_t>(p[1]) << 8));
}

inline std::uint32_t loadLe32(const Byte* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

inline std::uint64_t loadLe64(const Byte* p) {
    return static_cast<std::uint64_t>(loadLe32(p)) |
           (static_cast<std::uint64_t>(loadLe32(p + 4)) << 32);
}

inline void storeLe16(Byte* p, std::uint16_t v) {
    p[0] = static_cast<Byte>(v);
    p[1] = static_cast<Byte>(v >> 8);
}

inline void storeLe32(Byte* p, std::uint32_t v) {
    p[0] = static_cast<Byte>(v);
    p[1] = static_cast<Byte>(v >> 8);
    p[2] = static_cast<Byte>(v >> 16);
    p[3] = static_cast<Byte>(v >> 24);
}

inline void storeLe64(Byte* p, std::uint64_t v) {
    storeLe32(p, static_cast<std::uint32_t>(v));
    storeLe32(p + 4, static_cast<std::uint32_t>(v >> 32));
}

template <typename T,
          typename = std::enable_if_t<std::is_unsigned<T>::value>>
inline T getBits(T value, unsigned lsb, unsigned width) {
    if (width == 0 || lsb >= sizeof(T) * 8) {
        return 0;
    }
    if (lsb + width >= sizeof(T) * 8) {
        return value >> lsb;
    }
    const T mask = (static_cast<T>(1) << width) - 1;
    return (value >> lsb) & mask;
}

template <typename T,
          typename = std::enable_if_t<std::is_unsigned<T>::value>>
inline T setBits(T value, unsigned lsb, unsigned width, T field) {
    if (width == 0 || lsb >= sizeof(T) * 8) {
        return value;
    }
    T mask;
    if (lsb + width >= sizeof(T) * 8) {
        mask = ~static_cast<T>(0) << lsb;
    } else {
        mask = ((static_cast<T>(1) << width) - 1) << lsb;
    }
    return (value & ~mask) | ((field << lsb) & mask);
}

inline bool isPowerOfTwo(std::uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

inline unsigned popcount64(std::uint64_t v) {
    unsigned count = 0;
    while (v != 0) {
        v &= v - 1;
        ++count;
    }
    return count;
}

// Returns true when [base, base + size) does not wrap the 64-bit address
// space. Size must be non-zero.
inline bool rangeNoWrap(std::uint64_t base, std::uint64_t size) {
    return size != 0 && base <= (~static_cast<std::uint64_t>(0)) - (size - 1);
}

inline bool rangeContains(std::uint64_t outer_base,
                          std::uint64_t outer_size,
                          std::uint64_t inner_base,
                          std::uint64_t inner_size) {
    if (!rangeNoWrap(outer_base, outer_size) ||
        !rangeNoWrap(inner_base, inner_size)) {
        return false;
    }
    return inner_base >= outer_base &&
           (inner_base - outer_base) <= (outer_size - inner_size);
}

// Half-open ranges [a, a+as) and [b, b+bs) overlap iff their intersection is
// non-empty. Touching boundaries are not an overlap.
inline bool rangeOverlaps(std::uint64_t a,
                          std::uint64_t as,
                          std::uint64_t b,
                          std::uint64_t bs) {
    if (!rangeNoWrap(a, as) || !rangeNoWrap(b, bs)) {
        return false;
    }
    return a < (b + bs) && b < (a + as);
}

}  // namespace hdm
}  // namespace cxl
