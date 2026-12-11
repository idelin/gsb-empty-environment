#include "gsb/bigint.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cctype>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace gsb {

namespace {

using u128 = __uint128_t;
using limb = BigInt::limb_type;
using limbs = BigInt::limbs_type;

void trimLimbs(limbs& value) {
    while (!value.empty() && value.back() == 0) value.pop_back();
}

limbs shiftLeftBits(const limbs& value, unsigned shift) {
    if (value.empty() || shift == 0) return value;
    const unsigned whole = shift / 64;
    const unsigned bits = shift % 64;
    limbs result;
    result.reserve(value.size() + whole + (bits != 0 ? 1 : 0));
    result.insert(result.end(), whole, 0);
    if (bits == 0) {
        result.insert(result.end(), value.begin(), value.end());
        return result;
    }
    limb carry = 0;
    for (limb word : value) {
        limb shifted = (word << bits) | carry;
        carry = word >> (64 - bits);
        result.push_back(shifted);
    }
    if (carry != 0) result.push_back(carry);
    return result;
}

limbs shiftRightBits(const limbs& value, unsigned shift) {
    if (value.empty() || shift == 0) return value;
    const unsigned whole = shift / 64;
    const unsigned bits = shift % 64;
    if (whole >= value.size()) return {};
    limbs result;
    result.reserve(value.size() - whole);
    if (bits == 0) {
        result.assign(value.begin() + static_cast<std::ptrdiff_t>(whole), value.end());
        trimLimbs(result);
        return result;
    }
    limb carry = 0;
    for (std::size_t i = value.size(); i > whole; --i) {
        limb word = value[i - 1];
        limb shifted = (word >> bits) | carry;
        carry = word << (64 - bits);
        result.push_back(shifted);
    }
    std::reverse(result.begin(), result.end());
    trimLimbs(result);
    return result;
}

limbs addMagnitudes(const limbs& left, const limbs& right) {
    limbs result;
    result.reserve(std::max(left.size(), right.size()) + 1);
    u128 carry = 0;
    std::size_t count = std::max(left.size(), right.size());
    for (std::size_t i = 0; i < count; ++i) {
        u128 sum = carry;
        if (i < left.size()) sum += left[i];
        if (i < right.size()) sum += right[i];
        result.push_back(static_cast<limb>(sum));
        carry = sum >> 64;
    }
    if (carry != 0) result.push_back(static_cast<limb>(carry));
    return result;
}

// Requires left >= right in magnitude.
limbs subtractMagnitudes(const limbs& left, const limbs& right) {
    limbs result;
    result.reserve(left.size());
    u128 borrow = 0;
    for (std::size_t i = 0; i < left.size(); ++i) {
        u128 value = static_cast<u128>(left[i]) - borrow;
        if (i < right.size()) value -= right[i];
        result.push_back(static_cast<limb>(value));
        borrow = (value >> 64) & 1;
    }
    trimLimbs(result);
    return result;
}

limb subtractWithBorrow(limb minuend, limb subtrahend, limb borrowIn,
                       limb& borrowOut) {
    limb firstDifference = minuend - subtrahend;
    limb firstBorrow = minuend < subtrahend ? 1U : 0U;
    limb result = firstDifference - borrowIn;
    limb secondBorrow = firstDifference < borrowIn ? 1U : 0U;
    borrowOut = firstBorrow | secondBorrow;
    return result;
}

limbs multiplyMagnitudes(const limbs& left, const limbs& right) {
    if (left.empty() || right.empty()) return {};
    limbs result(left.size() + right.size(), 0);
    for (std::size_t i = 0; i < left.size(); ++i) {
        u128 carry = 0;
        for (std::size_t j = 0; j < right.size(); ++j) {
            u128 current = static_cast<u128>(result[i + j])
                          + static_cast<u128>(left[i]) * right[j] + carry;
            result[i + j] = static_cast<limb>(current);
            carry = current >> 64;
        }
        std::size_t at = i + right.size();
        u128 current = static_cast<u128>(result[at]) + carry;
        result[at] = static_cast<limb>(current);
        carry = current >> 64;
        while (carry != 0) {
            ++at;
            current = static_cast<u128>(result[at]) + carry;
            result[at] = static_cast<limb>(current);
            carry = current >> 64;
        }
    }
    trimLimbs(result);
    return result;
}

limbs multiplySmall(const limbs& value, limb small) {
    if (value.empty() || small == 0) return {};
    limbs result;
    result.reserve(value.size() + 1);
    u128 carry = 0;
    for (limb word : value) {
        u128 current = static_cast<u128>(word) * small + carry;
        result.push_back(static_cast<limb>(current));
        carry = current >> 64;
    }
    if (carry != 0) result.push_back(static_cast<limb>(carry));
    return result;
}

limb divideSmall(const limbs& dividend, limb divisor, limbs& quotient) {
    assert(divisor != 0);
    quotient.assign(dividend.size(), 0);
    limb remainder = 0;
    for (std::size_t i = dividend.size(); i-- > 0;) {
        u128 current = (static_cast<u128>(remainder) << 64) | dividend[i];
        quotient[i] = static_cast<limb>(current / divisor);
        remainder = static_cast<limb>(current % divisor);
    }
    trimLimbs(quotient);
    return remainder;
}

struct MagnitudeDivision {
    limbs quotient;
    limbs remainder;
};

MagnitudeDivision divideMagnitudes(const limbs& dividend, const limbs& divisor) {
    if (divisor.empty()) throw std::domain_error("BigInt division by zero");
    if (dividend.empty()) return {{}, {}};
    if (compareMagnitude(BigInt::fromMagnitude(dividend),
                         BigInt::fromMagnitude(divisor)) < 0) {
        return {{}, dividend};
    }
    if (compareMagnitude(BigInt::fromMagnitude(dividend),
                         BigInt::fromMagnitude(divisor)) == 0) {
        return {limbs{1}, {}};
    }

    if (divisor.size() == 1) {
        limbs quotient;
        limb remainder = divideSmall(dividend, divisor[0], quotient);
        return {std::move(quotient), remainder == 0 ? limbs{} : limbs{remainder}};
    }

    const unsigned normalizationShift =
        static_cast<unsigned>(__builtin_clzll(divisor.back()));
    limbs normalizedDivisor = shiftLeftBits(divisor, normalizationShift);
    limbs normalizedDividend = shiftLeftBits(dividend, normalizationShift);
    if (normalizedDividend.size() == dividend.size()) {
        normalizedDividend.push_back(0);
    }
    // shiftLeftBits can itself append a carry; ensure one extra guard limb.
    normalizedDividend.push_back(0);

    const std::size_t n = normalizedDivisor.size();
    const std::size_t aCount = dividend.size();
    const std::size_t quotientCount = aCount >= divisor.size()
        ? aCount - divisor.size() + 1
        : 1;
    limbs quotient(quotientCount, 0);

    for (std::size_t j = quotientCount; j-- > 0;) {
        const std::size_t top = j + n;
        limb qHat;
        if (normalizedDividend[top] == normalizedDivisor[n - 1]) {
            qHat = std::numeric_limits<limb>::max();
        } else {
            u128 estimate = (static_cast<u128>(normalizedDividend[top]) << 64)
                         | normalizedDividend[top - 1];
            qHat = static_cast<limb>(estimate / normalizedDivisor[n - 1]);
        }

        limbs product = multiplySmall(normalizedDivisor, qHat);
        limb borrow = 0;
        for (std::size_t k = 0; k <= n; ++k) {
            limb productLimb = k < product.size() ? product[k] : 0;
            limb nextBorrow = 0;
            normalizedDividend[j + k] = subtractWithBorrow(
                normalizedDividend[j + k], productLimb, borrow, nextBorrow);
            borrow = nextBorrow;
        }
        bool quotientTooLarge = (borrow != 0);

        while (quotientTooLarge) {
            --qHat;
            limb addCarry = 0;
            for (std::size_t k = 0; k < n; ++k) {
                u128 sum = static_cast<u128>(normalizedDividend[j + k])
                         + normalizedDivisor[k] + addCarry;
                normalizedDividend[j + k] = static_cast<limb>(sum);
                addCarry = static_cast<limb>(sum >> 64);
            }
            limb top = normalizedDividend[j + n];
            limb topSum = top + addCarry;
            limb topCarry = (topSum < top) ? 1U : 0U;
            normalizedDividend[j + n] = topSum;
            // A carry out of the n+1-limb window means the corrected quotient
            // digit leaves a nonnegative remainder.
            quotientTooLarge = (topCarry == 0);
        }
        quotient[j] = qHat;
    }

    trimLimbs(quotient);
    limbs normalizedRemainder(normalizedDividend.begin(),
                            normalizedDividend.begin() + static_cast<std::ptrdiff_t>(n));
    trimLimbs(normalizedRemainder);
    limbs remainder = shiftRightBits(normalizedRemainder, normalizationShift);
    return {std::move(quotient), std::move(remainder)};
}

std::string decimalChunk(limb value, int width) {
    std::string result = std::to_string(value);
    if (static_cast<int>(result.size()) < width) {
        result.insert(result.begin(),
                      static_cast<std::size_t>(width - static_cast<int>(result.size())),
                      '0');
    }
    return result;
}

} // namespace

