#pragma once

// Self-contained ECDSA P-256 (secp256r1) sign/verify used only by the unit
// tests as the callback implementation and fixture signer. It is deliberately
// independent of the library under test and is cross-checked against an
// OpenSSL/LibreSSL known-answer vector in test_registration.cpp.

#include "u2f/sha256.hpp"
#include "u2f/types.hpp"

#include <array>
#include <cstdint>
#include <cstring>

namespace u2ftest::p256 {

using U256 = std::array<uint64_t, 4>; // little-endian limbs

inline constexpr std::array<uint8_t, 32> kFieldPrimeBe = {
    0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

inline constexpr std::array<uint8_t, 32> kOrderBe = {
    0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xBC, 0xE6, 0xFA, 0xAD, 0xA7, 0x17, 0x9E, 0x84,
    0xF3, 0xB9, 0xCA, 0xC2, 0xFC, 0x63, 0x25, 0x51};

inline constexpr std::array<uint8_t, 32> kGeneratorXBe = {
    0x6B, 0x17, 0xD1, 0xF2, 0xE1, 0x2C, 0x42, 0x47,
    0xF8, 0xBC, 0xE6, 0xE5, 0x63, 0xA4, 0x40, 0xF2,
    0x77, 0x03, 0x7D, 0x81, 0x2D, 0xEB, 0x33, 0xA0,
    0xF4, 0xA1, 0x39, 0x45, 0xD8, 0x98, 0xC2, 0x96};

inline constexpr std::array<uint8_t, 32> kGeneratorYBe = {
    0x4F, 0xE3, 0x42, 0xE2, 0xFE, 0x1A, 0x7F, 0x9B,
    0x8E, 0xE7, 0xEB, 0x4A, 0x7C, 0x0F, 0x9E, 0x16,
    0x2B, 0xCE, 0x33, 0x57, 0x6B, 0x31, 0x5E, 0xCE,
    0xCB, 0xB6, 0x40, 0x68, 0x37, 0xBF, 0x51, 0xF5};

inline U256 load_be(const uint8_t* bytes) {
    U256 value{};
    for (std::size_t limb = 0; limb < 4; ++limb) {
        const std::size_t offset = 24u - limb * 8u;
        uint64_t word = 0;
        for (std::size_t byte = 0; byte < 8; ++byte) {
            word = (word << 8) | static_cast<uint64_t>(bytes[offset + byte]);
        }
        value[limb] = word;
    }
    return value;
}

inline void store_be(const U256& value, uint8_t* bytes) {
    for (std::size_t limb = 0; limb < 4; ++limb) {
        const std::size_t offset = 24u - limb * 8u;
        uint64_t word = value[limb];
        for (std::size_t byte = 0; byte < 8; ++byte) {
            bytes[offset + byte] = static_cast<uint8_t>(
                (word >> (56u - byte * 8u)) & 0xFFu);
        }
    }
}

inline U256 constant_from_be(const std::array<uint8_t, 32>& bytes) {
    return load_be(bytes.data());
}

inline int compare(const U256& left, const U256& right) {
    for (int limb = 3; limb >= 0; --limb) {
        if (left[static_cast<std::size_t>(limb)] != right[static_cast<std::size_t>(limb)]) {
            return left[static_cast<std::size_t>(limb)] < right[static_cast<std::size_t>(limb)]
                       ? -1
                       : 1;
        }
    }
    return 0;
}

inline bool is_zero(const U256& value) {
    return value[0] == 0 && value[1] == 0 && value[2] == 0 && value[3] == 0;
}

inline U256 add_mod(const U256& left, const U256& right, const U256& mod) {
    std::array<uint64_t, 5> sum{};
    uint64_t carry = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        __uint128_t total = static_cast<__uint128_t>(left[i]) + right[i] + carry;
        sum[i] = static_cast<uint64_t>(total);
        carry = static_cast<uint64_t>(total >> 64);
    }
    sum[4] = carry;

    bool greater_or_equal = sum[4] != 0;
    if (!greater_or_equal) {
        for (int i = 3; i >= 0; --i) {
            if (sum[static_cast<std::size_t>(i)] != mod[static_cast<std::size_t>(i)]) {
                greater_or_equal =
                    sum[static_cast<std::size_t>(i)] > mod[static_cast<std::size_t>(i)];
                break;
            }
        }
        // Equal to mod also needs reduction to zero; the loop above leaves
        // greater_or_equal false when all limbs equal, handle that here.
        if (compare(U256{sum[0], sum[1], sum[2], sum[3]}, mod) == 0) {
            greater_or_equal = true;
        }
    }

    if (greater_or_equal) {
        uint64_t borrow = 0;
        for (std::size_t i = 0; i < 5; ++i) {
            const uint64_t mod_limb = i < 4 ? mod[i] : 0;
            __uint128_t difference =
                static_cast<__uint128_t>(sum[i]) - mod_limb - borrow;
            sum[i] = static_cast<uint64_t>(difference);
            borrow = static_cast<uint64_t>(difference >> 127);
        }
    }
    return U256{sum[0], sum[1], sum[2], sum[3]};
}

inline U256 sub_mod(const U256& left, const U256& right, const U256& mod) {
    U256 result{};
    uint64_t borrow = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        __uint128_t difference =
            static_cast<__uint128_t>(left[i]) - right[i] - borrow;
        result[i] = static_cast<uint64_t>(difference);
        borrow = static_cast<uint64_t>(difference >> 127);
    }
    if (borrow != 0) {
        uint64_t carry = 0;
        for (std::size_t i = 0; i < 4; ++i) {
            __uint128_t total =
                static_cast<__uint128_t>(result[i]) + mod[i] + carry;
            result[i] = static_cast<uint64_t>(total);
            carry = static_cast<uint64_t>(total >> 64);
        }
    }
    return result;
}

