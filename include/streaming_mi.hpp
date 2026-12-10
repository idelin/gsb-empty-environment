#ifndef STREAMING_MI_STREAMING_MI_HPP
#define STREAMING_MI_STREAMING_MI_HPP

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace streaming_mi {

// ---------------------------------------------------------------------------
// Public result types
// ---------------------------------------------------------------------------

struct boundary_diagnostics {
    std::uint64_t observations = 0;
    std::uint64_t zero_weight_observations = 0;
    std::uint64_t active_joint_buckets = 0;
    std::uint64_t active_x_values = 0;
    std::uint64_t active_y_values = 0;

    bool empty = true;
    bool total_weight_zero = true;
    bool exactly_independent = false;
    bool lower_bound_clamped = false;
    bool upper_bound_clamped = false;

    long double unclamped_value = 0.0L;
    long double lower_bound = 0.0L;
    long double upper_bound = 0.0L;
    long double lower_clamp_amount = 0.0L;
    long double upper_clamp_amount = 0.0L;
};

struct mutual_information_result {
    long double mutual_information = 0.0L;
    long double entropy_x = 0.0L;
    long double entropy_y = 0.0L;
    long double conditional_entropy_x_given_y = 0.0L;
    long double conditional_entropy_y_given_x = 0.0L;
    boundary_diagnostics diagnostics{};

    long double information_gain() const noexcept { return mutual_information; }
    long double value() const noexcept { return mutual_information; }
    long double mi() const noexcept { return mutual_information; }
    long double h_x() const noexcept { return entropy_x; }
    long double h_y() const noexcept { return entropy_y; }
    long double h_x_given_y() const noexcept {
        return conditional_entropy_x_given_y;
    }
    long double h_y_given_x() const noexcept {
        return conditional_entropy_y_given_x;
    }
    long double mutual_information_nats() const noexcept {
        return mutual_information * std::log(2.0L);
    }
    long double entropy_x_nats() const noexcept {
        return entropy_x * std::log(2.0L);
    }
    long double entropy_y_nats() const noexcept {
        return entropy_y * std::log(2.0L);
    }

    long double normalized_mutual_information() const noexcept {
        const long double d = std::min(entropy_x, entropy_y);
        return d > 0.0L ? mutual_information / d : 0.0L;
    }
};

struct conditional_mutual_information_result {
    long double conditional_mutual_information = 0.0L;
    long double entropy_z = 0.0L;
    long double conditional_entropy_x_given_z = 0.0L;
    long double conditional_entropy_y_given_z = 0.0L;
    boundary_diagnostics diagnostics{};

    long double information_gain() const noexcept {
        return conditional_mutual_information;
    }
    long double value() const noexcept { return conditional_mutual_information; }
    long double cmi() const noexcept {
        return conditional_mutual_information;
    }
    long double h_x_given_z() const noexcept {
        return conditional_entropy_x_given_z;
    }
    long double h_y_given_z() const noexcept {
        return conditional_entropy_y_given_z;
    }
    long double conditional_mutual_information_nats() const noexcept {
        return conditional_mutual_information * std::log(2.0L);
    }
    long double entropy_z_nats() const noexcept {
        return entropy_z * std::log(2.0L);
    }
    long double conditional_entropy_x_given_z_nats() const noexcept {
        return conditional_entropy_x_given_z * std::log(2.0L);
    }
    long double conditional_entropy_y_given_z_nats() const noexcept {
        return conditional_entropy_y_given_z * std::log(2.0L);
    }
};

namespace detail {

// Exact non-negative integer with base 2^32 limbs.  It is deliberately a
// vector rather than a machine integer: the number of significant bits then
// depends only on the accumulated weight, never on the number of observations.
class big_uint {
public:
    big_uint() = default;

    static big_uint from_u64(std::uint64_t value) {
        big_uint out;
        if (value != 0) {
            out.limbs_.push_back(static_cast<std::uint32_t>(value));
            const std::uint32_t high = static_cast<std::uint32_t>(value >> 32);
            if (high != 0) {
                out.limbs_.push_back(high);
            }
        }
        return out;
    }

    bool zero() const noexcept { return limbs_.empty(); }

    std::size_t limb_count() const noexcept { return limbs_.size(); }

    int bit_length() const noexcept {
        if (limbs_.empty()) {
            return 0;
        }
        const std::uint32_t top = limbs_.back();
        return static_cast<int>((limbs_.size() - 1U) * 32U) +
               (32 - std::countl_zero(top));
    }

    void add(const big_uint& other) {
        if (other.limbs_.empty()) {
            return;
        }
        if (limbs_.size() < other.limbs_.size()) {
            limbs_.resize(other.limbs_.size(), 0U);
        }
        std::uint64_t carry = 0;
        std::size_t i = 0;
        for (; i < other.limbs_.size(); ++i) {
            const std::uint64_t sum =
                static_cast<std::uint64_t>(limbs_[i]) +
                static_cast<std::uint64_t>(other.limbs_[i]) + carry;
            limbs_[i] = static_cast<std::uint32_t>(sum);
            carry = sum >> 32;
        }
        while (carry != 0) {
            if (i == limbs_.size()) {
                limbs_.push_back(0U);
            }
            const std::uint64_t sum =
                static_cast<std::uint64_t>(limbs_[i]) + carry;
            limbs_[i] = static_cast<std::uint32_t>(sum);
            carry = sum >> 32;
            ++i;
        }
        trim_high_zero_limbs();
    }

    // Adds other << bit_shift.  bit_shift is in bits and may be zero.
    void add_shifted(const big_uint& other, std::size_t bit_shift) {
        if (other.limbs_.empty()) {
            return;
        }
        const std::size_t word_shift = bit_shift / 32U;
        const unsigned bit_offset = static_cast<unsigned>(bit_shift % 32U);
        const std::size_t needed =
            word_shift + other.limbs_.size() + (bit_offset == 0U ? 0U : 1U);
        if (limbs_.size() < needed) {
            limbs_.resize(needed, 0U);
        }

        std::uint64_t carry = 0;
        for (std::size_t i = 0; i < other.limbs_.size(); ++i) {
            const std::uint64_t shifted =
                (static_cast<std::uint64_t>(other.limbs_[i]) << bit_offset) +
                carry;
            const std::size_t index = word_shift + i;
            const std::uint64_t sum =
                static_cast<std::uint64_t>(limbs_[index]) +
                static_cast<std::uint32_t>(shifted);
            limbs_[index] = static_cast<std::uint32_t>(sum);
            carry = (shifted >> 32) + (sum >> 32);
        }

        std::size_t index = word_shift + other.limbs_.size();
        while (carry != 0) {
            if (index == limbs_.size()) {
                limbs_.push_back(0U);
            }
            const std::uint64_t sum =
                static_cast<std::uint64_t>(limbs_[index]) + carry;
            limbs_[index] = static_cast<std::uint32_t>(sum);
            carry = sum >> 32;
            ++index;
        }
        trim_high_zero_limbs();
    }

    big_uint shifted_left(std::size_t bit_shift) const {
        if (limbs_.empty() || bit_shift == 0U) {
            return *this;
        }
        const std::size_t word_shift = bit_shift / 32U;
        const unsigned bit_offset = static_cast<unsigned>(bit_shift % 32U);
        big_uint out;
        out.limbs_.assign(limbs_.size() + word_shift + 1U, 0U);
        for (std::size_t i = 0; i < limbs_.size(); ++i) {
            const std::uint64_t shifted =
                static_cast<std::uint64_t>(limbs_[i]) << bit_offset;
            out.limbs_[i + word_shift] |=
                static_cast<std::uint32_t>(shifted);
            out.limbs_[i + word_shift + 1U] |=
                static_cast<std::uint32_t>(shifted >> 32);
        }
        out.trim_high_zero_limbs();
        return out;
    }

    void shift_left(std::size_t bit_shift) {
        if (limbs_.empty() || bit_shift == 0U) {
            return;
        }
        *this = shifted_left(bit_shift);
    }

    // Removes all low zero bits.  Returns the number of removed bits.  A
    // canonical representation makes exact merge/equality checks cheap and
    // keeps one bucket independent of its insertion history.
    std::size_t strip_low_zero_bits() {
        if (limbs_.empty()) {
            return 0U;
        }
        std::size_t removed = 0U;
        std::size_t whole_words = 0U;
        while (whole_words < limbs_.size() && limbs_[whole_words] == 0U) {
            ++whole_words;
        }
        if (whole_words == limbs_.size()) {
            limbs_.clear();
            return removed;
        }
        if (whole_words != 0U) {
            limbs_.erase(limbs_.begin(),
                         limbs_.begin() +
                             static_cast<std::ptrdiff_t>(whole_words));
            removed += whole_words * 32U;
        }
        const unsigned low_zero_bits =
            static_cast<unsigned>(std::countr_zero(limbs_.front()));
        if (low_zero_bits != 0U) {
            shift_right_small(low_zero_bits);
            removed += low_zero_bits;
        }
        trim_high_zero_limbs();
        return removed;
    }

    // Returns floor(value * 2^-exponent) for exponent = bit_length - 1, i.e.
    // a mantissa in [1, 2), together with that exponent.
    std::pair<long double, int> normalized() const noexcept {
        const int bits = bit_length();
        if (bits == 0) {
            return {0.0L, 0};
        }
        if (bits <= 64) {
            std::uint64_t value = limbs_.front();
            if (limbs_.size() > 1U) {
                value |= static_cast<std::uint64_t>(limbs_[1]) << 32;
            }
            return {std::ldexp(static_cast<long double>(value),
                               -(bits - 1)),
                    bits - 1};
        }
        return {std::ldexp(static_cast<long double>(top_64_bits()), -63),
                bits - 1};
    }

    static big_uint multiply(const big_uint& a, const big_uint& b) {
        big_uint out;
        if (a.zero() || b.zero()) {
            return out;
        }
        out.limbs_.assign(a.limbs_.size() + b.limbs_.size(), 0U);
        for (std::size_t i = 0; i < a.limbs_.size(); ++i) {
            std::uint64_t carry = 0;
            const std::uint64_t ai = a.limbs_[i];
            for (std::size_t j = 0; j < b.limbs_.size(); ++j) {
                const std::uint64_t current =
                    static_cast<std::uint64_t>(out.limbs_[i + j]) +
                    ai * static_cast<std::uint64_t>(b.limbs_[j]) + carry;
                out.limbs_[i + j] = static_cast<std::uint32_t>(current);
                carry = current >> 32;
            }
            std::size_t index = i + b.limbs_.size();
            while (carry != 0) {
                if (index == out.limbs_.size()) {
                    out.limbs_.push_back(0U);
                }
                const std::uint64_t current =
                    static_cast<std::uint64_t>(out.limbs_[index]) + carry;
                out.limbs_[index] = static_cast<std::uint32_t>(current);
                carry = current >> 32;
                ++index;
            }
        }
        out.trim_high_zero_limbs();
        return out;
    }

    static int compare(const big_uint& a, const big_uint& b) noexcept {
        if (a.limbs_.size() != b.limbs_.size()) {
            return a.limbs_.size() < b.limbs_.size() ? -1 : 1;
        }
        for (std::size_t i = a.limbs_.size(); i != 0U; --i) {
            if (a.limbs_[i - 1U] != b.limbs_[i - 1U]) {
                return a.limbs_[i - 1U] < b.limbs_[i - 1U] ? -1 : 1;
            }
        }
        return 0;
    }

    friend bool operator==(const big_uint& a, const big_uint& b) noexcept {
        return a.limbs_ == b.limbs_;
    }

private:
    std::vector<std::uint32_t> limbs_;

    void trim_high_zero_limbs() noexcept {
        while (!limbs_.empty() && limbs_.back() == 0U) {
            limbs_.pop_back();
        }
    }

    std::uint64_t top_64_bits() const noexcept {
        const int bits = bit_length();
        const std::size_t shift =
            static_cast<std::size_t>(bits > 64 ? bits - 64 : 0);
        const std::size_t word = shift / 32U;
        const unsigned offset = static_cast<unsigned>(shift % 32U);
        const std::uint64_t low =
            word < limbs_.size() ? static_cast<std::uint64_t>(limbs_[word]) : 0U;
        const std::uint64_t middle =
            word + 1U < limbs_.size()
                ? static_cast<std::uint64_t>(limbs_[word + 1U])
                : 0U;
        const std::uint64_t high =
            word + 2U < limbs_.size()
                ? static_cast<std::uint64_t>(limbs_[word + 1U + 1U])
                : 0U;
        const std::uint64_t low64 = low | (middle << 32);
        if (offset == 0U) {
            return low64;
        }
        return (low64 >> offset) | (high << (64U - offset));
    }

    void shift_right_small(unsigned bits) noexcept {
        if (bits == 0U || limbs_.empty()) {
            return;
        }
        if (bits >= 32U) {
            const std::size_t words = bits / 32U;
            const unsigned rest = bits % 32U;
            if (words >= limbs_.size()) {
                limbs_.clear();
                return;
            }
            limbs_.erase(limbs_.begin(),
                         limbs_.begin() +
                             static_cast<std::ptrdiff_t>(words));
            if (rest != 0U) {
                shift_right_small(rest);
            }
            return;
        }
        const unsigned inverse = 32U - bits;
        for (std::size_t i = 0; i < limbs_.size(); ++i) {
            const std::uint32_t next =
                (i + 1U < limbs_.size()) ? limbs_[i + 1U] : 0U;
            limbs_[i] = (limbs_[i] >> bits) | (next << inverse);
        }
        trim_high_zero_limbs();
    }
};

// Exact non-negative binary rational: value = digits * 2^exponent.
//
// Every accepted sample weight is decomposed into its exact binary
// significand and exponent.  Consequently addition is associative and
// commutative, and merging shards in any topology produces exactly the same
// bucket value as a single-pass scan.
struct weight_sum {
    big_uint digits;
    std::int64_t exponent = 0;

    bool zero() const noexcept { return digits.zero(); }

    static weight_sum from_long_double(long double value) {
        weight_sum out;
        if (!(value > 0.0L)) {
            return out;
        }
        int exp2 = 0;
        const long double mantissa = std::frexp(value, &exp2);
        constexpr int digits_count = std::numeric_limits<long double>::digits;
        long double fraction = mantissa;
        int remaining = digits_count;
        int bit_position = 0;
        while (remaining > 0) {
            const int chunk = remaining < 32 ? remaining : 32;
            const long double scaled = std::ldexp(fraction, chunk);
            const long double integer_part = std::floor(scaled);
            const std::uint32_t limb =
                static_cast<std::uint32_t>(integer_part);
            if (limb != 0U) {
                out.digits.add_shifted(
                    big_uint::from_u64(limb),
                    static_cast<std::size_t>(bit_position));
            }
            fraction = scaled - integer_part;
            remaining -= chunk;
            bit_position += chunk;
        }
        out.exponent = static_cast<std::int64_t>(exp2) - digits_count;
        out.normalize();
        return out;
    }

    static weight_sum from_uint64(std::uint64_t value) {
        weight_sum out;
        out.digits = big_uint::from_u64(value);
        out.exponent = 0;
        out.normalize();
        return out;
    }

    void add(const weight_sum& other) {
        if (other.zero()) {
            return;
        }
        if (zero()) {
            *this = other;
            return;
        }
        const std::int64_t delta = other.exponent - exponent;
        if (delta >= 0) {
            digits.add_shifted(other.digits,
                               static_cast<std::size_t>(delta));
        } else {
            digits.shift_left(static_cast<std::size_t>(-delta));
            digits.add(other.digits);
            exponent = other.exponent;
        }
        normalize();
    }

    void normalize() {
        if (digits.zero()) {
            exponent = 0;
            return;
        }
        exponent += static_cast<std::int64_t>(digits.strip_low_zero_bits());
    }

    friend bool operator==(const weight_sum& a,
                           const weight_sum& b) noexcept {
        return a.exponent == b.exponent && a.digits == b.digits;
    }
};

inline long double ln2() noexcept {
    static const long double value = std::log(2.0L);
    return value;
}

inline long double inv_ln2() noexcept {
    static const long double value = 1.0L / std::log(2.0L);
    return value;
}

inline long double log_big_uint(const big_uint& value) noexcept {
    const auto [mantissa, exponent] = value.normalized();
    return std::log(mantissa) + static_cast<long double>(exponent) * ln2();
}

inline long double log_value(const weight_sum& value) noexcept {
    return log_big_uint(value.digits) +
           static_cast<long double>(value.exponent) * ln2();
}

// log(num / den), with the binary exponents kept separate.  A uniform
// multiplication by a power of two therefore changes no floating operation at
// all and gives bit-for-bit identical results.
inline long double log_ratio(const weight_sum& num,
                             const weight_sum& den) noexcept {
    return (log_big_uint(num.digits) - log_big_uint(den.digits)) +
           static_cast<long double>(num.exponent - den.exponent) * ln2();
}

inline long double ratio(const weight_sum& num,
                         const weight_sum& den) noexcept {
    if (num.zero()) {
        return 0.0L;
    }
    const auto [num_mantissa, num_exponent] = num.digits.normalized();
    const auto [den_mantissa, den_exponent] = den.digits.normalized();
    const std::int64_t exponent =
        static_cast<std::int64_t>(num_exponent - den_exponent) +
        (num.exponent - den.exponent);
    if (exponent > std::numeric_limits<int>::max()) {
        return std::numeric_limits<long double>::infinity();
    }
    if (exponent < std::numeric_limits<int>::min()) {
        return 0.0L;
    }
    return std::ldexp(num_mantissa / den_mantissa,
                      static_cast<int>(exponent));
}

// log((a*b) / (c*d)) without forming the products.  The exponent part is
// accumulated exactly as an integer before being converted to long double.
inline long double log_product_ratio(const weight_sum& a,
                                     const weight_sum& b,
                                     const weight_sum& c,
                                     const weight_sum& d) noexcept {
    const long double mantissa_part =
        (log_big_uint(a.digits) + log_big_uint(b.digits)) -
        (log_big_uint(c.digits) + log_big_uint(d.digits));
    const std::int64_t exponent_part =
        a.exponent + b.exponent - c.exponent - d.exponent;
    return mantissa_part +
           static_cast<long double>(exponent_part) * ln2();
}

// Exact comparison of a*b and c*d as binary rationals.
inline int compare_products(const weight_sum& a,
                            const weight_sum& b,
                            const weight_sum& c,
                            const weight_sum& d) {
    if (a.zero() || b.zero()) {
        return (c.zero() || d.zero()) ? 0 : -1;
    }
    if (c.zero() || d.zero()) {
        return 1;
    }
    const big_uint left = big_uint::multiply(a.digits, b.digits);
    const big_uint right = big_uint::multiply(c.digits, d.digits);
    const std::int64_t left_exponent = a.exponent + b.exponent;
    const std::int64_t right_exponent = c.exponent + d.exponent;

    const int left_bits = left.bit_length();
    const int right_bits = right.bit_length();
    if (left_bits == 0 || right_bits == 0) {
        return left_bits == right_bits ? 0 : (left_bits < right_bits ? -1 : 1);
    }
    const std::int64_t left_msb =
        static_cast<std::int64_t>(left_bits - 1) + left_exponent;
    const std::int64_t right_msb =
        static_cast<std::int64_t>(right_bits - 1) + right_exponent;
    if (left_msb != right_msb) {
        return left_msb < right_msb ? -1 : 1;
    }

    const std::int64_t base = std::min(left_exponent, right_exponent);
    const big_uint aligned_left = left.shifted_left(
        static_cast<std::size_t>(left_exponent - base));
    const big_uint aligned_right = right.shifted_left(
        static_cast<std::size_t>(right_exponent - base));
    return big_uint::compare(aligned_left, aligned_right);
}

inline bool products_equal(const weight_sum& a,
                           const weight_sum& b,
                           const weight_sum& c,
                           const weight_sum& d) {
    // Avoid the expensive exact multiplication unless the logarithmic
    // estimate says equality is plausible.
    const long double estimate = log_product_ratio(a, b, c, d);
    if (std::fabs(estimate) > 1.0e-7L) {
        return false;
    }
    return compare_products(a, b, c, d) == 0;
}

template <class Value>
inline long double deterministic_sum(std::vector<Value>& values) {
    if (values.empty()) {
        return 0.0L;
    }
    std::sort(values.begin(), values.end());
    long double sum = 0.0L;
    long double compensation = 0.0L;
    for (const Value value : values) {
        const long double next = sum + value;
        if (std::fabs(sum) >= std::fabs(value)) {
            compensation += (sum - next) + value;
        } else {
            compensation += (value - next) + sum;
        }
        sum = next;
    }
    return sum + compensation;
}

template <class Key>
inline long double entropy_from_marginal(
    const std::map<Key, weight_sum>& marginal,
    const weight_sum& total) {
    std::vector<long double> terms;
    terms.reserve(marginal.size());
    for (const auto& entry : marginal) {
        const weight_sum& count = entry.second;
        if (count.zero()) {
            continue;
        }
        long double p = ratio(count, total);
        if (!(p > 0.0L)) {
            continue;
        }
        if (p > 1.0L) {
            p = 1.0L;
        }
        long double log_p = log_ratio(count, total);
        if (log_p > 0.0L) {
            log_p = 0.0L;
        }
        terms.push_back(-p * log_p * inv_ln2());
    }
    long double entropy = deterministic_sum(terms);
    if (entropy < 0.0L) {
        entropy = 0.0L;
    }
    return entropy;
}

template <class JointKey, class ConditioningKey>
inline long double conditional_entropy_from_joint(
    const std::map<JointKey, weight_sum>& joint,
    const weight_sum& total,
    const std::map<ConditioningKey, weight_sum>& conditioning,
    const auto& conditioning_key_of_joint) {
    std::vector<long double> terms;
    terms.reserve(joint.size());
    for (const auto& entry : joint) {
        const weight_sum& joint_count = entry.second;
        if (joint_count.zero()) {
            continue;
        }
        const auto it = conditioning.find(conditioning_key_of_joint(entry.first));
        if (it == conditioning.end() || it->second.zero()) {
            continue;
        }
        long double p = ratio(joint_count, total);
        if (!(p > 0.0L)) {
            continue;
        }
        if (p > 1.0L) {
            p = 1.0L;
        }
        long double log_conditional =
            log_ratio(it->second, joint_count);
        if (log_conditional < 0.0L) {
            log_conditional = 0.0L;
        }
        terms.push_back(p * log_conditional * inv_ln2());
    }
    long double entropy = deterministic_sum(terms);
    if (entropy < 0.0L) {
        entropy = 0.0L;
    }
    return entropy;
}

template <class Weight>
inline long double checked_weight(Weight weight) {
    const long double value = static_cast<long double>(weight);
    if (std::isnan(value) || std::isinf(value)) {
        throw std::invalid_argument(
            "streaming_mi: sample weights must be finite");
    }
    if (value < 0.0L) {
        throw std::invalid_argument(
            "streaming_mi: sample weights must be non-negative");
    }
    return value;
}

}  // namespace detail

// ---------------------------------------------------------------------------
// Mutual information: X vs Y
// ---------------------------------------------------------------------------

template <class KeyX = std::uint64_t,
          class KeyY = KeyX,
          class Weight = long double>
class MutualInformation {
public:
    using key_x_type = KeyX;
    using key_y_type = KeyY;
    using weight_type = Weight;
    using joint_key_type = std::pair<KeyX, KeyY>;

    bool add(const KeyX& x, const KeyY& y, Weight weight = Weight{1}) {
        const long double value = detail::checked_weight(weight);
        if (!(value > 0.0L)) {
            ++zero_weight_observations_;
            return false;
        }
        detail::weight_sum delta;
        if constexpr (std::is_integral_v<Weight>) {
            delta = detail::weight_sum::from_uint64(
                static_cast<std::uint64_t>(weight));
        } else {
            delta = detail::weight_sum::from_long_double(value);
        }
        auto [it, inserted] = joint_counts_.try_emplace(joint_key_type{x, y});
        (void)inserted;
        it->second.add(delta);
        total_.add(delta);
        ++observations_;
        return true;
    }

    bool update(const KeyX& x, const KeyY& y, Weight weight = Weight{1}) {
        return add(x, y, weight);
    }

    bool observe(const KeyX& x, const KeyY& y, Weight weight = Weight{1}) {
        return add(x, y, weight);
    }

    bool add_sample(const KeyX& x, const KeyY& y,
                    Weight weight = Weight{1}) {
        return add(x, y, weight);
    }

    bool add_event(const KeyX& x, const KeyY& y,
                   Weight weight = Weight{1}) {
        return add(x, y, weight);
    }

    void merge(const MutualInformation& other) {
        if (this == &other) {
            const MutualInformation copy(other);
            merge(copy);
            return;
        }
        total_.add(other.total_);
        observations_ += other.observations_;
        zero_weight_observations_ += other.zero_weight_observations_;
        for (const auto& entry : other.joint_counts_) {
            auto [it, inserted] =
                joint_counts_.try_emplace(entry.first);
            (void)inserted;
            it->second.add(entry.second);
        }
    }

    void combine(const MutualInformation& other) { merge(other); }
    void merge_from(const MutualInformation& other) { merge(other); }

    MutualInformation& operator+=(const MutualInformation& other) {
        merge(other);
        return *this;
    }

    friend MutualInformation operator+(MutualInformation lhs,
                                        const MutualInformation& rhs) {
        lhs.merge(rhs);
        return lhs;
    }

    mutual_information_result result() const {
        mutual_information_result out;
        out.diagnostics.observations = observations_;
        out.diagnostics.zero_weight_observations =
            zero_weight_observations_;
        out.diagnostics.active_joint_buckets = joint_counts_.size();

        if (joint_counts_.empty() || total_.zero()) {
            out.diagnostics.empty = true;
            out.diagnostics.total_weight_zero = true;
            out.diagnostics.exactly_independent = true;
            return out;
        }

        std::map<KeyX, detail::weight_sum> marginal_x;
        std::map<KeyY, detail::weight_sum> marginal_y;
        for (const auto& entry : joint_counts_) {
            marginal_x[entry.first.first].add(entry.second);
            marginal_y[entry.first.second].add(entry.second);
        }

        out.entropy_x =
            detail::entropy_from_marginal(marginal_x, total_);
        out.entropy_y =
            detail::entropy_from_marginal(marginal_y, total_);

        bool factorized = true;
        std::vector<long double> terms;
        terms.reserve(joint_counts_.size());
        for (const auto& entry : joint_counts_) {
            const detail::weight_sum& joint_count = entry.second;
            if (joint_count.zero()) {
                continue;
            }
            const detail::weight_sum& x_count =
                marginal_x.find(entry.first.first)->second;
            const detail::weight_sum& y_count =
                marginal_y.find(entry.first.second)->second;
            const long double log_ratio_value = detail::log_product_ratio(
                joint_count, total_, x_count, y_count);
            if (factorized &&
                !detail::products_equal(joint_count, total_, x_count,
                                        y_count)) {
                factorized = false;
            }
            const long double p = detail::ratio(joint_count, total_);
            if (p > 0.0L) {
                terms.push_back(p * log_ratio_value * detail::inv_ln2());
            }
        }

        const long double raw = detail::deterministic_sum(terms);
        out.diagnostics.empty = false;
        out.diagnostics.total_weight_zero = false;
        out.diagnostics.active_x_values = marginal_x.size();
        out.diagnostics.active_y_values = marginal_y.size();
        out.diagnostics.exactly_independent = factorized;
        out.diagnostics.unclamped_value = raw;
        out.diagnostics.lower_bound = 0.0L;
        out.diagnostics.upper_bound =
            std::min(out.entropy_x, out.entropy_y);

        long double value = factorized ? 0.0L : raw;
        if (value < 0.0L) {
            out.diagnostics.lower_bound_clamped = true;
            out.diagnostics.lower_clamp_amount = -value;
            value = 0.0L;
        }
        if (value > out.diagnostics.upper_bound) {
            out.diagnostics.upper_bound_clamped = true;
            out.diagnostics.upper_clamp_amount =
                value - out.diagnostics.upper_bound;
            value = out.diagnostics.upper_bound;
        }

        out.mutual_information = value;
        out.conditional_entropy_x_given_y =
            std::clamp(out.entropy_x - value, 0.0L, out.entropy_x);
        out.conditional_entropy_y_given_x =
            std::clamp(out.entropy_y - value, 0.0L, out.entropy_y);
        return out;
    }

    mutual_information_result estimate() const { return result(); }
    mutual_information_result get_result() const { return result(); }
    boundary_diagnostics diagnostics() const { return result().diagnostics; }

    long double mutual_information() const { return result().mutual_information; }
    long double mi() const { return mutual_information(); }
    long double information_gain() const { return mutual_information(); }
    long double entropy_x() const { return result().entropy_x; }
    long double entropy_y() const { return result().entropy_y; }
    long double conditional_entropy_x_given_y() const {
        return result().conditional_entropy_x_given_y;
    }
    long double conditional_entropy_y_given_x() const {
        return result().conditional_entropy_y_given_x;
    }

    // State size is exactly the number of active (non-zero) joint buckets.
    std::size_t active_joint_buckets() const noexcept {
        return joint_counts_.size();
    }
    std::size_t bucket_count() const noexcept {
        return joint_counts_.size();
    }
    std::size_t size() const noexcept { return joint_counts_.size(); }
    std::size_t num_buckets() const noexcept { return joint_counts_.size(); }
    bool empty() const noexcept { return joint_counts_.empty(); }

    std::uint64_t observations() const noexcept { return observations_; }
    std::uint64_t sample_count() const noexcept { return observations_; }
    std::uint64_t total_observations() const noexcept {
        return observations_ + zero_weight_observations_;
    }
    std::uint64_t zero_weight_observations() const noexcept {
        return zero_weight_observations_;
    }

    const std::map<joint_key_type, detail::weight_sum>& joint_counts() const
        noexcept {
        return joint_counts_;
    }

    void clear() noexcept {
        joint_counts_.clear();
        total_ = detail::weight_sum{};
        observations_ = 0;
        zero_weight_observations_ = 0;
    }
    void reset() noexcept { clear(); }

private:
    std::map<joint_key_type, detail::weight_sum> joint_counts_;
    detail::weight_sum total_;
    std::uint64_t observations_ = 0;
    std::uint64_t zero_weight_observations_ = 0;
};

// ---------------------------------------------------------------------------
// Conditional mutual information: X vs Y given Z
// ---------------------------------------------------------------------------

template <class KeyX = std::uint64_t,
          class KeyY = KeyX,
          class KeyZ = KeyY,
          class Weight = long double>
class ConditionalMutualInformation {
public:
    using key_x_type = KeyX;
    using key_y_type = KeyY;
    using key_z_type = KeyZ;
    using weight_type = Weight;
    using joint_key_type = std::tuple<KeyX, KeyY, KeyZ>;
    using xz_key_type = std::pair<KeyX, KeyZ>;
    using yz_key_type = std::pair<KeyY, KeyZ>;

    bool add(const KeyX& x, const KeyY& y, const KeyZ& z,
             Weight weight = Weight{1}) {
        const long double value = detail::checked_weight(weight);
        if (!(value > 0.0L)) {
            ++zero_weight_observations_;
            return false;
        }
        detail::weight_sum delta;
        if constexpr (std::is_integral_v<Weight>) {
            delta = detail::weight_sum::from_uint64(
                static_cast<std::uint64_t>(weight));
        } else {
            delta = detail::weight_sum::from_long_double(value);
        }
        auto [it, inserted] =
            joint_counts_.try_emplace(joint_key_type{x, y, z});
        (void)inserted;
        it->second.add(delta);
        total_.add(delta);
        ++observations_;
        return true;
    }

    bool update(const KeyX& x, const KeyY& y, const KeyZ& z,
                Weight weight = Weight{1}) {
        return add(x, y, z, weight);
    }

    bool observe(const KeyX& x, const KeyY& y, const KeyZ& z,
                 Weight weight = Weight{1}) {
        return add(x, y, z, weight);
    }

    bool add_sample(const KeyX& x, const KeyY& y, const KeyZ& z,
                    Weight weight = Weight{1}) {
        return add(x, y, z, weight);
    }

    bool add_event(const KeyX& x, const KeyY& y, const KeyZ& z,
                   Weight weight = Weight{1}) {
        return add(x, y, z, weight);
    }

    void merge(const ConditionalMutualInformation& other) {
        if (this == &other) {
            const ConditionalMutualInformation copy(other);
            merge(copy);
            return;
        }
        total_.add(other.total_);
        observations_ += other.observations_;
        zero_weight_observations_ += other.zero_weight_observations_;
        for (const auto& entry : other.joint_counts_) {
            auto [it, inserted] =
                joint_counts_.try_emplace(entry.first);
            (void)inserted;
            it->second.add(entry.second);
        }
    }

    void combine(const ConditionalMutualInformation& other) {
        merge(other);
    }
    void merge_from(const ConditionalMutualInformation& other) {
        merge(other);
    }

    ConditionalMutualInformation& operator+=(
        const ConditionalMutualInformation& other) {
        merge(other);
        return *this;
    }

    friend ConditionalMutualInformation operator+(
        ConditionalMutualInformation lhs,
        const ConditionalMutualInformation& rhs) {
        lhs.merge(rhs);
        return lhs;
    }

    conditional_mutual_information_result result() const {
        conditional_mutual_information_result out;
        out.diagnostics.observations = observations_;
        out.diagnostics.zero_weight_observations =
            zero_weight_observations_;
        out.diagnostics.active_joint_buckets = joint_counts_.size();

        if (joint_counts_.empty() || total_.zero()) {
            out.diagnostics.empty = true;
            out.diagnostics.total_weight_zero = true;
            out.diagnostics.exactly_independent = true;
            return out;
        }

        std::map<xz_key_type, detail::weight_sum> marginal_xz;
        std::map<yz_key_type, detail::weight_sum> marginal_yz;
        std::map<KeyZ, detail::weight_sum> marginal_z;
        for (const auto& entry : joint_counts_) {
            const auto& [x, y, z] = entry.first;
            marginal_xz[xz_key_type{x, z}].add(entry.second);
            marginal_yz[yz_key_type{y, z}].add(entry.second);
            marginal_z[z].add(entry.second);
        }

        out.entropy_z = detail::entropy_from_marginal(marginal_z, total_);
        out.conditional_entropy_x_given_z =
            detail::conditional_entropy_from_joint(
                marginal_xz, total_, marginal_z,
                [](const xz_key_type& key) { return key.second; });
        out.conditional_entropy_y_given_z =
            detail::conditional_entropy_from_joint(
                marginal_yz, total_, marginal_z,
                [](const yz_key_type& key) { return key.second; });

        bool factorized = true;
        std::vector<long double> terms;
        terms.reserve(joint_counts_.size());
        for (const auto& entry : joint_counts_) {
            const auto& [x, y, z] = entry.first;
            const detail::weight_sum& joint_count = entry.second;
            if (joint_count.zero()) {
                continue;
            }
            const detail::weight_sum& xz_count =
                marginal_xz.find(xz_key_type{x, z})->second;
            const detail::weight_sum& yz_count =
                marginal_yz.find(yz_key_type{y, z})->second;
            const detail::weight_sum& z_count =
                marginal_z.find(z)->second;
            const long double log_ratio_value = detail::log_product_ratio(
                joint_count, z_count, xz_count, yz_count);
            if (factorized &&
                !detail::products_equal(joint_count, z_count, xz_count,
                                        yz_count)) {
                factorized = false;
            }
            const long double p = detail::ratio(joint_count, total_);
            if (p > 0.0L) {
                terms.push_back(p * log_ratio_value * detail::inv_ln2());
            }
        }

        const long double raw = detail::deterministic_sum(terms);
        out.diagnostics.empty = false;
        out.diagnostics.total_weight_zero = false;
        out.diagnostics.active_x_values = marginal_xz.size();
        out.diagnostics.active_y_values = marginal_yz.size();
        out.diagnostics.exactly_independent = factorized;
        out.diagnostics.unclamped_value = raw;
        out.diagnostics.lower_bound = 0.0L;
        out.diagnostics.upper_bound =
            std::min(out.conditional_entropy_x_given_z,
                     out.conditional_entropy_y_given_z);

        long double value = factorized ? 0.0L : raw;
        if (value < 0.0L) {
            out.diagnostics.lower_bound_clamped = true;
            out.diagnostics.lower_clamp_amount = -value;
            value = 0.0L;
        }
        if (value > out.diagnostics.upper_bound) {
            out.diagnostics.upper_bound_clamped = true;
            out.diagnostics.upper_clamp_amount =
                value - out.diagnostics.upper_bound;
            value = out.diagnostics.upper_bound;
        }
        out.conditional_mutual_information = value;
        return out;
    }

    conditional_mutual_information_result estimate() const { return result(); }
    conditional_mutual_information_result get_result() const {
        return result();
    }
    boundary_diagnostics diagnostics() const { return result().diagnostics; }

    long double conditional_mutual_information() const {
        return result().conditional_mutual_information;
    }
    long double cmi() const { return conditional_mutual_information(); }
    long double information_gain() const {
        return conditional_mutual_information();
    }
    long double entropy_z() const { return result().entropy_z; }
    long double conditional_entropy_x_given_z() const {
        return result().conditional_entropy_x_given_z;
    }
    long double conditional_entropy_y_given_z() const {
        return result().conditional_entropy_y_given_z;
    }

    std::size_t active_joint_buckets() const noexcept {
        return joint_counts_.size();
    }
    std::size_t bucket_count() const noexcept {
        return joint_counts_.size();
    }
    std::size_t size() const noexcept { return joint_counts_.size(); }
    std::size_t num_buckets() const noexcept { return joint_counts_.size(); }
    bool empty() const noexcept { return joint_counts_.empty(); }

    std::uint64_t observations() const noexcept { return observations_; }
    std::uint64_t sample_count() const noexcept { return observations_; }
    std::uint64_t total_observations() const noexcept {
        return observations_ + zero_weight_observations_;
    }
    std::uint64_t zero_weight_observations() const noexcept {
        return zero_weight_observations_;
    }

    const std::map<joint_key_type, detail::weight_sum>& joint_counts() const
        noexcept {
        return joint_counts_;
    }

    void clear() noexcept {
        joint_counts_.clear();
        total_ = detail::weight_sum{};
        observations_ = 0;
        zero_weight_observations_ = 0;
    }
    void reset() noexcept { clear(); }

private:
    std::map<joint_key_type, detail::weight_sum> joint_counts_;
    detail::weight_sum total_;
    std::uint64_t observations_ = 0;
    std::uint64_t zero_weight_observations_ = 0;
};

// Friendly aliases used by feature-selection pipelines.
template <class KeyX = std::uint64_t,
          class KeyY = KeyX,
          class Weight = long double>
using MutualInformationAccumulator =
    MutualInformation<KeyX, KeyY, Weight>;

template <class KeyX = std::uint64_t,
          class KeyY = KeyX,
          class Weight = long double>
using MutualInformationStatistics =
    MutualInformation<KeyX, KeyY, Weight>;

template <class KeyX = std::uint64_t,
          class KeyY = KeyX,
          class Weight = long double>
using DiscreteMutualInformation =
    MutualInformation<KeyX, KeyY, Weight>;

template <class KeyX = std::uint64_t,
          class KeyY = KeyX,
          class KeyZ = KeyY,
          class Weight = long double>
using ConditionalMutualInformationAccumulator =
    ConditionalMutualInformation<KeyX, KeyY, KeyZ, Weight>;

template <class KeyX = std::uint64_t,
          class KeyY = KeyX,
          class KeyZ = KeyY,
          class Weight = long double>
using ConditionalMutualInformationStatistics =
    ConditionalMutualInformation<KeyX, KeyY, KeyZ, Weight>;

template <class KeyX = std::uint64_t,
          class KeyY = KeyX,
          class KeyZ = KeyY,
          class Weight = long double>
using DiscreteConditionalMutualInformation =
    ConditionalMutualInformation<KeyX, KeyY, KeyZ, Weight>;

template <class KeyX = std::uint64_t,
          class KeyY = KeyX,
          class Weight = long double>
using MutualInformationEstimator =
    MutualInformation<KeyX, KeyY, Weight>;

template <class KeyX = std::uint64_t,
          class KeyY = KeyX,
          class KeyZ = KeyY,
          class Weight = long double>
using ConditionalMutualInformationEstimator =
    ConditionalMutualInformation<KeyX, KeyY, KeyZ, Weight>;

template <class KeyX = std::uint64_t,
          class KeyY = KeyX,
          class Weight = long double>
using SparseMutualInformation =
    MutualInformation<KeyX, KeyY, Weight>;

using mutual_information_estimate = mutual_information_result;
using conditional_mutual_information_estimate =
    conditional_mutual_information_result;
using information_diagnostics = boundary_diagnostics;
using MutualInformationResult = mutual_information_result;
using ConditionalMutualInformationResult =
    conditional_mutual_information_result;
using MiResult = mutual_information_result;
using CmiResult = conditional_mutual_information_result;
using MIResult = mutual_information_result;
using CMIResult = conditional_mutual_information_result;
using Diagnostics = boundary_diagnostics;

using StreamingMutualInformation = MutualInformation<>;
using StreamingConditionalMutualInformation =
    ConditionalMutualInformation<>;
using MiStats = MutualInformation<>;
using CmiStats = ConditionalMutualInformation<>;
using StreamMiStats = MutualInformation<>;
using StreamCmiStats = ConditionalMutualInformation<>;

}  // namespace streaming_mi

namespace mi = streaming_mi;

#endif  // STREAMING_MI_STREAMING_MI_HPP
