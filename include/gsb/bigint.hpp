#pragma once

#include <cstdint>
#include <iosfwd>
#include <string>
#include <string_view>
#include <vector>

namespace gsb {

// Signed arbitrary-precision integer with a little-endian base-2^64 magnitude.
// The implementation is intentionally self-contained: the library has no
// dependency beyond the C++20 standard library.
class BigInt {
public:
    using limb_type = std::uint64_t;
    using limbs_type = std::vector<limb_type>;

    BigInt() = default;
    BigInt(int value);
    BigInt(unsigned int value);
    BigInt(std::int64_t value);
    BigInt(std::uint64_t value);
    explicit BigInt(std::string_view decimal);

    BigInt(const BigInt&) = default;
    BigInt(BigInt&&) noexcept = default;
    BigInt& operator=(const BigInt&) = default;
    BigInt& operator=(BigInt&&) noexcept = default;
    ~BigInt() = default;

    static BigInt parseDecimal(std::string_view text);
    std::string toString() const;

    bool isZero() const noexcept { return magnitude_.empty(); }
    bool isNegative() const noexcept { return negative_; }
    int sign() const noexcept { return isZero() ? 0 : (negative_ ? -1 : 1); }
    BigInt abs() const;
    BigInt& negate();

    bool fitsUint64() const noexcept;
    std::uint64_t toUint64() const;
    bool divides(const BigInt& other) const;

    friend int compareMagnitude(const BigInt& left, const BigInt& right);
    friend int compare(const BigInt& left, const BigInt& right);

    BigInt& operator+=(const BigInt& other);
    BigInt& operator-=(const BigInt& other);
    BigInt& operator*=(const BigInt& other);
    BigInt& operator/=(const BigInt& other);
    BigInt& operator%=(const BigInt& other);

    BigInt& operator*=(std::uint64_t small);

    friend BigInt operator+(BigInt left, const BigInt& right) { return left += right; }
    friend BigInt operator-(BigInt left, const BigInt& right) { return left -= right; }
    friend BigInt operator*(BigInt left, const BigInt& right) { return left *= right; }
    friend BigInt operator/(BigInt left, const BigInt& right) { return left /= right; }
    friend BigInt operator%(BigInt left, const BigInt& right) { return left %= right; }
    friend BigInt operator*(BigInt left, std::uint64_t right) { return left *= right; }
    friend BigInt operator*(std::uint64_t left, BigInt right) { return right *= left; }
    BigInt operator-() const { BigInt result = *this; return result.negate(); }

    friend bool operator==(const BigInt& left, const BigInt& right) { return compare(left, right) == 0; }
    friend bool operator!=(const BigInt& left, const BigInt& right) { return compare(left, right) != 0; }
    friend bool operator<(const BigInt& left, const BigInt& right) { return compare(left, right) < 0; }
    friend bool operator>(const BigInt& left, const BigInt& right) { return compare(left, right) > 0; }
    friend bool operator<=(const BigInt& left, const BigInt& right) { return compare(left, right) <= 0; }
    friend bool operator>=(const BigInt& left, const BigInt& right) { return compare(left, right) >= 0; }

    friend std::ostream& operator<<(std::ostream& stream, const BigInt& value);

    const limbs_type& limbs() const noexcept { return magnitude_; }
    bool negativeFlag() const noexcept { return negative_; }

    // Internal constructors used by the arithmetic implementation.
    static BigInt fromMagnitude(limbs_type magnitude, bool negative = false);
    static void trim(limbs_type& magnitude);

private:
    bool negative_ = false;
    limbs_type magnitude_;
};

struct DivisionResult {
    BigInt quotient;
    BigInt remainder;
};

// Truncated division: q = trunc(a / b), r = a - q*b.  The remainder has the
// sign of the dividend and |r| < |b|.
DivisionResult divideTruncated(const BigInt& dividend, const BigInt& divisor);

BigInt gcdAbs(BigInt left, BigInt right);
BigInt lcmAbs(const BigInt& left, const BigInt& right);

} // namespace gsb
