#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace gsb {

// Minimal signed arbitrary-precision integer used by the exact polynomial core.
// Magnitude is stored in little-endian 64-bit limbs; an empty limb vector is zero.
class BigInt {
public:
    using limb = std::uint64_t;
    using u128 = unsigned __int128;

    std::vector<limb> limbs;
    bool negative = false;

    BigInt() = default;

    BigInt(int value) : BigInt(static_cast<long long>(value)) {}

    BigInt(long long value) {
        if (value == 0) return;
        negative = value < 0;
        limbs.clear();
        const u128 abs_value = value < 0
            ? static_cast<u128>(-(value + 1)) + 1
            : static_cast<u128>(value);
        append_u128(abs_value);
    }

    BigInt(std::uint64_t value) {
        if (value != 0) limbs.push_back(value);
    }

    explicit BigInt(std::string_view text) {
        parse(text);
    }

    static BigInt from_u64(std::uint64_t value, bool is_negative = false) {
        BigInt result;
        if (value == 0) return result;
        result.negative = is_negative;
        result.limbs.push_back(value);
        return result;
    }

    static BigInt power_of_two(std::size_t exponent) {
        BigInt result;
        const std::size_t limb_index = exponent / 64;
        const unsigned bit = static_cast<unsigned>(exponent % 64);
        result.limbs.assign(limb_index + 1, 0);
        result.limbs[limb_index] = std::uint64_t{1} << bit;
        return result;
    }

    bool is_zero() const { return limbs.empty(); }
    int sign() const { return is_zero() ? 0 : (negative ? -1 : 1); }
    std::size_t limb_count() const { return limbs.size(); }

    std::size_t bit_length() const {
        if (limbs.empty()) return 0;
        const limb top = limbs.back();
        return (limbs.size() - 1) * 64 + (64 - static_cast<std::size_t>(__builtin_clzll(top)));
    }

    bool is_power_of_two() const {
        if (is_zero()) return false;
        bool found_nonzero_limb = false;
        for (limb value : limbs) {
            if (value == 0) continue;
            if (found_nonzero_limb || (value & (value - 1)) != 0) return false;
            found_nonzero_limb = true;
        }
        return found_nonzero_limb;
    }

    BigInt abs() const {
        BigInt result = *this;
        result.negative = false;
        return result;
    }

    void negate() {
        if (!is_zero()) negative = !negative;
    }

    BigInt operator-() const {
        BigInt result = *this;
        result.negate();
        return result;
    }

    void normalize() {
        while (!limbs.empty() && limbs.back() == 0) limbs.pop_back();
        if (limbs.empty()) negative = false;
    }

    std::string to_string() const {
        if (is_zero()) return "0";
        std::string digits;
        BigInt magnitude = abs();
        while (!magnitude.is_zero()) {
            const std::uint64_t remainder = magnitude.divmod_small(10);
            digits.push_back(static_cast<char>('0' + remainder));
        }
        if (negative) digits.push_back('-');
        std::reverse(digits.begin(), digits.end());
        return digits;
    }

    static int compare_magnitude(const BigInt& left, const BigInt& right) {
        if (left.limbs.size() != right.limbs.size())
            return left.limbs.size() < right.limbs.size() ? -1 : 1;
        for (std::size_t i = left.limbs.size(); i-- > 0;) {
            if (left.limbs[i] != right.limbs[i])
                return left.limbs[i] < right.limbs[i] ? -1 : 1;
        }
        return 0;
    }

    friend int compare(const BigInt& left, const BigInt& right) {
        if (left.sign() != right.sign()) return left.sign() < right.sign() ? -1 : 1;
        const int magnitude_order = compare_magnitude(left, right);
        return left.negative ? -magnitude_order : magnitude_order;
    }

    friend bool operator==(const BigInt& left, const BigInt& right) {
        return compare(left, right) == 0;
    }
    friend bool operator!=(const BigInt& left, const BigInt& right) {
        return compare(left, right) != 0;
    }
    friend bool operator<(const BigInt& left, const BigInt& right) {
        return compare(left, right) < 0;
    }
    friend bool operator>(const BigInt& left, const BigInt& right) {
        return compare(left, right) > 0;
    }
    friend bool operator<=(const BigInt& left, const BigInt& right) {
        return compare(left, right) <= 0;
    }
    friend bool operator>=(const BigInt& left, const BigInt& right) {
        return compare(left, right) >= 0;
    }

