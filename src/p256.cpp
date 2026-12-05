#include "jpake/p256.hpp"

#include "jpake/error.hpp"

#include <limits>

namespace jpake {

namespace {

int hex_nibble(char value) {
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    throw JpakeError(ErrorCode::InvalidArgument, "invalid hexadecimal scalar");
}

struct U512 {
    std::array<std::uint64_t, 8> limbs{};  // little-endian
};

U512 multiply_full(const U256& left, const U256& right) {
    U512 product;
    for (int i = 0; i < 4; ++i) {
        std::uint64_t carry = 0;
        for (int j = 0; j < 4; ++j) {
            unsigned __int128 current =
                static_cast<unsigned __int128>(left.limbs[static_cast<std::size_t>(i)]) *
                    right.limbs[static_cast<std::size_t>(j)] +
                product.limbs[static_cast<std::size_t>(i + j)] + carry;
            product.limbs[static_cast<std::size_t>(i + j)] =
                static_cast<std::uint64_t>(current);
            carry = static_cast<std::uint64_t>(current >> 64);
        }
        product.limbs[static_cast<std::size_t>(i + 4)] += carry;
    }
    return product;
}

std::array<std::uint64_t, 5> multiply_small(const U256& value, std::uint64_t scalar) {
    std::array<std::uint64_t, 5> product{};
    std::uint64_t carry = 0;
    for (int i = 0; i < 4; ++i) {
        unsigned __int128 current =
            static_cast<unsigned __int128>(value.limbs[static_cast<std::size_t>(i)]) * scalar +
            product[static_cast<std::size_t>(i)] + carry;
        product[static_cast<std::size_t>(i)] = static_cast<std::uint64_t>(current);
        carry = static_cast<std::uint64_t>(current >> 64);
    }
    product[4] = carry;
    return product;
}

int compare_five(const std::array<std::uint64_t, 5>& left,
                  const std::array<std::uint64_t, 5>& right) {
    for (int i = 4; i >= 0; --i) {
        if (left[static_cast<std::size_t>(i)] != right[static_cast<std::size_t>(i)]) {
            return left[static_cast<std::size_t>(i)] < right[static_cast<std::size_t>(i)] ? -1 : 1;
        }
    }
    return 0;
}

U256 reduce_bitwise(const U512& value, const U256& modulus) {
    U256 remainder{};
    for (int bit = 511; bit >= 0; --bit) {
        const std::uint64_t input_bit =
            (value.limbs[static_cast<std::size_t>(bit / 64)] >> (bit % 64)) & 1ULL;
        std::uint64_t carry = input_bit;
        for (int limb = 0; limb < 4; ++limb) {
            const std::uint64_t top_bit = remainder.limbs[static_cast<std::size_t>(limb)] >> 63;
            remainder.limbs[static_cast<std::size_t>(limb)] =
                (remainder.limbs[static_cast<std::size_t>(limb)] << 1) | carry;
            carry = top_bit;
        }
        const bool overflow = carry != 0;
        if (overflow || compare_u256(remainder, modulus) >= 0) {
            std::uint64_t borrow = 0;
            for (int limb = 0; limb < 4; ++limb) {
                unsigned __int128 difference =
                    static_cast<unsigned __int128>(remainder.limbs[static_cast<std::size_t>(limb)]) -
                    modulus.limbs[static_cast<std::size_t>(limb)] - borrow;
                remainder.limbs[static_cast<std::size_t>(limb)] =
                    static_cast<std::uint64_t>(difference);
                borrow = static_cast<std::uint64_t>(difference >> 127);
            }
        }
    }
    return remainder;
}

U256 reduce_512(const U512& value, const U256& modulus) {
    if (modulus.is_zero()) {
        throw JpakeError(ErrorCode::InvalidArgument, "modulus must be nonzero");
    }
    if (modulus.limbs[3] == 0) {
        return reduce_bitwise(value, modulus);
    }

    U256 remainder{};
    for (int limb_index = 7; limb_index >= 0; --limb_index) {
        std::array<std::uint64_t, 5> numerator = {
            value.limbs[static_cast<std::size_t>(limb_index)],
            remainder.limbs[0], remainder.limbs[1],
            remainder.limbs[2], remainder.limbs[3]};

        const unsigned __int128 top_window =
            (static_cast<unsigned __int128>(numerator[4]) << 64) | numerator[3];
        const unsigned __int128 quotient_wide = top_window / modulus.limbs[3];
        std::uint64_t quotient = quotient_wide > std::numeric_limits<std::uint64_t>::max()
                                     ? std::numeric_limits<std::uint64_t>::max()
                                     : static_cast<std::uint64_t>(quotient_wide);

        auto product = multiply_small(modulus, quotient);
        while (compare_five(product, numerator) > 0) {
            if (quotient == 0) {
                throw JpakeError(ErrorCode::InternalError, "modular reduction quotient correction failed");
            }
            --quotient;
            product = multiply_small(modulus, quotient);
        }
        while (quotient < std::numeric_limits<std::uint64_t>::max()) {
            auto next_product = multiply_small(modulus, quotient + 1);
            if (compare_five(next_product, numerator) > 0) {
                break;
            }
            ++quotient;
            product = std::move(next_product);
        }

        std::uint64_t borrow = 0;
        for (int i = 0; i < 5; ++i) {
            unsigned __int128 difference =
                static_cast<unsigned __int128>(numerator[static_cast<std::size_t>(i)]) -
                product[static_cast<std::size_t>(i)] - borrow;
            numerator[static_cast<std::size_t>(i)] = static_cast<std::uint64_t>(difference);
            borrow = static_cast<std::uint64_t>(difference >> 127);
        }
        if (borrow != 0) {
            throw JpakeError(ErrorCode::InternalError, "modular reduction subtraction underflow");
        }

        remainder.limbs[0] = numerator[0];
        remainder.limbs[1] = numerator[1];
        remainder.limbs[2] = numerator[2];
        remainder.limbs[3] = numerator[3];
    }
    return remainder;
}

U256 field_add(const U256& left, const U256& right) {
    return add_mod(left, right, p256_p());
}

U256 field_subtract(const U256& left, const U256& right) {
    return sub_mod(left, right, p256_p());
}

U256 field_multiply(const U256& left, const U256& right) {
    return mul_mod(left, right, p256_p());
}

bool scalar_bit(const U256& scalar, int bit) {
    return ((scalar.limbs[static_cast<std::size_t>(bit / 64)] >> (bit % 64)) & 1ULL) != 0;
}

JacobianPoint jacobian_double(const JacobianPoint& point) {
    if (point.infinity || point.y.is_zero()) {
        return JacobianPoint{};
    }

    const U256 three = U256::from_u64(3);
    const U256 four = U256::from_u64(4);
    const U256 eight = U256::from_u64(8);

    const U256 x_squared = field_multiply(point.x, point.x);
    const U256 y_squared = field_multiply(point.y, point.y);
    const U256 y_fourth = field_multiply(y_squared, y_squared);
    const U256 z_squared = field_multiply(point.z, point.z);
    const U256 z_fourth = field_multiply(z_squared, z_squared);

    const U256 slope_numerator =
        field_subtract(field_multiply(three, x_squared), field_multiply(three, z_fourth));
    const U256 tangent_value = field_multiply(four, field_multiply(point.x, y_squared));
    const U256 x_result =
        field_subtract(field_multiply(slope_numerator, slope_numerator),
                       field_add(tangent_value, tangent_value));
    const U256 tangent_difference = field_subtract(tangent_value, x_result);
    const U256 y_result = field_subtract(
        field_multiply(slope_numerator, tangent_difference),
        field_multiply(eight, y_fourth));
    const U256 z_result = field_multiply(field_add(point.y, point.y), point.z);

    return JacobianPoint{x_result, y_result, z_result, false};
}

JacobianPoint jacobian_add(const JacobianPoint& left, const JacobianPoint& right) {
    if (left.infinity) return right;
    if (right.infinity) return left;

    const U256 z1_squared = field_multiply(left.z, left.z);
    const U256 z2_squared = field_multiply(right.z, right.z);
    const U256 u1 = field_multiply(left.x, z2_squared);
    const U256 u2 = field_multiply(right.x, z1_squared);
    const U256 s1 = field_multiply(field_multiply(left.y, right.z), z2_squared);
    const U256 s2 = field_multiply(field_multiply(right.y, left.z), z1_squared);

    if (compare_u256(u1, u2) == 0) {
        if (compare_u256(s1, s2) == 0) {
            return jacobian_double(left);
        }
        return JacobianPoint{};
    }

    const U256 h = field_subtract(u2, u1);
    const U256 r = field_subtract(s2, s1);
    const U256 h_squared = field_multiply(h, h);
    const U256 h_cubed = field_multiply(h_squared, h);
    const U256 u1_h_squared = field_multiply(u1, h_squared);

    const U256 x_result = field_subtract(
        field_subtract(field_multiply(r, r), h_cubed),
        field_add(u1_h_squared, u1_h_squared));
    const U256 y_result = field_subtract(
        field_multiply(r, field_subtract(u1_h_squared, x_result)),
        field_multiply(s1, h_cubed));
    const U256 z_result = field_multiply(field_multiply(left.z, right.z), h);

    return JacobianPoint{x_result, y_result, z_result, false};
}

JacobianPoint to_jacobian(const Point& point) {
    JacobianPoint result;
    result.x = point.x;
    result.y = point.y;
    result.z = U256::one();
    result.infinity = point.infinity;
    return result;
}

Point from_jacobian(const JacobianPoint& point) {
    if (point.infinity || point.z.is_zero()) {
        return Point{};
    }
    const U256 z_inverse = inverse_mod_prime(point.z, p256_p());
    const U256 z_inverse_squared = field_multiply(z_inverse, z_inverse);
    const U256 z_inverse_cubed = field_multiply(z_inverse_squared, z_inverse);
    Point result;
    result.x = field_multiply(point.x, z_inverse_squared);
    result.y = field_multiply(point.y, z_inverse_cubed);
    result.infinity = false;
    return result;
}

}  // namespace

U256 U256::zero() { return U256{}; }

U256 U256::one() {
    U256 value;
    value.limbs[0] = 1;
    return value;
}

U256 U256::from_u64(std::uint64_t value) {
    U256 result;
    result.limbs[0] = value;
    return result;
}

U256 U256::from_bytes_be(const std::uint8_t* bytes) {
    if (bytes == nullptr) {
        throw JpakeError(ErrorCode::InvalidArgument, "null big-endian scalar");
    }
    U256 result;
    for (int i = 0; i < 4; ++i) {
        std::uint64_t limb = 0;
        for (int j = 0; j < 8; ++j) {
            limb = (limb << 8) | bytes[static_cast<std::size_t>(i * 8 + j)];
        }
        result.limbs[static_cast<std::size_t>(3 - i)] = limb;
    }
    return result;
}

U256 U256::from_bytes_be(const FixedBytes<32>& bytes) {
    return from_bytes_be(bytes.data());
}

U256 U256::from_hex(std::string_view hex) {
    if (hex.size() == 66 && hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X')) {
        hex.remove_prefix(2);
    }
    if (hex.size() != 64) {
        throw JpakeError(ErrorCode::InvalidArgument, "P-256 scalar must be 32 bytes hexadecimal");
    }
    U256 result;
    for (int i = 0; i < 32; ++i) {
        const int high = hex_nibble(hex[static_cast<std::size_t>(2 * i)]);
        const int low = hex_nibble(hex[static_cast<std::size_t>(2 * i + 1)]);
        const auto byte = static_cast<std::uint8_t>((high << 4) | low);
        result.limbs[static_cast<std::size_t>(3 - i / 8)] |=
            static_cast<std::uint64_t>(byte) << static_cast<unsigned>(8 * (7 - i % 8));
    }
    return result;
}

FixedBytes<32> U256::to_bytes_be() const {
    FixedBytes<32> bytes{};
    for (int i = 0; i < 4; ++i) {
        const std::uint64_t limb = limbs[static_cast<std::size_t>(3 - i)];
        for (int j = 0; j < 8; ++j) {
            bytes[static_cast<std::size_t>(i * 8 + j)] =
                static_cast<std::uint8_t>((limb >> static_cast<unsigned>(56 - 8 * j)) & 0xffULL);
        }
    }
    return bytes;
}

std::string U256::to_hex() const {
    static constexpr char kDigits[] = "0123456789abcdef";
    const FixedBytes<32> bytes = to_bytes_be();
    std::string result;
    result.resize(64);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        result[2 * i] = kDigits[bytes[i] >> 4];
        result[2 * i + 1] = kDigits[bytes[i] & 0x0fU];
    }
    return result;
}

