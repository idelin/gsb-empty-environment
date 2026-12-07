#include "cbke/p256.hpp"

#include <cstring>

namespace cbke::p256 {

namespace {

using Limbs = std::array<std::uint64_t, 4>; // little-endian, limb 0 = low 64 bits

constexpr const char* P_HEX =
    "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff";
constexpr const char* N_HEX =
    "ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551";
constexpr const char* B_HEX =
    "5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b";
constexpr const char* GX_HEX =
    "6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296";
constexpr const char* GY_HEX =
    "4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5";
constexpr const char* SQRT_EXP_HEX =
    "3fffffffc0000000400000000000000000000000400000000000000000000000";
constexpr const char* P_MINUS_2_HEX =
    "ffffffff00000001000000000000000000000000fffffffffffffffffffffffd";

Limbs limbs_from_be32(const std::uint8_t* p) {
    Limbs limbs{};
    limbs[3] = load_be64(p + 0);
    limbs[2] = load_be64(p + 8);
    limbs[1] = load_be64(p + 16);
    limbs[0] = load_be64(p + 24);
    return limbs;
}

void be32_from_limbs(const Limbs& limbs, std::uint8_t* out) {
    store_be64(out + 0, limbs[3]);
    store_be64(out + 8, limbs[2]);
    store_be64(out + 16, limbs[1]);
    store_be64(out + 24, limbs[0]);
}

Limbs limbs_from_hex(const char* hex) {
    Bytes raw = hex_decode(std::string_view(hex));
    return limbs_from_be32(raw.data());
}

bool limbs_zero(const Limbs& a) {
    return a[0] == 0 && a[1] == 0 && a[2] == 0 && a[3] == 0;
}

bool limbs_ge(const Limbs& a, const Limbs& b) {
    for (int i = 3; i >= 0; --i) {
        if (a[i] != b[i]) {
            return a[i] > b[i];
        }
    }
    return true;
}

void raw_sub(const Limbs& a, const Limbs& b, Limbs& out) {
    std::uint64_t borrow = 0;
    for (int i = 0; i < 4; ++i) {
        std::uint64_t diff = a[i] - b[i];
        std::uint64_t borrow1 = a[i] < b[i] ? 1ULL : 0ULL;
        std::uint64_t result = diff - borrow;
        std::uint64_t borrow2 = diff < borrow ? 1ULL : 0ULL;
        borrow = borrow1 | borrow2;
        out[i] = result;
    }
}

/// Generic 256-bit Montgomery context for an odd modulus. Field elements used
/// by point arithmetic stay in Montgomery form; the public byte boundary
/// converts to/from canonical big-endian residues.
struct Montgomery256 {
    Limbs modulus{};
    std::uint64_t n_prime = 0; // -modulus^{-1} mod 2^64
    Limbs r{};                 // 2^256 mod modulus (Montgomery identity)
    Limbs r_squared{};         // 2^512 mod modulus

    explicit Montgomery256(const Limbs& mod) : modulus(mod) {
        std::uint64_t inverse = 1; // inverse of odd modulus[0] modulo 2
        for (int iteration = 0; iteration < 6; ++iteration) {
            std::uint64_t product_low =
                static_cast<std::uint64_t>((__uint128_t)modulus[0] * inverse);
            std::uint64_t factor = 2ULL - product_low; // wraps modulo 2^64
            inverse = static_cast<std::uint64_t>((__uint128_t)inverse * factor);
        }
        n_prime = 0ULL - inverse;

        Limbs current{1, 0, 0, 0};
        for (int i = 0; i < 512; ++i) {
            Limbs doubled;
            add_mod(current, current, doubled);
            current = doubled;
            if (i == 255) {
                r = current;
            }
        }
        r_squared = current;
    }

    void add_mod(const Limbs& a, const Limbs& b, Limbs& out) const {
        Limbs sum{};
        std::uint64_t carry = 0;
        for (int i = 0; i < 4; ++i) {
            __uint128_t cur = (__uint128_t)a[i] + b[i] + carry;
            sum[i] = static_cast<std::uint64_t>(cur);
            carry = static_cast<std::uint64_t>(cur >> 64);
        }
        if (carry != 0 || limbs_ge(sum, modulus)) {
            raw_sub(sum, modulus, out);
        } else {
            out = sum;
        }
    }