// Multiply two 256-bit residues modulo `mod` via schoolbook product and
// bitwise shift-subtract reduction (no external big-int dependency).
inline U256 mul_mod(const U256& left, const U256& right, const U256& mod) {
    std::array<uint64_t, 8> product{};
    for (std::size_t i = 0; i < 4; ++i) {
        uint64_t carry = 0;
        for (std::size_t j = 0; j < 4; ++j) {
            __uint128_t total = static_cast<__uint128_t>(product[i + j]) +
                               static_cast<__uint128_t>(left[i]) * right[j] + carry;
            product[i + j] = static_cast<uint64_t>(total);
            carry = static_cast<uint64_t>(total >> 64);
        }
        std::size_t index = i + 4;
        while (carry != 0 && index < 8) {
            __uint128_t total = static_cast<__uint128_t>(product[index]) + carry;
            product[index] = static_cast<uint64_t>(total);
            carry = static_cast<uint64_t>(total >> 64);
            ++index;
        }
    }

    std::array<uint64_t, 5> remainder{};
    for (int bit = 511; bit >= 0; --bit) {
        const std::size_t limb_index = static_cast<std::size_t>(bit) / 64u;
        const unsigned int bit_index = static_cast<unsigned int>(bit % 64);
        const uint64_t input_bit = (product[limb_index] >> bit_index) & 1ULL;

        uint64_t shift_carry = input_bit;
        for (std::size_t i = 0; i < 5; ++i) {
            const uint64_t top_bit = remainder[i] >> 63;
            remainder[i] = (remainder[i] << 1) | shift_carry;
            shift_carry = top_bit;
        }

        bool ge = remainder[4] != 0;
        if (!ge) {
            for (int i = 3; i >= 0; --i) {
                if (remainder[static_cast<std::size_t>(i)] != mod[static_cast<std::size_t>(i)]) {
                    ge = remainder[static_cast<std::size_t>(i)] > mod[static_cast<std::size_t>(i)];
                    break;
                }
            }
            if (compare(U256{remainder[0], remainder[1], remainder[2], remainder[3]}, mod) ==
                0) {
                ge = true;
            }
        }
        if (ge) {
            uint64_t borrow = 0;
            for (std::size_t i = 0; i < 5; ++i) {
                const uint64_t mod_limb = i < 4 ? mod[i] : 0;
                __uint128_t difference =
                    static_cast<__uint128_t>(remainder[i]) - mod_limb - borrow;
                remainder[i] = static_cast<uint64_t>(difference);
                borrow = static_cast<uint64_t>(difference >> 127);
            }
        }
    }
    return U256{remainder[0], remainder[1], remainder[2], remainder[3]};
}

