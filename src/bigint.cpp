#include "symra/bigint.hpp"

#include <algorithm>
#include <cassert>
#include <limits>
#include <stdexcept>

namespace symra {

namespace {

using Limb = uint32_t;
using Wide = uint64_t;

constexpr uint64_t kBase = uint64_t{1} << 32;
constexpr uint64_t kMask = kBase - 1;

unsigned leading_zero_count32(uint32_t value) {
#if defined(__GNUC__) || defined(__clang__)
    return static_cast<unsigned>(__builtin_clz(value));
#else
    unsigned count = 0;
    uint32_t mask = uint32_t{1} << 31;
    while ((value & mask) == 0) {
        ++count;
        mask >>= 1;
    }
    return count;
#endif
}

unsigned trailing_zero_count32(uint32_t value) {
#if defined(__GNUC__) || defined(__clang__)
    return static_cast<unsigned>(__builtin_ctz(value));
#else
    unsigned count = 0;
    while ((value & 1u) == 0) {
        ++count;
        value >>= 1;
    }
    return count;
#endif
}

std::vector<Limb> shift_left_magnitude(const std::vector<Limb>& input,
                                       unsigned shift, std::size_t extra = 0) {
    if (input.empty() || shift == 0) {
        std::vector<Limb> out = input;
        if (extra) {
            out.resize(out.size() + extra, 0);
        }
        return out;
    }
    const unsigned word_shift = shift / 32;
    const unsigned bit_shift = shift % 32;
    std::vector<Limb> out(input.size() + word_shift + extra + 1, 0);
    for (std::size_t i = 0; i < input.size(); ++i) {
        const uint64_t value = static_cast<uint64_t>(input[i]) << bit_shift;
        out[i + word_shift] |= static_cast<Limb>(value & kMask);
        out[i + word_shift + 1] |= static_cast<Limb>(value >> 32);
    }
    while (out.size() > input.size() + word_shift + extra && out.back() == 0) {
        out.pop_back();
    }
    if (out.size() < input.size() + word_shift + extra) {
        out.resize(input.size() + word_shift + extra, 0);
    }
    return out;
}

std::vector<Limb> shift_right_magnitude(const std::vector<Limb>& input,
                                        unsigned shift) {
    if (input.empty() || shift == 0) {
        return input;
    }
    const unsigned word_shift = shift / 32;
    const unsigned bit_shift = shift % 32;
    if (word_shift >= input.size()) {
        return {};
    }
    std::vector<Limb> out(input.size() - word_shift, 0);
    if (bit_shift == 0) {
        for (std::size_t i = 0; i < out.size(); ++i) {
            out[i] = input[i + word_shift];
        }
    } else {
        uint32_t carry = 0;
        for (std::size_t i = input.size(); i-- > word_shift;) {
            const uint32_t word = input[i];
            out[i - word_shift] =
                (word >> bit_shift) | (carry << (32 - bit_shift));
            carry = word & ((uint32_t{1} << bit_shift) - 1);
        }
    }
    while (!out.empty() && out.back() == 0) {
        out.pop_back();
    }
    return out;
}

} // namespace

BigInt::BigInt(int64_t value) {
    if (value == 0) {
        return;
    }
    uint64_t magnitude = 0;
    if (value < 0) {
        negative_ = true;
        magnitude = static_cast<uint64_t>(-(value + 1)) + 1;
    } else {
        magnitude = static_cast<uint64_t>(value);
    }
    limbs_.push_back(static_cast<Limb>(magnitude & kMask));
    magnitude >>= 32;
    if (magnitude != 0) {
        limbs_.push_back(static_cast<Limb>(magnitude));
    }
}

BigInt::BigInt(std::string_view decimal) { *this = parse(decimal); }

BigInt BigInt::from_int64(int64_t value) { return BigInt(value); }

BigInt BigInt::from_uint64(uint64_t value) {
    BigInt out;
    if (value == 0) {
        return out;
    }
    out.limbs_.push_back(static_cast<Limb>(value & kMask));
    value >>= 32;
    if (value != 0) {
        out.limbs_.push_back(static_cast<Limb>(value));
    }
    return out;
}

BigInt BigInt::parse(std::string_view decimal) {
    std::size_t begin = 0;
    while (begin < decimal.size() &&
           (decimal[begin] == ' ' || decimal[begin] == '\t' ||
            decimal[begin] == '\n' || decimal[begin] == '\r')) {
        ++begin;
    }
    std::size_t end = decimal.size();
    while (end > begin && (decimal[end - 1] == ' ' || decimal[end - 1] == '\t' ||
                           decimal[end - 1] == '\n' ||
                           decimal[end - 1] == '\r')) {
        --end;
    }
    if (begin == end) {
        throw std::invalid_argument("empty integer literal");
    }
    bool negative = false;
    if (decimal[begin] == '+' || decimal[begin] == '-') {
        negative = decimal[begin] == '-';
        ++begin;
    }
    if (begin == end) {
        throw std::invalid_argument("invalid integer literal");
    }
    BigInt out;
    std::size_t chunk_begin = begin;
    while (chunk_begin < end) {
        const std::size_t chunk_end = std::min(end, chunk_begin + 9);
        uint32_t chunk = 0;
        for (std::size_t i = chunk_begin; i < chunk_end; ++i) {
            if (decimal[i] < '0' || decimal[i] > '9') {
                throw std::invalid_argument("invalid integer literal");
            }
            chunk = chunk * 10 + static_cast<uint32_t>(decimal[i] - '0');
        }
        uint32_t multiplier = 1;
        for (std::size_t i = chunk_begin; i < chunk_end; ++i) {
            multiplier *= 10;
        }
        // out = out * multiplier + chunk
        BigInt temp = out.mul_u64(multiplier);
        temp = temp.add_u64(chunk);
        out = std::move(temp);
        chunk_begin = chunk_end;
    }
    out.negative_ = negative && !out.limbs_.empty();
    return out;
}

void BigInt::normalize() {
    while (!limbs_.empty() && limbs_.back() == 0) {
        limbs_.pop_back();
    }
    if (limbs_.empty()) {
        negative_ = false;
    }
}

std::size_t BigInt::bit_length() const noexcept {
    if (limbs_.empty()) {
        return 0;
    }
    return (limbs_.size() - 1) * 32 +
           (32 - leading_zero_count32(limbs_.back()));
}

std::string BigInt::to_string() const {
    if (limbs_.empty()) {
        return "0";
    }
    std::vector<Limb> value = limbs_;
    std::vector<uint32_t> chunks;
    constexpr uint32_t chunk_base = 1000000000u;
    while (!value.empty()) {
        uint64_t remainder = 0;
        for (std::size_t i = value.size(); i-- > 0;) {
            const uint64_t current = (remainder << 32) | value[i];
            value[i] = static_cast<Limb>(current / chunk_base);
            remainder = current % chunk_base;
        }
        while (!value.empty() && value.back() == 0) {
            value.pop_back();
        }
        chunks.push_back(static_cast<uint32_t>(remainder));
    }
    std::string out;
    if (negative_) {
        out.push_back('-');
    }
    out += std::to_string(chunks.back());
    for (std::size_t i = chunks.size() - 1; i-- > 0;) {
        std::string part = std::to_string(chunks[i]);
        out.append(9 - part.size(), '0');
        out += part;
    }
    return out;
}

BigInt BigInt::abs() const {
    BigInt out = *this;
    out.negative_ = false;
    return out;
}

BigInt BigInt::operator-() const {
    BigInt out = *this;
    if (!out.limbs_.empty()) {
        out.negative_ = !out.negative_;
    }
    return out;
}

int BigInt::compare_magnitude(const std::vector<Limb>& a,
                              const std::vector<Limb>& b) {
    if (a.size() < b.size()) {
        return -1;
    }
    if (a.size() > b.size()) {
        return 1;
    }
    for (std::size_t i = a.size(); i-- > 0;) {
        if (a[i] < b[i]) {
            return -1;
        }
        if (a[i] > b[i]) {
            return 1;
        }
    }
    return 0;
}

std::vector<Limb> BigInt::add_magnitude(const std::vector<Limb>& a,
                                        const std::vector<Limb>& b) {
    const std::size_t size = std::max(a.size(), b.size());
    std::vector<Limb> out(size + 1, 0);
    uint64_t carry = 0;
    for (std::size_t i = 0; i < size; ++i) {
        const uint64_t left = i < a.size() ? a[i] : 0;
        const uint64_t right = i < b.size() ? b[i] : 0;
        const uint64_t sum = left + right + carry;
        out[i] = static_cast<Limb>(sum & kMask);
        carry = sum >> 32;
    }
    out[size] = static_cast<Limb>(carry);
    while (!out.empty() && out.back() == 0) {
        out.pop_back();
    }
    return out;
}

std::vector<Limb> BigInt::sub_magnitude(const std::vector<Limb>& a,
                                        const std::vector<Limb>& b) {
    // Precondition: a >= b.
    std::vector<Limb> out(a.size(), 0);
    int64_t borrow = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const int64_t left = static_cast<int64_t>(a[i]);
        const int64_t right =
            static_cast<int64_t>(i < b.size() ? b[i] : 0) + borrow;
        int64_t diff = left - right;
        if (diff < 0) {
            diff += static_cast<int64_t>(kBase);
            borrow = 1;
        } else {
            borrow = 0;
        }
        out[i] = static_cast<Limb>(diff);
    }
    while (!out.empty() && out.back() == 0) {
        out.pop_back();
    }
    return out;
}