void U256::clear() { limbs.fill(0); }

bool U256::is_zero() const {
    return limbs[0] == 0 && limbs[1] == 0 && limbs[2] == 0 && limbs[3] == 0;
}

int compare_u256(const U256& left, const U256& right) {
    for (int i = 3; i >= 0; --i) {
        if (left.limbs[static_cast<std::size_t>(i)] != right.limbs[static_cast<std::size_t>(i)]) {
            return left.limbs[static_cast<std::size_t>(i)] <
                           right.limbs[static_cast<std::size_t>(i)]
                       ? -1
                       : 1;
        }
    }
    return 0;
}

bool operator==(const U256& left, const U256& right) {
    return compare_u256(left, right) == 0;
}

bool operator!=(const U256& left, const U256& right) {
    return compare_u256(left, right) != 0;
}

U256 add_mod(const U256& left, const U256& right, const U256& modulus) {
    U256 result;
    std::uint64_t carry = 0;
    for (int i = 0; i < 4; ++i) {
        unsigned __int128 sum =
            static_cast<unsigned __int128>(left.limbs[static_cast<std::size_t>(i)]) +
            right.limbs[static_cast<std::size_t>(i)] + carry;
        result.limbs[static_cast<std::size_t>(i)] = static_cast<std::uint64_t>(sum);
        carry = static_cast<std::uint64_t>(sum >> 64);
    }
    if (carry != 0 || compare_u256(result, modulus) >= 0) {
        std::uint64_t borrow = 0;
        for (int i = 0; i < 4; ++i) {
            unsigned __int128 difference =
                static_cast<unsigned __int128>(result.limbs[static_cast<std::size_t>(i)]) -
                modulus.limbs[static_cast<std::size_t>(i)] - borrow;
            result.limbs[static_cast<std::size_t>(i)] = static_cast<std::uint64_t>(difference);
            borrow = static_cast<std::uint64_t>(difference >> 127);
        }
    }
    return result;
}

