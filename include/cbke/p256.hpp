#pragma once

#include "cbke/common.hpp"

namespace cbke::p256 {

constexpr std::size_t COORD_BYTES = 32;
constexpr std::size_t COMPRESSED_POINT_BYTES = 33;
constexpr std::size_t UNCOMPRESSED_POINT_BYTES = 65;

/// Curve / hash suite identifiers carried by the CBKE ECQV certificate.
/// 0x0D is the Zigbee CBKE suite-2 curve identifier (NIST P-256);
/// 0x02 identifies SHA-256 in this library's certificate profile.
constexpr std::uint8_t CURVE_ID_P256 = 0x0d;
constexpr std::uint8_t HASH_ID_SHA256 = 0x02;
constexpr std::uint16_t CBKE_SUITE_P256_SHA256 = 0x0002;

/// Affine NIST P-256 point with big-endian coordinate bytes. `infinity` is
/// true for the point at infinity (coordinates are then zero).
struct AffinePoint {
    bool infinity = true;
    std::array<std::uint8_t, COORD_BYTES> x{};
    std::array<std::uint8_t, COORD_BYTES> y{};

    bool operator==(const AffinePoint& other) const {
        if (infinity || other.infinity) {
            return infinity == other.infinity;
        }
        return x == other.x && y == other.y;
    }
    bool operator!=(const AffinePoint& other) const { return !(*this == other); }
};

/// Parses a SEC1 point: 33-byte compressed (prefix 0x02/0x03 + X) or
/// 65-byte uncompressed (0x04 + X + Y). Enforces coordinate range and
/// curve membership; compressed points are rebuilt with the native square
/// root and parity selection.
Result<AffinePoint> decode_point(const std::uint8_t* data, std::size_t length);
Result<AffinePoint> decode_point(const Bytes& wire);

/// Serializes a non-infinity point as 33-byte compressed SEC1 form.
Bytes encode_compressed(const AffinePoint& point);

/// Serializes a non-infinity point as 65-byte uncompressed SEC1 form.
Bytes encode_uncompressed(const AffinePoint& point);

/// Returns true iff the affine point satisfies y^2 = x^3 - 3x + b (mod p).
bool is_on_curve(const AffinePoint& point);
bool is_infinity(const AffinePoint& point);

/// Native Jacobian-coordinate double-and-add scalar multiplication.
/// `scalar_be` is a 32-byte big-endian scalar (reduced modulo the group
/// order n internally).
AffinePoint scalar_mul(const AffinePoint& base, const std::uint8_t scalar_be[32]);
AffinePoint scalar_mul(const AffinePoint& base, const Bytes& scalar_be);

/// Affine point addition (handles doubling, negation and infinity).
AffinePoint point_add(const AffinePoint& left, const AffinePoint& right);

/// The P-256 generator G.
AffinePoint generator();

/// A 256-bit scalar in big-endian encoding; arithmetic is modulo n.
struct Scalar {
    std::array<std::uint8_t, COORD_BYTES> be{};
};

Scalar scalar_from_bytes(const std::uint8_t* data);
Scalar scalar_from_bytes(const Bytes& data);
Scalar scalar_from_u64(std::uint64_t value);

bool scalar_is_zero(const Scalar& scalar);
/// True for 1 <= scalar < n (valid private/ephemeral scalar).
bool scalar_is_valid(const Scalar& scalar);

Scalar scalar_add_mod_n(const Scalar& left, const Scalar& right);
Scalar scalar_mul_mod_n(const Scalar& left, const Scalar& right);

/// ECMQV window value w(P) = 2^128 + (x(P) mod 2^128) as a scalar.
Scalar ecmqv_window(const AffinePoint& point);

} // namespace cbke::p256
