#pragma once

#include "jpake/random.hpp"
#include "jpake/sha256.hpp"

#include <array>
#include <cstdint>
#include <string_view>

namespace jpake {

struct U256 {
    std::array<std::uint64_t, 4> limbs{};  // little-endian

    static U256 zero();
    static U256 one();
    static U256 from_u64(std::uint64_t value);
    static U256 from_bytes_be(const std::uint8_t* bytes);
    static U256 from_bytes_be(const FixedBytes<32>& bytes);
    static U256 from_hex(std::string_view hex);

    FixedBytes<32> to_bytes_be() const;
    std::string to_hex() const;
    void clear();
    bool is_zero() const;
};

int compare_u256(const U256& left, const U256& right);
bool operator==(const U256& left, const U256& right);
bool operator!=(const U256& left, const U256& right);

U256 add_mod(const U256& left, const U256& right, const U256& modulus);
U256 sub_mod(const U256& left, const U256& right, const U256& modulus);
U256 mul_mod(const U256& left, const U256& right, const U256& modulus);
U256 pow_mod(const U256& base, const U256& exponent, const U256& modulus);
U256 inverse_mod_prime(const U256& value, const U256& modulus);
U256 reduce_mod_n(const U256& value);

const U256& p256_p();
const U256& p256_n();
const U256& p256_b();

struct Point {
    U256 x;
    U256 y;
    bool infinity = true;
};

struct JacobianPoint {
    U256 x;
    U256 y;
    U256 z;
    bool infinity = true;
};

const Point& p256_generator();

bool same_point(const Point& left, const Point& right);
bool is_valid_curve_point(const Point& point);
Point decode_uncompressed_point(const Bytes& wire);
Bytes encode_uncompressed_point(const Point& point);

Point point_add(const Point& left, const Point& right);
Point point_subtract(const Point& left, const Point& right);
Point scalar_multiply(const Point& base, const U256& scalar);

U256 random_scalar_below(const U256& upper, const RandomBytes& random_source);
U256 random_nonce_scalar(const RandomBytes& random_source);

}  // namespace jpake