U256 sub_mod(const U256& left, const U256& right, const U256& modulus) {
    U256 result = left;
    std::uint64_t borrow = 0;
    for (int i = 0; i < 4; ++i) {
        unsigned __int128 difference =
            static_cast<unsigned __int128>(result.limbs[static_cast<std::size_t>(i)]) -
            right.limbs[static_cast<std::size_t>(i)] - borrow;
        result.limbs[static_cast<std::size_t>(i)] = static_cast<std::uint64_t>(difference);
        borrow = static_cast<std::uint64_t>(difference >> 127);
    }
    if (borrow != 0) {
        std::uint64_t carry = 0;
        for (int i = 0; i < 4; ++i) {
            unsigned __int128 sum =
                static_cast<unsigned __int128>(result.limbs[static_cast<std::size_t>(i)]) +
                modulus.limbs[static_cast<std::size_t>(i)] + carry;
            result.limbs[static_cast<std::size_t>(i)] = static_cast<std::uint64_t>(sum);
            carry = static_cast<std::uint64_t>(sum >> 64);
        }
    }
    return result;
}

U256 mul_mod(const U256& left, const U256& right, const U256& modulus) {
    if (modulus.is_zero()) {
        throw JpakeError(ErrorCode::InvalidArgument, "modulus must be nonzero");
    }
    return reduce_512(multiply_full(left, right), modulus);
}

