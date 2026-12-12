#ifndef SYMRA_BIGINT_HPP
#define SYMRA_BIGINT_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace symra {

// Arbitrary-precision signed integer.
//
// The representation uses base 2^32 limbs stored least-significant first.
// It intentionally has no external dependencies and is optimised for the
// few-hundred-bit operands that occur in exact rational linear algebra.
class BigInt {
public:
    BigInt() = default;
    BigInt(int64_t value);
    explicit BigInt(std::string_view decimal);

    static BigInt from_int64(int64_t value);
    static BigInt from_uint64(uint64_t value);
    static BigInt parse(std::string_view decimal);

    bool is_zero() const noexcept { return limbs_.empty(); }
    bool is_negative() const noexcept { return negative_ && !limbs_.empty(); }
    bool is_positive() const noexcept { return !negative_ && !limbs_.empty(); }

    std::size_t limb_count() const noexcept { return limbs_.size(); }
    std::size_t bit_length() const noexcept;
    std::string to_string() const;

    BigInt abs() const;
    BigInt operator-() const;

    BigInt& operator+=(const BigInt& other);
    BigInt& operator-=(const BigInt& other);
    BigInt& operator*=(const BigInt& other);
    BigInt& operator/=(const BigInt& other);
    BigInt& operator%=(const BigInt& other);

    friend BigInt operator+(BigInt lhs, const BigInt& rhs) {
        lhs += rhs;
        return lhs;
    }
    friend BigInt operator-(BigInt lhs, const BigInt& rhs) {
        lhs -= rhs;
        return lhs;
    }
    friend BigInt operator*(BigInt lhs, const BigInt& rhs) {
        lhs *= rhs;
        return lhs;
    }
    friend BigInt operator/(BigInt lhs, const BigInt& rhs) {
        lhs /= rhs;
        return lhs;
    }
    friend BigInt operator%(BigInt lhs, const BigInt& rhs) {
        lhs %= rhs;
        return lhs;
    }

    BigInt& operator<<=(unsigned bits);
    BigInt& operator>>=(unsigned bits);
    friend BigInt operator<<(BigInt lhs, unsigned bits) {
        lhs <<= bits;
        return lhs;
    }
    friend BigInt operator>>(BigInt lhs, unsigned bits) {
        lhs >>= bits;
        return lhs;
    }

    BigInt& operator++();
    BigInt& operator--();

    int compare(const BigInt& other) const;
    bool operator==(const BigInt& other) const;
    bool operator!=(const BigInt& other) const { return !(*this == other); }
    bool operator<(const BigInt& other) const { return compare(other) < 0; }
    bool operator<=(const BigInt& other) const { return compare(other) <= 0; }
    bool operator>(const BigInt& other) const { return compare(other) > 0; }
    bool operator>=(const BigInt& other) const { return compare(other) >= 0; }

    // Euclidean division.  quotient and remainder are returned with the
    // remainder having the sign of the dividend (C++ truncation semantics).
    static std::pair<BigInt, BigInt> divmod(const BigInt& dividend,
                                            const BigInt& divisor);

    static BigInt gcd(BigInt a, BigInt b);

    // Returns magnitude modulo m.  m must be nonzero.
    uint64_t mod_u64(uint64_t modulus) const;

    BigInt mul_u64(uint64_t value) const;
    BigInt add_u64(uint64_t value) const;
    uint64_t divmod_u64(uint64_t divisor, uint64_t& remainder) const;

    // Number of trailing zero bits of the magnitude (zero returns 0).
    unsigned trailing_zero_bits() const;

    const std::vector<uint32_t>& limbs() const noexcept { return limbs_; }
    bool negative() const noexcept { return negative_; }

private:
    std::vector<uint32_t> limbs_;
    bool negative_ = false;

    void normalize();

    static int compare_magnitude(const std::vector<uint32_t>& a,
                                 const std::vector<uint32_t>& b);
    static std::vector<uint32_t> add_magnitude(const std::vector<uint32_t>& a,
                                               const std::vector<uint32_t>& b);
    static std::vector<uint32_t> sub_magnitude(const std::vector<uint32_t>& a,
                                               const std::vector<uint32_t>& b);
    static std::vector<uint32_t> mul_magnitude(const std::vector<uint32_t>& a,
                                               const std::vector<uint32_t>& b);
    static std::pair<std::vector<uint32_t>, std::vector<uint32_t>>
    divmod_magnitude(const std::vector<uint32_t>& dividend,
                     const std::vector<uint32_t>& divisor);
};

} // namespace symra

#endif