inline U256 pow_mod(U256 base, U256 exponent, const U256& mod) {
    U256 result{1, 0, 0, 0};
    for (int bit = 255; bit >= 0; --bit) {
        result = mul_mod(result, result, mod);
        const unsigned int bit_index = static_cast<unsigned int>(bit % 64);
        const std::size_t limb_index = static_cast<std::size_t>(bit) / 64u;
        if (((exponent[limb_index] >> bit_index) & 1ULL) != 0) {
            result = mul_mod(result, base, mod);
        }
    }
    return result;
}

inline U256 inv_mod(const U256& value, const U256& mod) {
    const U256 two{2, 0, 0, 0};
    const U256 exponent = sub_mod(mod, two, mod); // mod - 2 (mod is prime)
    return pow_mod(value, exponent, mod);
}

// Affine point (external representation).
struct Point {
    U256 x{};
    U256 y{};
    bool infinity = true;
};

// Jacobian point: affine (x, y) == (X/Z^2, Y/Z^3). Z == 0 is infinity.
struct JPoint {
    U256 x{};
    U256 y{};
    U256 z{};
};

inline JPoint j_infinity() { return JPoint{}; }

inline JPoint j_from_affine(const Point& point) {
    if (point.infinity) {
        return j_infinity();
    }
    return JPoint{point.x, point.y, U256{1, 0, 0, 0}};
}

inline Point j_to_affine(const JPoint& point, const U256& field_prime) {
    if (is_zero(point.z)) {
        return Point{};
    }
    const U256 z_inverse = inv_mod(point.z, field_prime);
    const U256 z_squared = mul_mod(z_inverse, z_inverse, field_prime);
    const U256 z_cubed = mul_mod(z_squared, z_inverse, field_prime);
    const U256 x = mul_mod(point.x, z_squared, field_prime);
    const U256 y = mul_mod(point.y, z_cubed, field_prime);
    return Point{x, y, false};
}

inline Point generator_point() {
    return Point{constant_from_be(kGeneratorXBe), constant_from_be(kGeneratorYBe), false};
}

// Jacobian doubling for y^2 = x^3 - 3x + b (a == -3 mod p).
inline JPoint j_double(const JPoint& point, const U256& prime) {
    if (is_zero(point.z)) {
        return j_infinity();
    }
    const U256 y_squared = mul_mod(point.y, point.y, prime); // YY
    const U256 y_fourth = mul_mod(y_squared, y_squared, prime); // YYYY
    const U256 x_squared = mul_mod(point.x, point.x, prime); // XX
    const U256 z_squared = mul_mod(point.z, point.z, prime); // ZZ

    // S = 4 * X * YY
    const U256 x_times_yy = mul_mod(point.x, y_squared, prime);
    U256 s = add_mod(x_times_yy, x_times_yy, prime);
    s = add_mod(s, s, prime);

    // M = 3 * (XX - ZZ^2)
    const U256 z_fourth = mul_mod(z_squared, z_squared, prime);
    U256 m = sub_mod(x_squared, z_fourth, prime);
    m = add_mod(add_mod(m, m, prime), m, prime);

    const U256 m_squared = mul_mod(m, m, prime);
    U256 x_new = sub_mod(m_squared, s, prime);
    x_new = sub_mod(x_new, s, prime); // X' = M^2 - 2S

    U256 y_new = sub_mod(s, x_new, prime);
    y_new = mul_mod(m, y_new, prime);
    U256 eight_y4 = add_mod(y_fourth, y_fourth, prime);
    eight_y4 = add_mod(eight_y4, eight_y4, prime);
    eight_y4 = add_mod(eight_y4, eight_y4, prime); // 8 * YYYY
    y_new = sub_mod(y_new, eight_y4, prime);

    const U256 z_new = mul_mod(add_mod(point.y, point.y, prime), point.z, prime);
    return JPoint{x_new, y_new, z_new};
}