U256 pow_mod(const U256& base, const U256& exponent, const U256& modulus) {
    U256 result = U256::one();
    U256 current = mul_mod(base, U256::one(), modulus);
    for (int bit = 255; bit >= 0; --bit) {
        result = mul_mod(result, result, modulus);
        if (scalar_bit(exponent, bit)) {
            result = mul_mod(result, current, modulus);
        }
    }
    return result;
}

U256 inverse_mod_prime(const U256& value, const U256& modulus) {
    if (value.is_zero()) {
        throw JpakeError(ErrorCode::InvalidArgument, "cannot invert zero");
    }
    static const U256 exponent = U256::from_hex(
        "ffffffff00000001000000000000000000000000fffffffffffffffffffffffd");
    return pow_mod(value, exponent, modulus);
}

U256 reduce_mod_n(const U256& value) {
    U512 wide;
    for (int i = 0; i < 4; ++i) {
        wide.limbs[static_cast<std::size_t>(i)] = value.limbs[static_cast<std::size_t>(i)];
    }
    return reduce_512(wide, p256_n());
}

const U256& p256_p() {
    static const U256 value = U256::from_hex(
        "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff");
    return value;
}

const U256& p256_n() {
    static const U256 value = U256::from_hex(
        "ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551");
    return value;
}

const U256& p256_b() {
    static const U256 value = U256::from_hex(
        "5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b");
    return value;
}