    BigInt& operator+=(const BigInt& other) {
        if (is_zero()) { *this = other; return *this; }
        if (other.is_zero()) return *this;
        if (negative == other.negative) {
            limbs = add_magnitudes(limbs, other.limbs);
            return *this;
        }
        const int order = compare_magnitude(*this, other);
        if (order == 0) { limbs.clear(); negative = false; return *this; }
        if (order > 0) {
            limbs = subtract_magnitudes(limbs, other.limbs);
        } else {
            limbs = subtract_magnitudes(other.limbs, limbs);
            negative = other.negative;
        }
        normalize();
        return *this;
    }

    BigInt& operator-=(const BigInt& other) {
        BigInt flipped = other;
        flipped.negate();
        return *this += flipped;
    }

    friend BigInt operator+(BigInt left, const BigInt& right) { return left += right; }
    friend BigInt operator-(BigInt left, const BigInt& right) { return left -= right; }

    BigInt& operator*=(const BigInt& other) {
        BigInt product = *this * other;
        *this = std::move(product);
        return *this;
    }

    friend BigInt operator*(const BigInt& left, const BigInt& right) {
        if (left.is_zero() || right.is_zero()) return {};
        BigInt result;
        result.negative = left.negative ^ right.negative;
        result.limbs.assign(left.limbs.size() + right.limbs.size(), 0);
        for (std::size_t i = 0; i < left.limbs.size(); ++i) {
            u128 carry = 0;
            for (std::size_t j = 0; j < right.limbs.size(); ++j) {
                const u128 current = static_cast<u128>(result.limbs[i + j])
                    + static_cast<u128>(left.limbs[i]) * right.limbs[j] + carry;
                result.limbs[i + j] = static_cast<limb>(current);
                carry = current >> 64;
            }
            result.limbs[i + right.limbs.size()] = static_cast<limb>(carry);
        }
        result.normalize();
        return result;
    }

    BigInt& operator/=(const BigInt& divisor) {
        *this = divide(*this, divisor);
        return *this;
    }
    BigInt& operator%=(const BigInt& divisor) {
        *this = remainder(*this, divisor);
        return *this;
    }
    friend BigInt operator/(const BigInt& numerator, const BigInt& divisor) {
        return divide(numerator, divisor);
    }
    friend BigInt operator%(const BigInt& numerator, const BigInt& divisor) {
        return remainder(numerator, divisor);
    }

    BigInt& operator<<=(std::size_t bits) {
        if (is_zero() || bits == 0) return *this;
        const std::size_t limb_shift = bits / 64;
        const unsigned bit_shift = static_cast<unsigned>(bits % 64);
        std::vector<limb> result(limbs.size() + limb_shift + (bit_shift ? 1 : 0), 0);
        for (std::size_t i = 0; i < limbs.size(); ++i) {
            if (bit_shift == 0) {
                result[i + limb_shift] = limbs[i];
            } else {
                result[i + limb_shift] |= limbs[i] << bit_shift;
                result[i + limb_shift + 1] |= limbs[i] >> (64 - bit_shift);
            }
        }
        limbs.swap(result);
        normalize();
        return *this;
    }

    friend BigInt operator<<(BigInt value, std::size_t bits) { return value <<= bits; }

    BigInt& operator>>=(std::size_t bits) {
        if (is_zero() || bits == 0) return *this;
        const std::size_t limb_shift = bits / 64;
        const unsigned bit_shift = static_cast<unsigned>(bits % 64);
        if (limb_shift >= limbs.size()) { limbs.clear(); negative = false; return *this; }
        std::vector<limb> result(limbs.size() - limb_shift);
        for (std::size_t i = 0; i < result.size(); ++i) {
            limb shifted = limbs[i + limb_shift] >> bit_shift;
            if (bit_shift != 0 && i + limb_shift + 1 < limbs.size())
                shifted |= limbs[i + limb_shift + 1] << (64 - bit_shift);
            result[i] = shifted;
        }
        limbs.swap(result);
        normalize();
        return *this;
    }