BigInt::BigInt(int value) : BigInt(static_cast<std::int64_t>(value)) {}

BigInt::BigInt(unsigned int value) : BigInt(static_cast<std::uint64_t>(value)) {}

BigInt::BigInt(std::int64_t value) {
    if (value == 0) return;
    negative_ = value < 0;
    std::uint64_t magnitude;
    if (value >= 0) {
        magnitude = static_cast<std::uint64_t>(value);
    } else {
        // Avoid negating LLONG_MIN directly.
        magnitude = static_cast<std::uint64_t>(-(value + 1)) + 1ULL;
    }
    magnitude_.push_back(magnitude);
}

BigInt::BigInt(std::uint64_t value) {
    if (value != 0) magnitude_.push_back(value);
}

BigInt::BigInt(std::string_view decimal) {
    *this = parseDecimal(decimal);
}

BigInt BigInt::parseDecimal(std::string_view text) {
    std::size_t pos = 0;
    bool negative = false;
    if (pos < text.size() && (text[pos] == '-' || text[pos] == '+')) {
        negative = text[pos] == '-';
        ++pos;
    }
    while (pos < text.size() && text[pos] == '0') ++pos;
    if (pos == text.size()) return BigInt{};

    BigInt result;
    constexpr std::uint64_t kChunkBase = 1'000'000'000'000'000'000ULL;
    std::size_t end = text.size();
    std::vector<std::uint64_t> chunks;
    while (end > pos) {
        std::size_t start = end >= pos + 18 ? end - 18 : pos;
        std::uint64_t chunk = 0;
        for (std::size_t i = start; i < end; ++i) {
            if (!std::isdigit(static_cast<unsigned char>(text[i]))) {
                throw std::invalid_argument("invalid BigInt decimal literal");
            }
            chunk = chunk * 10ULL + static_cast<std::uint64_t>(text[i] - '0');
        }
        chunks.push_back(chunk);
        end = start;
    }
    result = BigInt(chunks.back());
    for (std::size_t i = chunks.size() - 1; i-- > 0;) {
        result *= kChunkBase;
        result += BigInt(chunks[i]);
    }
    result.negative_ = negative;
    return result;
}