const Point& p256_generator() {
    static const Point generator{
        U256::from_hex("6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296"),
        U256::from_hex("4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5"),
        false};
    return generator;
}

bool same_point(const Point& left, const Point& right) {
    if (left.infinity || right.infinity) {
        return left.infinity && right.infinity;
    }
    return left.x == right.x && left.y == right.y;
}

bool is_valid_curve_point(const Point& point) {
    if (point.infinity) {
        return false;
    }
    if (compare_u256(point.x, p256_p()) >= 0 || compare_u256(point.y, p256_p()) >= 0) {
        return false;
    }

    const U256 y_squared = mul_mod(point.y, point.y, p256_p());
    const U256 x_squared = mul_mod(point.x, point.x, p256_p());
    const U256 x_cubed = mul_mod(x_squared, point.x, p256_p());
    const U256 three_x = add_mod(add_mod(point.x, point.x, p256_p()), point.x, p256_p());
    const U256 right_hand_side =
        sub_mod(add_mod(x_cubed, p256_b(), p256_p()), three_x, p256_p());
    return y_squared == right_hand_side;
}

Point decode_uncompressed_point(const Bytes& wire) {
    if (wire.size() != 65U) {
        throw JpakeError(ErrorCode::InvalidEncoding, "P-256 point must be exactly 65 bytes");
    }
    if (wire[0] != 0x04U) {
        throw JpakeError(ErrorCode::InvalidPointFormat, "only uncompressed 0x04 P-256 points are accepted");
    }
    Point point;
    point.infinity = false;
    point.x = U256::from_bytes_be(wire.data() + 1);
    point.y = U256::from_bytes_be(wire.data() + 33);
    if (!is_valid_curve_point(point)) {
        throw JpakeError(ErrorCode::InvalidCurvePoint, "P-256 point failed range or curve equation check");
    }
    return point;
}

Bytes encode_uncompressed_point(const Point& point) {
    if (point.infinity) {
        throw JpakeError(ErrorCode::InfinityPoint, "cannot encode infinity as an uncompressed point");
    }
    if (!is_valid_curve_point(point)) {
        throw JpakeError(ErrorCode::InvalidCurvePoint, "refusing to encode an invalid P-256 point");
    }
    Bytes encoded;
    encoded.reserve(65U);
    encoded.push_back(0x04U);
    const FixedBytes<32> x = point.x.to_bytes_be();
    const FixedBytes<32> y = point.y.to_bytes_be();
    encoded.insert(encoded.end(), x.begin(), x.end());
    encoded.insert(encoded.end(), y.begin(), y.end());
    return encoded;
}

Point point_add(const Point& left, const Point& right) {
    if (left.infinity) return right;
    if (right.infinity) return left;
    return from_jacobian(jacobian_add(to_jacobian(left), to_jacobian(right)));
}

Point point_subtract(const Point& left, const Point& right) {
    Point negated = right;
    negated.infinity = false;
    if (!right.y.is_zero()) {
        negated.y = sub_mod(p256_p(), right.y, p256_p());
    }
    return point_add(left, negated);
}

Point scalar_multiply(const Point& base, const U256& scalar) {
    if (base.infinity || scalar.is_zero()) {
        return Point{};
    }
    JacobianPoint accumulator;
    const JacobianPoint base_jacobian = to_jacobian(base);
    for (int bit = 255; bit >= 0; --bit) {
        accumulator = jacobian_double(accumulator);
        if (scalar_bit(scalar, bit)) {
            accumulator = jacobian_add(accumulator, base_jacobian);
        }
    }
    return from_jacobian(accumulator);
}

U256 random_scalar_below(const U256& upper, const RandomBytes& random_source) {
    if (upper.is_zero()) {
        throw JpakeError(ErrorCode::InvalidArgument, "scalar upper bound must be nonzero");
    }
    const RandomBytes& source = random_source ? random_source
                                              : RandomBytes(default_random_bytes);
    U256 candidate{};
    do {
        FixedBytes<32> bytes{};
        source(bytes.data(), bytes.size());
        candidate = U256::from_bytes_be(bytes);
    } while (candidate.is_zero() || compare_u256(candidate, upper) >= 0);
    return candidate;
}

U256 random_nonce_scalar(const RandomBytes& random_source) {
    return random_scalar_below(p256_n(), random_source);
}

}  // namespace jpake