    friend BigInt operator>>(BigInt value, std::size_t bits) { return value >>= bits; }

    BigInt& mul_small(std::uint64_t factor) {
        if (is_zero() || factor == 0) { limbs.clear(); negative = false; return *this; }
        if (factor == 1) return *this;
        u128 carry = 0;
        for (limb& value : limbs) {
            const u128 current = static_cast<u128>(value) * factor + carry;
            value = static_cast<limb>(current);
            carry = current >> 64;
        }
        if (carry != 0) limbs.push_back(static_cast<limb>(carry));
        return *this;
    }

    std::uint64_t divmod_small(std::uint64_t divisor) {
        std::uint64_t remainder = 0;
        for (std::size_t i = limbs.size(); i-- > 0;) {
            const u128 current = (static_cast<u128>(remainder) << 64) | limbs[i];
            limbs[i] = static_cast<limb>(current / divisor);
            remainder = static_cast<std::uint64_t>(current % divisor);
        }
        normalize();
        return remainder;
    }

    static BigInt gcd(BigInt left, BigInt right) {
        left.negative = false;
        right.negative = false;
        while (!right.is_zero()) {
            BigInt remainder = left % right;
            left = std::move(right);
            right = std::move(remainder);
        }
        return left;
    }

    static BigInt pow_mod(BigInt base, const BigInt& exponent, const BigInt& modulus) {
        BigInt result = BigInt::from_u64(1);
        base %= modulus;
        BigInt power = base;
        for (std::size_t bit = 0; bit < exponent.bit_length(); ++bit) {
            if ((exponent.limbs[bit / 64] >> (bit % 64)) & 1U)
                result = (result * power) % modulus;
            power = (power * power) % modulus;
        }
        return result;
    }

    friend std::ostream& operator<<(std::ostream& stream, const BigInt& value) {
        return stream << value.to_string();
    }

private:
    void append_u128(u128 value) {
        if (value == 0) return;
        limbs.push_back(static_cast<limb>(value));
        value >>= 64;
        if (value != 0) limbs.push_back(static_cast<limb>(value));
    }

    void parse(std::string_view text) {
        std::size_t position = 0;
        bool sign = false;
        if (position < text.size() && (text[position] == '-' || text[position] == '+')) {
            sign = text[position] == '-';
            ++position;
        }
        if (position >= text.size()) return;
        BigInt magnitude;
        for (; position < text.size(); ++position) {
            const char digit = text[position];
            if (digit < '0' || digit > '9') {
                limbs.clear();
                negative = false;
                return;
            }
            magnitude.mul_small(10);
            magnitude.limbs.empty() ? magnitude.limbs.push_back(digit - '0')
                                    : add_small_limb(magnitude, static_cast<limb>(digit - '0'));
        }
        limbs = std::move(magnitude.limbs);
        negative = sign && !is_zero();
        normalize();
    }

    static void add_small_limb(BigInt& value, limb addend) {
        u128 carry = addend;
        for (limb& digit : value.limbs) {
            const u128 current = static_cast<u128>(digit) + carry;
            digit = static_cast<limb>(current);
            carry = current >> 64;
            if (carry == 0) break;
        }
        if (carry != 0) value.limbs.push_back(static_cast<limb>(carry));
    }

    static std::vector<limb> add_magnitudes(const std::vector<limb>& left,
                                           const std::vector<limb>& right) {
        std::vector<limb> result(std::max(left.size(), right.size()), 0);
        u128 carry = 0;
        for (std::size_t i = 0; i < result.size(); ++i) {
            const limb lv = i < left.size() ? left[i] : 0;
            const limb rv = i < right.size() ? right[i] : 0;
            const u128 current = static_cast<u128>(lv) + rv + carry;
            result[i] = static_cast<limb>(current);
            carry = current >> 64;
        }
        if (carry != 0) result.push_back(static_cast<limb>(carry));
        return result;
    }