std::vector<Limb> BigInt::mul_magnitude(const std::vector<Limb>& a,
                                        const std::vector<Limb>& b) {
    if (a.empty() || b.empty()) {
        return {};
    }
    std::vector<Limb> out(a.size() + b.size(), 0);
    for (std::size_t i = 0; i < a.size(); ++i) {
        uint64_t carry = 0;
        const uint64_t left = a[i];
        for (std::size_t j = 0; j < b.size(); ++j) {
            const uint64_t current =
                left * b[j] + static_cast<uint64_t>(out[i + j]) + carry;
            out[i + j] = static_cast<Limb>(current & kMask);
            carry = current >> 32;
        }
        out[i + b.size()] = static_cast<Limb>(carry);
    }
    while (!out.empty() && out.back() == 0) {
        out.pop_back();
    }
    return out;
}

std::pair<std::vector<Limb>, std::vector<Limb>>
BigInt::divmod_magnitude(const std::vector<Limb>& dividend,
                         const std::vector<Limb>& divisor) {
    if (divisor.empty()) {
        throw std::domain_error("division by zero");
    }
    if (compare_magnitude(dividend, divisor) < 0) {
        return {{}, dividend};
    }
    const std::size_t n = divisor.size();
    if (n == 1) {
        const uint64_t d = divisor[0];
        std::vector<Limb> quotient(dividend.size(), 0);
        uint64_t remainder = 0;
        for (std::size_t i = dividend.size(); i-- > 0;) {
            const uint64_t current = (remainder << 32) | dividend[i];
            quotient[i] = static_cast<Limb>(current / d);
            remainder = current % d;
        }
        while (!quotient.empty() && quotient.back() == 0) {
            quotient.pop_back();
        }
        std::vector<Limb> remainder_out;
        if (remainder != 0) {
            remainder_out.push_back(static_cast<Limb>(remainder));
        }
        return {std::move(quotient), std::move(remainder_out)};
    }

    const unsigned shift = leading_zero_count32(divisor.back());
    std::vector<Limb> v = shift_left_magnitude(divisor, shift);
    std::vector<Limb> u = shift_left_magnitude(dividend, shift, 1);
    if (u.size() < dividend.size() + 1) {
        u.resize(dividend.size() + 1, 0);
    }
    const std::size_t m = dividend.size() - n;
    std::vector<Limb> quotient(m + 1, 0);

    for (std::size_t jj = m + 1; jj-- > 0;) {
        const std::size_t j = jj;
        const uint64_t numerator =
            (static_cast<uint64_t>(u[j + n]) << 32) | u[j + n - 1];
        uint64_t qhat = numerator / v[n - 1];
        uint64_t rhat = numerator % v[n - 1];
        if (qhat >= kBase) {
            qhat = kBase - 1;
            rhat = numerator - qhat * v[n - 1];
        }
        while (rhat < kBase &&
               static_cast<unsigned __int128>(qhat) * v[n - 2] >
                   (static_cast<unsigned __int128>(rhat) << 32) +
                       u[j + n - 2]) {
            --qhat;
            rhat += v[n - 1];
        }

        int64_t borrow = 0;
        for (std::size_t i = 0; i < n; ++i) {
            const uint64_t product = qhat * v[i];
            const uint64_t product_low = product & kMask;
            const uint64_t product_high = product >> 32;
            const int64_t current = static_cast<int64_t>(u[j + i]);
            int64_t difference = current - static_cast<int64_t>(product_low) -
                                 borrow;
            const int64_t shift_back = -(difference >> 32);
            u[j + i] =
                static_cast<Limb>(difference + (shift_back << 32));
            borrow = static_cast<int64_t>(product_high) + shift_back;
        }
        int64_t top = static_cast<int64_t>(u[j + n]) - borrow;
        u[j + n] = static_cast<Limb>(top & static_cast<int64_t>(kMask));
        if (top < 0) {
            --qhat;
            uint64_t carry = 0;
            for (std::size_t i = 0; i < n; ++i) {
                const uint64_t sum =
                    static_cast<uint64_t>(u[j + i]) + v[i] + carry;
                u[j + i] = static_cast<Limb>(sum & kMask);
                carry = sum >> 32;
            }
            u[j + n] = static_cast<Limb>(
                static_cast<uint64_t>(u[j + n]) + carry);
        }
        quotient[j] = static_cast<Limb>(qhat);
    }

    std::vector<Limb> remainder = shift_right_magnitude(
        std::vector<Limb>(u.begin(), u.begin() + n), shift);
    while (!quotient.empty() && quotient.back() == 0) {
        quotient.pop_back();
    }
    while (!remainder.empty() && remainder.back() == 0) {
        remainder.pop_back();
    }
    return {std::move(quotient), std::move(remainder)};
}

