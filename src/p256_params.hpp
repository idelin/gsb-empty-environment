#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace u2f::internal {

// NIST P-256 field modulus p =
// 2^256 - 2^224 + 2^192 + 2^96 - 1, big-endian.
constexpr std::array<uint8_t, 32> kP256FieldPrime = {
    0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

// NIST P-256 curve order n, big-endian.
constexpr std::array<uint8_t, 32> kP256Order = {
    0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xBC, 0xE6, 0xFA, 0xAD, 0xA7, 0x17, 0x9E, 0x84,
    0xF3, 0xB9, 0xCA, 0xC2, 0xFC, 0x63, 0x25, 0x51};

// Unsigned big-endian comparison: returns true iff `a < b`.
inline bool be_bytes_less(const uint8_t* a, const uint8_t* b, std::size_t length) noexcept {
    for (std::size_t i = 0; i < length; ++i) {
        if (a[i] != b[i]) {
            return a[i] < b[i];
        }
    }
    return false;
}

inline bool be_bytes_equal(const uint8_t* a, const uint8_t* b, std::size_t length) noexcept {
    for (std::size_t i = 0; i < length; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

// Structural range check for a P-256 field coordinate. Full curve-on-curve
// validation is performed by the ECDSA callback / crypto provider.
inline bool p256_coordinate_in_field(const uint8_t coordinate[32]) noexcept {
    return be_bytes_less(coordinate, kP256FieldPrime.data(), 32);
}

// Range check for an ECDSA scalar: 1 <= scalar < n.
inline bool p256_scalar_in_order(const uint8_t scalar[32]) noexcept {
    bool nonzero = false;
    for (std::size_t i = 0; i < 32; ++i) {
        if (scalar[i] != 0) {
            nonzero = true;
            break;
        }
    }
    return nonzero && be_bytes_less(scalar, kP256Order.data(), 32);
}

} // namespace u2f::internal