    void sub_mod(const Limbs& a, const Limbs& b, Limbs& out) const {
        Limbs difference{};
        std::uint64_t borrow = 0;
        for (int i = 0; i < 4; ++i) {
            std::uint64_t diff = a[i] - b[i];
            std::uint64_t borrow1 = a[i] < b[i] ? 1ULL : 0ULL;
            difference[i] = diff - borrow;
            std::uint64_t borrow2 = diff < borrow ? 1ULL : 0ULL;
            borrow = borrow1 | borrow2;
        }
        if (borrow == 0) {
            out = difference;
        } else {
            // Canonical inputs satisfy a < b here: result is modulus - (b - a).
            Limbs b_minus_a{};
            raw_sub(b, a, b_minus_a);
            raw_sub(modulus, b_minus_a, out);
        }
    }

    /// Montgomery multiplication: out = a*b*R^{-1} mod modulus for Montgomery
    /// domain inputs (or arbitrary residues when paired with conversions).
    void mont_mul(const Limbs& a, const Limbs& b, Limbs& out) const {
        std::uint64_t t[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0};

        for (int i = 0; i < 4; ++i) {
            std::uint64_t carry = 0;
            for (int j = 0; j < 4; ++j) {
                __uint128_t cur =
                    (__uint128_t)t[i + j] + (__uint128_t)a[i] * b[j] + carry;
                t[i + j] = static_cast<std::uint64_t>(cur);
                carry = static_cast<std::uint64_t>(cur >> 64);
            }
            int k = i + 4;
            while (carry != 0 && k < 9) {
                __uint128_t cur = (__uint128_t)t[k] + carry;
                t[k] = static_cast<std::uint64_t>(cur);
                carry = static_cast<std::uint64_t>(cur >> 64);
                ++k;
            }
        }

        for (int i = 0; i < 4; ++i) {
            std::uint64_t multiplier =
                static_cast<std::uint64_t>((__uint128_t)t[i] * n_prime);
            std::uint64_t carry = 0;
            for (int j = 0; j < 4; ++j) {
                __uint128_t cur = (__uint128_t)t[i + j] +
                                  (__uint128_t)multiplier * modulus[j] + carry;
                t[i + j] = static_cast<std::uint64_t>(cur);
                carry = static_cast<std::uint64_t>(cur >> 64);
            }
            int k = i + 4;
            while (carry != 0 && k < 9) {
                __uint128_t cur = (__uint128_t)t[k] + carry;
                t[k] = static_cast<std::uint64_t>(cur);
                carry = static_cast<std::uint64_t>(cur >> 64);
                ++k;
            }
        }

        Limbs low{t[4], t[5], t[6], t[7]};
        std::uint64_t top = t[8];
        if (top != 0 || limbs_ge(low, modulus)) {
            Limbs reduced{};
            std::uint64_t borrow = 0;
            for (int j = 0; j < 4; ++j) {
                std::uint64_t diff = low[j] - modulus[j];
                std::uint64_t borrow1 = low[j] < modulus[j] ? 1ULL : 0ULL;
                reduced[j] = diff - borrow;
                std::uint64_t borrow2 = diff < borrow ? 1ULL : 0ULL;
                borrow = borrow1 | borrow2;
            }
            (void)top;
            (void)borrow;
            out = reduced;
        } else {
            out = low;
        }
    }

    void to_montgomery(const Limbs& normal, Limbs& out) const {
        mont_mul(normal, r_squared, out);
    }

    void from_montgomery(const Limbs& montgomery, Limbs& out) const {
        Limbs one{1, 0, 0, 0};
        mont_mul(montgomery, one, out);
    }

    void mul_normal(const Limbs& a, const Limbs& b, Limbs& out) const {
        Limbs a_mont{}, b_mont{}, product_mont{};
        to_montgomery(a, a_mont);
        to_montgomery(b, b_mont);
        mont_mul(a_mont, b_mont, product_mont);
        from_montgomery(product_mont, out);
    }

