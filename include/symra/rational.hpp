#ifndef SYMRA_RATIONAL_HPP
#define SYMRA_RATIONAL_HPP

#include "symra/bigint.hpp"

#include <string>
#include <string_view>

namespace symra {

// Exact rational number in canonical form: denominator > 0 and
// gcd(numerator, denominator) == 1.  A zero rational has denominator 1.
class Rational {
public:
    Rational() = default;
    Rational(int64_t value); // NOLINT: implicit is convenient for tests/API
    Rational(const BigInt& value); // NOLINT: convenient integer construction
    Rational(BigInt numerator, BigInt denominator);

    static Rational parse(std::string_view text);

    const BigInt& numerator() const noexcept { return numerator_; }
    const BigInt& denominator() const noexcept { return denominator_; }
    bool is_zero() const noexcept { return numerator_.is_zero(); }
    bool is_integer() const noexcept {
        return denominator_ == BigInt(1);
    }
    int sign() const noexcept {
        if (numerator_.is_zero()) {
            return 0;
        }
        return numerator_.is_negative() ? -1 : 1;
    }

    std::string to_string() const;

    Rational operator-() const;
    Rational abs() const;

    Rational& operator+=(const Rational& other);
    Rational& operator-=(const Rational& other);
    Rational& operator*=(const Rational& other);
    Rational& operator/=(const Rational& other);

    friend Rational operator+(Rational lhs, const Rational& rhs) {
        lhs += rhs;
        return lhs;
    }
    friend Rational operator-(Rational lhs, const Rational& rhs) {
        lhs -= rhs;
        return lhs;
    }
    friend Rational operator*(Rational lhs, const Rational& rhs) {
        lhs *= rhs;
        return lhs;
    }
    friend Rational operator/(Rational lhs, const Rational& rhs) {
        lhs /= rhs;
        return lhs;
    }

    bool operator==(const Rational& other) const;
    bool operator!=(const Rational& other) const { return !(*this == other); }
    bool operator<(const Rational& other) const;
    bool operator<=(const Rational& other) const { return !(other < *this); }
    bool operator>(const Rational& other) const { return other < *this; }
    bool operator>=(const Rational& other) const { return !(*this < other); }

private:
    BigInt numerator_;
    BigInt denominator_ = BigInt(1);

    void normalize();
};

} // namespace symra

#endif