BigInt& BigInt::operator+=(const BigInt& other) {
    if (other.limbs_.empty()) {
        return *this;
    }
    if (limbs_.empty()) {
        *this = other;
        return *this;
    }
    if (negative_ == other.negative_) {
        limbs_ = add_magnitude(limbs_, other.limbs_);
        return *this;
    }
    const int cmp = compare_magnitude(limbs_, other.limbs_);
    if (cmp == 0) {
        limbs_.clear();
        negative_ = false;
    } else if (cmp > 0) {
        limbs_ = sub_magnitude(limbs_, other.limbs_);
    } else {
        limbs_ = sub_magnitude(other.limbs_, limbs_);
        negative_ = other.negative_;
    }
    normalize();
    return *this;
}

BigInt& BigInt::operator-=(const BigInt& other) {
    if (other.limbs_.empty()) {
        return *this;
    }
    if (limbs_.empty()) {
        *this = -other;
        return *this;
    }
    if (negative_ != other.negative_) {
        limbs_ = add_magnitude(limbs_, other.limbs_);
        return *this;
    }
    const int cmp = compare_magnitude(limbs_, other.limbs_);
    if (cmp == 0) {
        limbs_.clear();
        negative_ = false;
    } else if (cmp > 0) {
        limbs_ = sub_magnitude(limbs_, other.limbs_);
    } else {
        limbs_ = sub_magnitude(other.limbs_, limbs_);
        negative_ = !negative_;
    }
    normalize();
    return *this;
}