std::string BigInt::toString() const {
    if (isZero()) return "0";
    BigInt magnitude = abs();
    constexpr limb kChunkBase = 1'000'000'000'000'000'000ULL;
    std::vector<limb> chunks;
    while (!magnitude.isZero()) {
        BigInt::limbs_type quotient;
        limb remainder = divideSmall(magnitude.magnitude_, kChunkBase, quotient);
        chunks.push_back(remainder);
        magnitude.magnitude_ = std::move(quotient);
    }
    std::string result = negative_ ? "-" : "";
    result += std::to_string(chunks.back());
    for (std::size_t i = chunks.size() - 1; i-- > 0;) {
        result += decimalChunk(chunks[i], 18);
    }
    return result;
}

BigInt BigInt::abs() const {
    BigInt result = *this;
    result.negative_ = false;
    return result;
}

BigInt& BigInt::negate() {
    if (!isZero()) negative_ = !negative_;
    return *this;
}

bool BigInt::fitsUint64() const noexcept {
    return magnitude_.size() == 1;
}

std::uint64_t BigInt::toUint64() const {
    if (!fitsUint64()) throw std::out_of_range("BigInt does not fit uint64");
    return magnitude_[0];
}

bool BigInt::divides(const BigInt& other) const {
    if (isZero()) return other.isZero();
    return (other % *this).isZero();
}