    static std::vector<limb> subtract_magnitudes(const std::vector<limb>& larger,
                                                 const std::vector<limb>& smaller) {
        std::vector<limb> result(larger.size(), 0);
        std::uint64_t borrow = 0;
        for (std::size_t i = 0; i < larger.size(); ++i) {
            const limb sv = i < smaller.size() ? smaller[i] : 0;
            const limb first = larger[i] - sv;
            const std::uint64_t borrow1 = larger[i] < sv;
            const limb second = first - borrow;
            const std::uint64_t borrow2 = first < borrow;
            result[i] = second;
            borrow = borrow1 | borrow2;
        }
        while (!result.empty() && result.back() == 0) result.pop_back();
        return result;
    }

    static BigInt divide(const BigInt& numerator, const BigInt& divisor) {
        BigInt quotient, remainder;
        divmod_signed(numerator, divisor, quotient, remainder);
        return quotient;
    }

    static BigInt remainder(const BigInt& numerator, const BigInt& divisor) {
        BigInt quotient, remainder;
        divmod_signed(numerator, divisor, quotient, remainder);
        return remainder;
    }

    static void divmod_signed(const BigInt& numerator, const BigInt& divisor,
                              BigInt& quotient, BigInt& remainder) {
        if (divisor.is_zero()) {
            // The component validates inputs and never divides by zero. Keep UB-free
            // behavior for direct library use by returning zeroed results.
            quotient = {};
            remainder = {};
            return;
        }
        BigInt abs_n = numerator.abs();
        BigInt abs_d = divisor.abs();
        std::vector<limb> q_limbs, r_limbs;
        divmod_magnitudes(abs_n.limbs, abs_d.limbs, q_limbs, r_limbs);
        quotient.limbs = std::move(q_limbs);
        remainder.limbs = std::move(r_limbs);
        quotient.normalize();
        remainder.normalize();
        quotient.negative = !quotient.is_zero() && (numerator.negative ^ divisor.negative);
        remainder.negative = !remainder.is_zero() && numerator.negative;
    }

    static bool subtract_at(std::vector<limb>& value, const std::vector<limb>& subtrahend,
                            std::size_t offset) {
        std::uint64_t borrow = 0;
        for (std::size_t k = 0; k < value.size() - offset; ++k) {
            const limb sv = k < subtrahend.size() ? subtrahend[k] : 0;
            const limb old = value[offset + k];
            const limb first = old - sv;
            const std::uint64_t borrow1 = old < sv;
            const limb result = first - borrow;
            const std::uint64_t borrow2 = first < borrow;
            value[offset + k] = result;
            borrow = borrow1 | borrow2;
        }
        return borrow != 0;
    }

    static int compare_at_offset(const std::vector<limb>& value,
                                  std::size_t offset,
                                  const std::vector<limb>& other) {
        if (offset + other.size() > value.size()) return 1;
        for (std::size_t k = other.size(); k-- > 0;) {
            const limb window = value[offset + k];
            if (window != other[k]) return window < other[k] ? -1 : 1;
        }
        return 0;
    }

    static std::vector<limb> multiply_small_vector(const std::vector<limb>& value,
                                                   limb factor) {
        std::vector<limb> result;
        result.reserve(value.size() + 1);
        u128 carry = 0;
        for (limb digit : value) {
            const u128 current = static_cast<u128>(digit) * factor + carry;
            result.push_back(static_cast<limb>(current));
            carry = current >> 64;
        }
        if (carry != 0) result.push_back(static_cast<limb>(carry));
        while (!result.empty() && result.back() == 0) result.pop_back();
        return result;
    }

    static std::vector<limb> shift_left_vector(const std::vector<limb>& value, unsigned bits) {
        if (bits == 0) return value;
        const unsigned bit_shift = bits % 64;
        std::vector<limb> result(value.size() + (bit_shift ? 1 : 0), 0);
        for (std::size_t i = 0; i < value.size(); ++i) {
            result[i] |= value[i] << bit_shift;
            result[i + 1] |= value[i] >> (64 - bit_shift);
        }
        while (!result.empty() && result.back() == 0) result.pop_back();
        return result;
    }