BigInt& BigInt::operator*=(const BigInt& other) {
    if (limbs_.empty() || other.limbs_.empty()) {
        limbs_.clear();
        negative_ = false;
        return *this;
    }
    limbs_ = mul_magnitude(limbs_, other.limbs_);
    negative_ = negative_ != other.negative_;
    return *this;
}

BigInt& BigInt::operator/=(const BigInt& other) {
    *this = divmod(*this, other).first;
    return *this;
}

BigInt& BigInt::operator%=(const BigInt& other) {
    *this = divmod(*this, other).second;
    return *this;
}

BigInt& BigInt::operator<<=(unsigned bits) {
    if (limbs_.empty() || bits == 0) {
        return *this;
    }
    limbs_ = shift_left_magnitude(limbs_, bits);
    return *this;
}

BigInt& BigInt::operator>>=(unsigned bits) {
    if (limbs_.empty() || bits == 0) {
        return *this;
    }
    limbs_ = shift_right_magnitude(limbs_, bits);
    if (limbs_.empty()) {
        negative_ = false;
    }
    return *this;
}

BigInt& BigInt::operator++() { return *this += BigInt(1); }
BigInt& BigInt::operator--() { return *this -= BigInt(1); }

int BigInt::compare(const BigInt& other) const {
    if (negative_ != other.negative_) {
        return negative_ ? -1 : 1;
    }
    const int magnitude = compare_magnitude(limbs_, other.limbs_);
    return negative_ ? -magnitude : magnitude;
}

bool BigInt::operator==(const BigInt& other) const {
    return negative_ == other.negative_ && limbs_ == other.limbs_;
}