// Generic Jacobian addition.
inline JPoint j_add(const JPoint& left, const JPoint& right, const U256& prime) {
    if (is_zero(left.z)) {
        return right;
    }
    if (is_zero(right.z)) {
        return left;
    }

    const U256 z1_squared = mul_mod(left.z, left.z, prime);
    const U256 z2_squared = mul_mod(right.z, right.z, prime);
    const U256 u1 = mul_mod(left.x, z2_squared, prime);
    const U256 u2 = mul_mod(right.x, z1_squared, prime);

    const U256 z2_cubed = mul_mod(z2_squared, right.z, prime);
    const U256 z1_cubed = mul_mod(z1_squared, left.z, prime);
    const U256 s1 = mul_mod(left.y, z2_cubed, prime);
    const U256 s2 = mul_mod(right.y, z1_cubed, prime);

    if (compare(u1, u2) == 0) {
        if (compare(s1, s2) == 0) {
            return j_double(left, prime);
        }
        return j_infinity(); // P + (-P)
    }

    const U256 h = sub_mod(u2, u1, prime); // H = U2 - U1
    const U256 r = sub_mod(s2, s1, prime); // R = S2 - S1
    const U256 h_squared = mul_mod(h, h, prime); // HH
    const U256 h_cubed = mul_mod(h_squared, h, prime); // J = H * HH
    const U256 v = mul_mod(u1, h_squared, prime); // V = U1 * HH

    const U256 r_squared = mul_mod(r, r, prime);
    U256 x_new = sub_mod(r_squared, h_cubed, prime);
    x_new = sub_mod(x_new, v, prime);
    x_new = sub_mod(x_new, v, prime); // X3 = R^2 - J - 2V

    U256 y_new = sub_mod(v, x_new, prime);
    y_new = mul_mod(r, y_new, prime);
    const U256 s1_j = mul_mod(s1, h_cubed, prime);
    y_new = sub_mod(y_new, s1_j, prime);

    const U256 z_new = mul_mod(mul_mod(left.z, right.z, prime), h, prime);
    return JPoint{x_new, y_new, z_new};
}

inline JPoint j_scalar_multiply(const U256& scalar, const JPoint& base,
                                const U256& field_prime) {
    JPoint result = j_infinity();
    for (int bit = 255; bit >= 0; --bit) {
        result = j_double(result, field_prime);
        const unsigned int bit_index = static_cast<unsigned int>(bit % 64);
        const std::size_t limb_index = static_cast<std::size_t>(bit) / 64u;
        if (((scalar[limb_index] >> bit_index) & 1ULL) != 0) {
            result = j_add(result, base, field_prime);
        }
    }
    return result;
}

inline Point scalar_multiply(const U256& scalar, const Point& base,
                             const U256& field_prime) {
    return j_to_affine(j_scalar_multiply(scalar, j_from_affine(base), field_prime),
                       field_prime);
}