    void pow_montgomery(const Limbs& base, const std::uint8_t exponent[32],
                        Limbs& out) const {
        out = r; // Montgomery representation of 1
        for (int byte_index = 0; byte_index < 32; ++byte_index) {
            std::uint8_t exponent_byte = exponent[byte_index];
            for (int mask = 0x80; mask != 0; mask >>= 1) {
            Limbs squared{};
            mont_mul(out, out, squared);
            out = squared;
            if ((exponent_byte & static_cast<std::uint8_t>(mask)) != 0) {
                Limbs multiplied{};
                mont_mul(out, base, multiplied);
                out = multiplied;
            }
            }
        }
    }
};

const Montgomery256& field_context() {
    static Montgomery256 context(limbs_from_hex(P_HEX));
    return context;
}

const Montgomery256& scalar_context() {
    static Montgomery256 context(limbs_from_hex(N_HEX));
    return context;
}

Limbs f_add(const Limbs& a, const Limbs& b) {
    Limbs result{};
    field_context().add_mod(a, b, result);
    return result;
}

Limbs f_sub(const Limbs& a, const Limbs& b) {
    Limbs result{};
    field_context().sub_mod(a, b, result);
    return result;
}

Limbs f_mul(const Limbs& a, const Limbs& b) {
    Limbs result{};
    field_context().mont_mul(a, b, result);
    return result;
}

Limbs f_sqr(const Limbs& a) {
    return f_mul(a, a);
}

Limbs f_pow(const Limbs& base, const std::uint8_t exponent[32]) {
    Limbs result{};
    field_context().pow_montgomery(base, exponent, result);
    return result;
}

Limbs f_inv(const Limbs& value) {
    Bytes exponent = hex_decode(std::string_view(P_MINUS_2_HEX));
    return f_pow(value, exponent.data());
}

Limbs m_from_big_endian(const std::uint8_t bytes[32]) {
    Limbs normal = limbs_from_be32(bytes);
    Limbs montgomery{};
    field_context().to_montgomery(normal, montgomery);
    return montgomery;
}

void m_to_big_endian(const Limbs& montgomery, std::uint8_t out[32]) {
    Limbs normal{};
    field_context().from_montgomery(montgomery, normal);
    be32_from_limbs(normal, out);
}

Limbs m_from_u64(std::uint64_t value) {
    Limbs normal{value, 0, 0, 0};
    Limbs montgomery{};
    field_context().to_montgomery(normal, montgomery);
    return montgomery;
}

const Limbs& a_mont() {
    static const Limbs value = [] {
        Limbs a = limbs_from_hex(P_HEX);
        a[0] -= 3; // p - 3, no borrow: p low limb is 2^64 - 1
        Limbs montgomery{};
        field_context().to_montgomery(a, montgomery);
        return montgomery;
    }();
    return value;
}

const Limbs& b_mont() {
    static const Limbs value = [] {
        Limbs b = limbs_from_hex(B_HEX);
        Limbs montgomery{};
        field_context().to_montgomery(b, montgomery);
        return montgomery;
    }();
    return value;
}

const Limbs& two_mont() {
    static const Limbs value = m_from_u64(2);
    return value;
}

const Limbs& three_mont() {
    static const Limbs value = m_from_u64(3);
    return value;
}

const Limbs& four_mont() {
    static const Limbs value = m_from_u64(4);
    return value;
}

const Limbs& eight_mont() {
    static const Limbs value = m_from_u64(8);
    return value;
}

const std::uint8_t* sqrt_exponent_bytes() {
    static const Bytes exponent = hex_decode(std::string_view(SQRT_EXP_HEX));
    return exponent.data();
}

struct MPoint {
    bool infinity = false;
    Limbs x{};
    Limbs y{};
};

struct MJac {
    bool infinity = false;
    Limbs x{};
    Limbs y{};
    Limbs z{};
};

MPoint m_from_public(const AffinePoint& point) {
    if (point.infinity) {
        return MPoint{true, Limbs{}, Limbs{}};
    }
    return MPoint{false, m_from_big_endian(point.x.data()),
                   m_from_big_endian(point.y.data())};
}

AffinePoint public_from_m(const MPoint& point) {
    AffinePoint result;
    if (point.infinity) {
        result.infinity = true;
        return result;
    }
    result.infinity = false;
    m_to_big_endian(point.x, result.x.data());
    m_to_big_endian(point.y, result.y.data());
    return result;
}

bool m_on_curve(const MPoint& point) {
    if (point.infinity) {
        return false;
    }
    Limbs y_squared = f_sqr(point.y);
    Limbs x_squared = f_sqr(point.x);
    Limbs x_cubed = f_mul(x_squared, point.x);
    Limbs ax = f_mul(a_mont(), point.x);
    Limbs right = f_add(f_add(x_cubed, ax), b_mont());
    return y_squared == right;
}

Result<AffinePoint> decompress_compressed(std::uint8_t prefix,
                                         const std::uint8_t x_bytes[32]) {
    Limbs x_normal = limbs_from_be32(x_bytes);
    if (limbs_ge(x_normal, field_context().modulus)) {
        return Error::PointOutOfRange;
    }

    Limbs x = m_from_big_endian(x_bytes);
    Limbs x_squared = f_sqr(x);
    Limbs x_cubed = f_mul(x_squared, x);
    Limbs right = f_add(f_add(x_cubed, f_mul(a_mont(), x)), b_mont());

    Limbs y = f_pow(right, sqrt_exponent_bytes());
    if (f_sqr(y) != right) {
        return Error::PointNotOnCurve;
    }

    std::uint8_t y_bytes[32];
    m_to_big_endian(y, y_bytes);
    bool y_is_odd = (y_bytes[31] & 0x01u) != 0;
    bool want_odd = (prefix == 0x03);
    if (y_is_odd != want_odd) {
        Limbs zero{};
        y = f_sub(zero, y);
    }

    MPoint rebuilt{false, x, y};
    if (!m_on_curve(rebuilt)) {
        return Error::PointNotOnCurve;
    }
    return public_from_m(rebuilt);
}

MJac jac_double(const MJac& point) {
    if (point.infinity || limbs_zero(point.y)) {
        return MJac{true, Limbs{}, Limbs{}, Limbs{}};
    }

    Limbs x = point.x;
    Limbs y = point.y;
    Limbs z = point.z;

    Limbs y_squared = f_sqr(y);
    Limbs s = f_mul(four_mont(), f_mul(x, y_squared));
    Limbs z_squared = f_sqr(z);
    Limbs z_fourth = f_sqr(z_squared);
    Limbs x_squared = f_sqr(x);
    Limbs m = f_mul(three_mont(), f_sub(x_squared, z_fourth));

    Limbs x3 = f_sub(f_sqr(m), f_add(s, s));
    Limbs y_fourth = f_sqr(y_squared);
    Limbs y3 = f_sub(f_mul(m, f_sub(s, x3)), f_mul(eight_mont(), y_fourth));
    Limbs z3 = f_mul(f_mul(two_mont(), y), z);

    return MJac{false, x3, y3, z3};
}

/// Adds an affine point (Z = 1) to a Jacobian point using mixed formulas.
MJac jac_add_affine(const MJac& jacobian, const MPoint& affine) {
    Limbs z1_squared = f_sqr(jacobian.z);
    Limbs z1_cubed = f_mul(z1_squared, jacobian.z);

    // Classic Jacobian P=(X1,Y1,Z1) plus affine Q=(X2,Y2), i.e. Z2 = 1:
    //   U1 = X1, U2 = X2*Z1^2, S1 = Y1, S2 = Y2*Z1^3.
    Limbs u1 = jacobian.x;
    Limbs u2 = f_mul(affine.x, z1_squared);
    Limbs s1 = jacobian.y;
    Limbs s2 = f_mul(affine.y, z1_cubed);

    Limbs h = f_sub(u2, u1);
    Limbs r = f_sub(s2, s1);

    if (limbs_zero(h)) {
        if (limbs_zero(r)) {
            return jac_double(jacobian);
        }
        return MJac{true, Limbs{}, Limbs{}, Limbs{}};
    }

    Limbs h_squared = f_sqr(h);
    Limbs h_cubed = f_mul(h, h_squared);
    Limbs u1_h_squared = f_mul(u1, h_squared);

    Limbs x3 = f_sub(f_sub(f_sqr(r), h_cubed),
                     f_add(u1_h_squared, u1_h_squared));
    Limbs y3 = f_sub(f_mul(r, f_sub(u1_h_squared, x3)),
                     f_mul(s1, h_cubed));
    Limbs z3 = f_mul(jacobian.z, h);

    return MJac{false, x3, y3, z3};
}

void reduce_scalar_mod_n(const std::uint8_t scalar[32], std::uint8_t out[32]) {
    Limbs value = limbs_from_be32(scalar);
    if (limbs_ge(value, scalar_context().modulus)) {
        Limbs reduced{};
        raw_sub(value, scalar_context().modulus, reduced);
        value = reduced;
    }
    be32_from_limbs(value, out);
}

} // namespace

Result<AffinePoint> decode_point(const std::uint8_t* data, std::size_t length) {
    if (data == nullptr) {
        return Error::InvalidEncoding;
    }
    if (length == COMPRESSED_POINT_BYTES) {
        std::uint8_t prefix = data[0];
        if (prefix != 0x02u && prefix != 0x03u) {
            return Error::BadPointEncoding;
        }
        return decompress_compressed(prefix, data + 1);
    }
    if (length == UNCOMPRESSED_POINT_BYTES) {
        if (data[0] != 0x04u) {
            return Error::BadPointEncoding;
        }
        const std::uint8_t* x_bytes = data + 1;
        const std::uint8_t* y_bytes = data + 33;
        Limbs x_normal = limbs_from_be32(x_bytes);
        Limbs y_normal = limbs_from_be32(y_bytes);
        if (limbs_ge(x_normal, field_context().modulus) ||
            limbs_ge(y_normal, field_context().modulus)) {
            return Error::PointOutOfRange;
        }
        AffinePoint point;
        point.infinity = false;
        std::memcpy(point.x.data(), x_bytes, COORD_BYTES);
        std::memcpy(point.y.data(), y_bytes, COORD_BYTES);
        if (!is_on_curve(point)) {
            return Error::PointNotOnCurve;
        }
        return point;
    }
    return Error::BadPointEncoding;
}

Result<AffinePoint> decode_point(const Bytes& wire) {
    return decode_point(wire.data(), wire.size());
}

Bytes encode_compressed(const AffinePoint& point) {
    Bytes encoded(COMPRESSED_POINT_BYTES, 0);
    if (point.infinity) {
        return Bytes{};
    }
    encoded[0] = (point.y[COORD_BYTES - 1] & 0x01u) ? 0x03u : 0x02u;
    std::memcpy(encoded.data() + 1, point.x.data(), COORD_BYTES);
    return encoded;
}

Bytes encode_uncompressed(const AffinePoint& point) {
    Bytes encoded(UNCOMPRESSED_POINT_BYTES, 0);
    if (point.infinity) {
        return Bytes{};
    }
    encoded[0] = 0x04u;
    std::memcpy(encoded.data() + 1, point.x.data(), COORD_BYTES);
    std::memcpy(encoded.data() + 33, point.y.data(), COORD_BYTES);
    return encoded;
}

bool is_on_curve(const AffinePoint& point) {
    if (point.infinity) {
        return true;
    }
    return m_on_curve(m_from_public(point));
}

bool is_infinity(const AffinePoint& point) {
    return point.infinity;
}

AffinePoint scalar_mul(const AffinePoint& base, const std::uint8_t scalar_be[32]) {
    if (base.infinity) {
        return AffinePoint{};
    }

    std::uint8_t scalar[32];
    reduce_scalar_mod_n(scalar_be, scalar);

    MPoint base_mont = m_from_public(base);
    MJac accumulator{true, Limbs{}, Limbs{}, Limbs{}};

    for (std::size_t byte_index = 0; byte_index < COORD_BYTES; ++byte_index) {
        for (int mask = 0x80; mask != 0; mask >>= 1) {
            if (!accumulator.infinity) {
                accumulator = jac_double(accumulator);
            }
            if ((scalar[byte_index] & static_cast<std::uint8_t>(mask)) != 0) {
                if (accumulator.infinity) {
                    accumulator = MJac{false, base_mont.x, base_mont.y,
                                       field_context().r};
                } else {
                    accumulator = jac_add_affine(accumulator, base_mont);
                }
            }
        }
    }

    if (accumulator.infinity) {
        return AffinePoint{};
    }

    Limbs z_inverse = f_inv(accumulator.z);
    Limbs z_inverse_squared = f_sqr(z_inverse);
    Limbs z_inverse_cubed = f_mul(z_inverse_squared, z_inverse);

    MPoint result{false,
                  f_mul(accumulator.x, z_inverse_squared),
                  f_mul(accumulator.y, z_inverse_cubed)};
    return public_from_m(result);
}

AffinePoint scalar_mul(const AffinePoint& base, const Bytes& scalar_be) {
    if (scalar_be.size() != COORD_BYTES) {
        return AffinePoint{};
    }
    return scalar_mul(base, scalar_be.data());
}

AffinePoint point_add(const AffinePoint& left, const AffinePoint& right) {
    if (left.infinity) {
        return right;
    }
    if (right.infinity) {
        return left;
    }

    MPoint a = m_from_public(left);
    MPoint b = m_from_public(right);
    Limbs zero{};

    if (a.x == b.x && f_add(a.y, b.y) == zero) {
        return AffinePoint{};
    }

    Limbs slope{};
    if (a.x == b.x && a.y == b.y) {
        Limbs numerator = f_add(f_mul(three_mont(), f_sqr(a.x)), a_mont());
        Limbs denominator = f_mul(two_mont(), a.y);
        slope = f_mul(numerator, f_inv(denominator));
    } else {
        Limbs numerator = f_sub(b.y, a.y);
        Limbs denominator = f_sub(b.x, a.x);
        slope = f_mul(numerator, f_inv(denominator));
    }

    Limbs x3 = f_sub(f_sub(f_sqr(slope), a.x), b.x);
    Limbs y3 = f_sub(f_mul(slope, f_sub(a.x, x3)), a.y);
    return public_from_m(MPoint{false, x3, y3});
}

AffinePoint generator() {
    Bytes wire = hex_decode(std::string("04") + GX_HEX + GY_HEX);
    Result<AffinePoint> point = decode_point(wire);
    return point.value();
}

Scalar scalar_from_bytes(const std::uint8_t* data) {
    Scalar scalar;
    std::memcpy(scalar.be.data(), data, COORD_BYTES);
    return scalar;
}

Scalar scalar_from_bytes(const Bytes& data) {
    Scalar scalar;
    if (data.size() == COORD_BYTES) {
        std::memcpy(scalar.be.data(), data.data(), COORD_BYTES);
    }
    return scalar;
}

Scalar scalar_from_u64(std::uint64_t value) {
    Scalar scalar;
    store_be64(scalar.be.data() + 24, value);
    return scalar;
}

bool scalar_is_zero(const Scalar& scalar) {
    return limbs_zero(limbs_from_be32(scalar.be.data()));
}

bool scalar_is_valid(const Scalar& scalar) {
    Limbs value = limbs_from_be32(scalar.be.data());
    return !limbs_zero(value) && limbs_ge(scalar_context().modulus, value);
}

Scalar scalar_add_mod_n(const Scalar& left, const Scalar& right) {
    Limbs a = limbs_from_be32(left.be.data());
    Limbs b = limbs_from_be32(right.be.data());
    if (limbs_ge(a, scalar_context().modulus)) {
        Limbs reduced{};
        raw_sub(a, scalar_context().modulus, reduced);
        a = reduced;
    }
    if (limbs_ge(b, scalar_context().modulus)) {
        Limbs reduced{};
        raw_sub(b, scalar_context().modulus, reduced);
        b = reduced;
    }
    Limbs sum{};
    scalar_context().add_mod(a, b, sum);
    Scalar result;
    be32_from_limbs(sum, result.be.data());
    return result;
}

Scalar scalar_mul_mod_n(const Scalar& left, const Scalar& right) {
    Limbs a = limbs_from_be32(left.be.data());
    Limbs b = limbs_from_be32(right.be.data());
    if (limbs_ge(a, scalar_context().modulus)) {
        Limbs reduced{};
        raw_sub(a, scalar_context().modulus, reduced);
        a = reduced;
    }
    if (limbs_ge(b, scalar_context().modulus)) {
        Limbs reduced{};
        raw_sub(b, scalar_context().modulus, reduced);
        b = reduced;
    }
    Limbs product{};
    scalar_context().mul_normal(a, b, product);
    Scalar result;
    be32_from_limbs(product, result.be.data());
    return result;
}

Scalar ecmqv_window(const AffinePoint& point) {
    Scalar window;
    window.be[15] = 0x01u; // 2^128
    std::memcpy(window.be.data() + 16, point.x.data() + 16, 16);
    return window;
}

} // namespace cbke::p256