std::pair<BigInt, BigInt> BigInt::divmod(const BigInt& dividend,
                                         const BigInt& divisor) {
    if (divisor.limbs_.empty()) {
        throw std::domain_error("division by zero");
    }
    auto [qmag, rmag] =
        divmod_magnitude(dividend.limbs_, divisor.limbs_);
    BigInt quotient;
    quotient.limbs_ = std::move(qmag);
    quotient.negative_ = !quotient.limbs_.empty() &&
                         (dividend.negative_ != divisor.negative_);
    quotient.normalize();
    BigInt remainder;
    remainder.limbs_ = std::move(rmag);
    remainder.negative_ = !remainder.limbs_.empty() && dividend.negative_;
    remainder.normalize();
    return {std::move(quotient), std::move(remainder)};
}

BigInt BigInt::gcd(BigInt a, BigInt b) {
    a.negative_ = false;
    b.negative_ = false;
    while (!b.limbs_.empty()) {
        auto division = divmod(a, b);
        a = std::move(b);
        b = std::move(division.second);
        b.negative_ = false;
    }
    return a;
}

uint64_t BigInt::mod_u64(uint64_t modulus) const {
    if (modulus == 0) {
        throw std::domain_error("modulo by zero");
    }
    uint64_t remainder = 0;
    for (std::size_t i = limbs_.size(); i-- > 0;) {
        const unsigned __int128 current =
            (static_cast<unsigned __int128>(remainder) << 32) | limbs_[i];
        remainder = static_cast<uint64_t>(current % modulus);
    }
    return remainder;
}

BigInt BigInt::mul_u64(uint64_t value) const {
    BigInt out;
    if (limbs_.empty() || value == 0) {
        return out;
    }
    out.negative_ = negative_;
    out.limbs_.assign(limbs_.size() + 2, 0);
    uint64_t carry = 0;
    for (std::size_t i = 0; i < limbs_.size(); ++i) {
        const unsigned __int128 current =
            static_cast<unsigned __int128>(limbs_[i]) * value + carry;
        out.limbs_[i] = static_cast<Limb>(current & kMask);
        carry = static_cast<uint64_t>(current >> 32);
    }
    std::size_t index = limbs_.size();
    while (carry != 0) {
        out.limbs_[index++] = static_cast<Limb>(carry & kMask);
        carry >>= 32;
    }
    out.normalize();
    return out;
}

BigInt BigInt::add_u64(uint64_t value) const {
    BigInt out = *this;
    if (value == 0) {
        return out;
    }
    if (out.limbs_.empty()) {
        out = BigInt::from_uint64(value);
        return out;
    }
    if (!out.negative_) {
        uint64_t carry = value;
        for (std::size_t i = 0; i < out.limbs_.size() && carry != 0; ++i) {
            const uint64_t sum = static_cast<uint64_t>(out.limbs_[i]) + carry;
            out.limbs_[i] = static_cast<Limb>(sum & kMask);
            carry = sum >> 32;
        }
        if (carry != 0) {
            out.limbs_.push_back(static_cast<Limb>(carry));
        }
        return out;
    }
    // Negative value: magnitude - value.
    BigInt positive = BigInt::from_uint64(value);
    out.negative_ = false;
    if (compare_magnitude(out.limbs_, positive.limbs_) >= 0) {
        out.limbs_ = sub_magnitude(out.limbs_, positive.limbs_);
        out.negative_ = true;
        out.normalize();
    } else {
        out.limbs_ = sub_magnitude(positive.limbs_, out.limbs_);
        out.negative_ = false;
    }
    return out;
}

uint64_t BigInt::divmod_u64(uint64_t divisor, uint64_t& remainder) const {
    if (divisor == 0) {
        throw std::domain_error("division by zero");
    }
    BigInt q = *this;
    remainder = 0;
    for (std::size_t i = q.limbs_.size(); i-- > 0;) {
        const unsigned __int128 current =
            (static_cast<unsigned __int128>(remainder) << 32) | q.limbs_[i];
        q.limbs_[i] = static_cast<Limb>(current / divisor);
        remainder = static_cast<uint64_t>(current % divisor);
    }
    while (!q.limbs_.empty() && q.limbs_.back() == 0) {
        q.limbs_.pop_back();
    }
    // Only the quotient's least-significant limb is returned; this helper is
    // used with small quotients in this library.
    return q.limbs_.empty() ? 0 : q.limbs_[0];
}

unsigned BigInt::trailing_zero_bits() const {
    if (limbs_.empty()) {
        return 0;
    }
    std::size_t index = 0;
    while (index < limbs_.size() && limbs_[index] == 0) {
        ++index;
    }
    if (index == limbs_.size()) {
        return 0;
    }
    return static_cast<unsigned>(index * 32 + trailing_zero_count32(limbs_[index]));
}

} // namespace symra