BigInt BigInt::fromMagnitude(limbs_type magnitude, bool negative) {
    trimLimbs(magnitude);
    BigInt result;
    result.magnitude_ = std::move(magnitude);
    result.negative_ = negative && !result.isZero();
    return result;
}

void BigInt::trim(limbs_type& magnitude) { trimLimbs(magnitude); }

int compareMagnitude(const BigInt& left, const BigInt& right) {
    if (left.magnitude_.size() != right.magnitude_.size()) {
        return left.magnitude_.size() < right.magnitude_.size() ? -1 : 1;
    }
    for (std::size_t i = left.magnitude_.size(); i-- > 0;) {
        if (left.magnitude_[i] != right.magnitude_[i]) {
            return left.magnitude_[i] < right.magnitude_[i] ? -1 : 1;
        }
    }
    return 0;
}

int compare(const BigInt& left, const BigInt& right) {
    if (left.isZero() || right.isZero()) {
        if (left.isZero() && right.isZero()) return 0;
        return left.isZero() ? (right.isNegative() ? 1 : -1)
                             : (left.isNegative() ? -1 : 1);
    }
    if (left.negative_ != right.negative_) return left.negative_ ? -1 : 1;
    int magnitudeComparison = compareMagnitude(left, right);
    return left.negative_ ? -magnitudeComparison : magnitudeComparison;
}

BigInt& BigInt::operator+=(const BigInt& other) {
    if (isZero()) {
        *this = other;
        return *this;
    }
    if (other.isZero()) return *this;
    if (negative_ == other.negative_) {
        magnitude_ = addMagnitudes(magnitude_, other.magnitude_);
        return *this;
    }
    int comparison = compareMagnitude(*this, other);
    if (comparison == 0) {
        magnitude_.clear();
        negative_ = false;
        return *this;
    }
    if (comparison > 0) {
        magnitude_ = subtractMagnitudes(magnitude_, other.magnitude_);
    } else {
        magnitude_ = subtractMagnitudes(other.magnitude_, magnitude_);
        negative_ = other.negative_;
    }
    return *this;
}

BigInt& BigInt::operator-=(const BigInt& other) {
    BigInt negated = other;
    negated.negate();
    return *this += negated;
}

BigInt& BigInt::operator*=(const BigInt& other) {
    if (isZero() || other.isZero()) {
        magnitude_.clear();
        negative_ = false;
        return *this;
    }
    magnitude_ = multiplyMagnitudes(magnitude_, other.magnitude_);
    negative_ = negative_ != other.negative_;
    return *this;
}

BigInt& BigInt::operator*=(std::uint64_t small) {
    if (isZero() || small == 0) {
        magnitude_.clear();
        negative_ = false;
        return *this;
    }
    magnitude_ = multiplySmall(magnitude_, small);
    return *this;
}

DivisionResult divideTruncated(const BigInt& dividend, const BigInt& divisor) {
    if (divisor.isZero()) throw std::domain_error("BigInt division by zero");
    MagnitudeDivision division =
        divideMagnitudes(dividend.limbs(), divisor.limbs());
    const bool quotientNegative =
        dividend.negativeFlag() != divisor.negativeFlag() && !division.quotient.empty();
    const bool remainderNegative =
        dividend.negativeFlag() && !division.remainder.empty();
    return {
        BigInt::fromMagnitude(std::move(division.quotient), quotientNegative),
        BigInt::fromMagnitude(std::move(division.remainder), remainderNegative),
    };
}

BigInt& BigInt::operator/=(const BigInt& other) {
    *this = divideTruncated(*this, other).quotient;
    return *this;
}

BigInt& BigInt::operator%=(const BigInt& other) {
    *this = divideTruncated(*this, other).remainder;
    return *this;
}

BigInt gcdAbs(BigInt left, BigInt right) {
    left = left.abs();
    right = right.abs();
    while (!right.isZero()) {
        BigInt remainder = left % right;
        left = std::move(right);
        right = std::move(remainder);
    }
    return left;
}

BigInt lcmAbs(const BigInt& left, const BigInt& right) {
    if (left.isZero() || right.isZero()) return BigInt{};
    BigInt gcd = gcdAbs(left.abs(), right.abs());
    BigInt result = left.abs() / gcd;
    result *= right.abs();
    return result;
}

std::ostream& operator<<(std::ostream& stream, const BigInt& value) {
    return stream << value.toString();
}

} // namespace gsb