    static std::vector<limb> shift_right_vector(const std::vector<limb>& value, unsigned bits) {
        if (bits == 0) return value;
        const std::size_t limb_shift = bits / 64;
        const unsigned bit_shift = bits % 64;
        if (limb_shift >= value.size()) return {};
        std::vector<limb> result(value.size() - limb_shift);
        for (std::size_t i = 0; i < result.size(); ++i) {
            limb shifted = value[i + limb_shift] >> bit_shift;
            if (bit_shift != 0 && i + limb_shift + 1 < value.size())
                shifted |= value[i + limb_shift + 1] << (64 - bit_shift);
            result[i] = shifted;
        }
        while (!result.empty() && result.back() == 0) result.pop_back();
        return result;
    }

    static void divmod_magnitudes(const std::vector<limb>& dividend,
                                  const std::vector<limb>& divisor,
                                  std::vector<limb>& quotient,
                                  std::vector<limb>& remainder) {
        quotient.clear();
        remainder.clear();
        if (divisor.empty()) return;
        const int order = compare_magnitude_vectors(dividend, divisor);
        if (order < 0) {
            remainder = dividend;
            return;
        }
        if (order == 0) {
            quotient.push_back(1);
            return;
        }

        if (divisor.size() == 1) {
            const limb single_divisor = divisor[0];
            std::vector<limb> quotient_limbs(dividend.size(), 0);
            limb current_remainder = 0;
            for (std::size_t i = dividend.size(); i-- > 0;) {
                const u128 current =
                    (static_cast<u128>(current_remainder) << 64) | dividend[i];
                quotient_limbs[i] = static_cast<limb>(current / single_divisor);
                current_remainder = static_cast<limb>(current % single_divisor);
            }
            quotient = normalize_limb_vector(std::move(quotient_limbs));
            if (current_remainder != 0) remainder.push_back(current_remainder);
            return;
        }

        // Correct and deterministic multi-limb restoring division. The common
        // polynomial workload uses one-limb divisors; this path keeps arbitrary
        // 256-bit (and larger) operands exact without Knuth correction edge cases.
        const std::size_t dividend_bits =
            (dividend.size() - 1) * 64 +
            static_cast<std::size_t>(64 - __builtin_clzll(dividend.back()));
        quotient.assign((dividend_bits + 63) / 64, 0);
        std::vector<limb> remainder_limbs;

        for (std::size_t bit = dividend_bits; bit-- > 0;) {
            const std::size_t limb_index = bit / 64;
            const unsigned bit_shift = static_cast<unsigned>(bit % 64);
            const limb input_bit = (dividend[limb_index] >> bit_shift) & 1U;

            if (remainder_limbs.empty()) {
                if (input_bit != 0) remainder_limbs.push_back(1);
            } else {
                limb carry = input_bit;
                for (limb& word : remainder_limbs) {
                    const limb old_word = word;
                    word = static_cast<limb>((static_cast<u128>(old_word) << 1) | carry);
                    carry = old_word >> 63;
                }
                if (carry != 0) remainder_limbs.push_back(carry);
            }

            if (compare_magnitude_vectors(remainder_limbs, divisor) >= 0) {
                remainder_limbs = subtract_magnitudes(remainder_limbs, divisor);
                quotient[bit / 64] |= limb{1} << bit_shift;
            }
        }

        quotient = normalize_limb_vector(std::move(quotient));
        remainder = normalize_limb_vector(std::move(remainder_limbs));
    }

    static int compare_magnitude_vectors(const std::vector<limb>& left,
                                         const std::vector<limb>& right) {
        if (left.size() != right.size()) return left.size() < right.size() ? -1 : 1;
        for (std::size_t i = left.size(); i-- > 0;) {
            if (left[i] != right[i]) return left[i] < right[i] ? -1 : 1;
        }
        return 0;
    }

    static std::vector<limb> normalize_limb_vector(std::vector<limb> value) {
        while (!value.empty() && value.back() == 0) value.pop_back();
        return value;
    }
};

} // namespace gsb