inline u2f::P256PublicKey public_key_from_private(const uint8_t private_key[32]) {
    const U256 scalar = load_be(private_key);
    const U256 prime = constant_from_be(kFieldPrimeBe);
    const Point public_point = scalar_multiply(scalar, generator_point(), prime);
    u2f::P256PublicKey key{};
    key.bytes[0] = 0x04;
    store_be(public_point.x, key.bytes.data() + 1);
    store_be(public_point.y, key.bytes.data() + 33);
    return key;
}

// Raw ECDSA verification over a 32-byte digest (z).
inline bool verify_digest(const u2f::P256PublicKey& key, const uint8_t digest[32],
                          const u2f::P256Signature& signature) {
    if (key.bytes[0] != 0x04) {
        return false;
    }
    const U256 prime = constant_from_be(kFieldPrimeBe);
    const U256 order = constant_from_be(kOrderBe);

    const U256 r = load_be(signature.r.data());
    const U256 s = load_be(signature.s.data());
    if (is_zero(r) || compare(r, order) >= 0 || is_zero(s) || compare(s, order) >= 0) {
        return false;
    }

    const Point public_affine{load_be(key.bytes.data() + 1),
                               load_be(key.bytes.data() + 33), false};

    const U256 z = load_be(digest);
    const U256 w = inv_mod(s, order);
    const U256 u1 = mul_mod(z, w, order);
    const U256 u2 = mul_mod(r, w, order);

    const JPoint point1 = j_scalar_multiply(u1, j_from_affine(generator_point()), prime);
    const JPoint point2 = j_scalar_multiply(u2, j_from_affine(public_affine), prime);
    const JPoint combined = j_add(point1, point2, prime);
    const Point result_point = j_to_affine(combined, prime);
    if (result_point.infinity) {
        return false;
    }
    return compare(result_point.x, r) == 0;
}

// Deterministic test signer: k is derived from the private scalar and the
// digest so every fixture signature is reproducible. Retries on the rare
// zero-r/zero-s conditions.
inline void sign_digest(const uint8_t private_key[32], const uint8_t digest[32],
                        u2f::P256Signature& signature) {
    const U256 order = constant_from_be(kOrderBe);
    const U256 prime = constant_from_be(kFieldPrimeBe);
    const U256 private_scalar = load_be(private_key);
    const U256 z = load_be(digest);

    uint8_t seed[64];
    std::memcpy(seed, private_key, 32);
    std::memcpy(seed + 32, digest, 32);
    u2f::Sha256Digest k_digest = u2f::sha256(seed, sizeof(seed));

    for (unsigned int attempt = 0; attempt < 16; ++attempt) {
        U256 k = load_be(k_digest.data());
        if (attempt > 0) {
            k_digest = u2f::sha256(k_digest.data(), k_digest.size());
            k = load_be(k_digest.data());
        }
        if (is_zero(k) || compare(k, order) >= 0) {
            continue;
        }

        const Point ephemeral = scalar_multiply(k, generator_point(), prime);
        if (ephemeral.infinity) {
            continue;
        }
        const U256 r = ephemeral.x;
        if (is_zero(r) || compare(r, order) >= 0) {
            continue;
        }

        const U256 k_inverse = inv_mod(k, order);
        const U256 z_plus_rd = add_mod(z, mul_mod(r, private_scalar, order), order);
        const U256 s = mul_mod(k_inverse, z_plus_rd, order);
        if (is_zero(s) || compare(s, order) >= 0) {
            continue;
        }

        store_be(r, signature.r.data());
        store_be(s, signature.s.data());
        return;
    }
}

// Callback matching the library contract: ECDSA over SHA-256 of the exact
// U2F signed message, as production U2F verifiers do.
inline bool library_verify_callback(const u2f::P256PublicKey& public_key,
                                    const uint8_t* message, std::size_t message_size,
                                    const u2f::P256Signature& signature, void* /*context*/) {
    const u2f::Sha256Digest digest = u2f::sha256(message, message_size);
    return verify_digest(public_key, digest.data(), signature);
}

} // namespace u2ftest::p256
