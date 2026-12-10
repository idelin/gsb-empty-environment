#ifndef TRAFFIC_FREQUENCY_HPP
#define TRAFFIC_FREQUENCY_HPP

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>

namespace traffic_audit {

/**
 * Exact non-negative sum of finite positive binary64 values.
 *
 * Every finite double is an integer multiple of 2^-1126 after its 53-bit
 * significand is expanded.  A fixed superaccumulator therefore makes addition
 * commutative and associative without allocating memory per sample.  The
 * 40-limb accumulator is much wider than the exponent range of a single
 * binary64 and also leaves room for very large event counts.
 */
class ExactWeightSum {
public:
    static constexpr std::size_t limb_count = 40;
    static constexpr int base_exponent = -1126;

    [[nodiscard]] bool is_zero() const noexcept {
        for (const std::uint64_t limb : limbs_) {
            if (limb != 0) {
                return false;
            }
        }
        return true;
    }

    /**
     * Adds one finite positive double exactly.
     *
     * Returns false if the fixed accumulator would overflow.  The caller must
     * discard an accumulator for which this returns false.
     */
    [[nodiscard]] bool add_double(double value) noexcept {
        if (!(value > 0.0) || !std::isfinite(value)) {
            return false;
        }
        int exponent = 0;
        const double fraction = std::frexp(value, &exponent);
        const std::size_t shift =
            static_cast<std::size_t>(exponent - 53 - base_exponent);
        const std::uint64_t significand =
            static_cast<std::uint64_t>(std::ldexp(fraction, 53));
        return add_shifted(significand, shift);
    }

    [[nodiscard]] bool add(const ExactWeightSum& other) noexcept {
        for (std::size_t i = 0; i < limb_count; ++i) {
            if (!add_word(i, other.limbs_[i])) {
                return false;
            }
        }
        return true;
    }

    /**
     * Requires lhs >= rhs.  Returns lhs - rhs exactly.
     */
    [[nodiscard]] static ExactWeightSum difference(
        const ExactWeightSum& lhs,
        const ExactWeightSum& rhs) noexcept {
        ExactWeightSum result;
        std::uint64_t borrow = 0;
        for (std::size_t i = 0; i < limb_count; ++i) {
            const std::uint64_t subtrahend = rhs.limbs_[i];
            const std::uint64_t first = lhs.limbs_[i] - subtrahend;
            const std::uint64_t first_borrow =
                lhs.limbs_[i] < subtrahend ? 1U : 0U;
            const std::uint64_t second = first - borrow;
            const std::uint64_t second_borrow = first < borrow ? 1U : 0U;
            result.limbs_[i] = second;
            borrow = first_borrow | second_borrow;
        }
        return result;
    }

    [[nodiscard]] long double to_long_double() const noexcept {
        const TopWord top = top_word();
        if (top.word == 0) {
            return 0.0L;
        }
        return std::ldexp(
            static_cast<long double>(top.word),
            static_cast<int>(top.shift) + base_exponent);
    }

    struct ScaledValue {
        // value == std::ldexp(significand, exponent)
        double significand = 0.0;
        int exponent = 0;
    };

    [[nodiscard]] ScaledValue scaled_value() const noexcept {
        const int length = bit_length();
        if (length == 0) {
            return {};
        }

        if (length <= 53) {
            const std::uint64_t word = limbs_[0];
            return {
                std::ldexp(static_cast<double>(word), -length),
                length + base_exponent
            };
        }

        const std::size_t shift = static_cast<std::size_t>(length - 53);
        const std::uint64_t word = extract_top_bits(shift, 53);
        return {
            std::ldexp(static_cast<double>(word), -53),
            length + base_exponent
        };
    }

    /**
     * Returns numerator / denominator without first converting either sum to
     * a possibly overflowing floating-point value.
     */
    [[nodiscard]] static long double ratio(
        const ExactWeightSum& numerator,
        const ExactWeightSum& denominator) noexcept {
        if (denominator.is_zero() || numerator.is_zero()) {
            return 0.0L;
        }
        if (numerator == denominator) {
            return 1.0L;
        }

        const TopWord n = numerator.top_word();
        const TopWord d = denominator.top_word();
        long double value =
            static_cast<long double>(n.word) /
            static_cast<long double>(d.word);
        value = std::ldexp(
            value, static_cast<int>(n.shift) - static_cast<int>(d.shift));

        // Truncating the low bits of the two integers can round a ratio just
        // below one to one.  A probability cannot exceed one.
        if (value > 1.0L) {
            return 1.0L;
        }
        return value < 0.0L ? 0.0L : value;
    }

    [[nodiscard]] friend bool operator==(
        const ExactWeightSum& lhs, const ExactWeightSum& rhs) noexcept {
        return lhs.limbs_ == rhs.limbs_;
    }

    [[nodiscard]] friend bool operator<(
        const ExactWeightSum& lhs, const ExactWeightSum& rhs) noexcept {
        for (std::size_t i = limb_count; i > 0; --i) {
            if (lhs.limbs_[i - 1] != rhs.limbs_[i - 1]) {
                return lhs.limbs_[i - 1] < rhs.limbs_[i - 1];
            }
        }
        return false;
    }

private:
    struct TopWord {
        std::uint64_t word = 0;
        std::size_t shift = 0;
    };

    [[nodiscard]] bool add_word(
        std::size_t index, std::uint64_t word) noexcept {
        while (word != 0) {
            if (index >= limb_count) {
                return false;
            }
            const std::uint64_t old = limbs_[index];
            limbs_[index] += word;
            word = limbs_[index] < old ? 1U : 0U;
            ++index;
        }
        return true;
    }

    [[nodiscard]] bool add_shifted(
        std::uint64_t word, std::size_t shift) noexcept {
        const std::size_t index = shift / 64;
        const unsigned offset = static_cast<unsigned>(shift % 64);
        const std::uint64_t low = word << offset;
        const std::uint64_t high =
            offset == 0 ? 0U : word >> (64U - offset);

        if (!add_word(index, low)) {
            return false;
        }
        if (high != 0 && !add_word(index + 1, high)) {
            return false;
        }
        return true;
    }

    [[nodiscard]] int bit_length() const noexcept {
        for (std::size_t i = limb_count; i > 0; --i) {
            const std::uint64_t limb = limbs_[i - 1];
            if (limb != 0) {
                const std::size_t significant_bits =
                    64U -
                    static_cast<std::size_t>(std::countl_zero(limb));
                return static_cast<int>(
                    (i - 1) * 64U + significant_bits);
            }
        }
        return 0;
    }

    [[nodiscard]] TopWord top_word() const noexcept {
        const int length = bit_length();
        if (length == 0) {
            return {};
        }
        if (length <= 64) {
            return {limbs_[0], 0};
        }

        const std::size_t shift = static_cast<std::size_t>(length - 64);
        return {extract_top_bits(shift, 64), shift};
    }

    [[nodiscard]] std::uint64_t extract_top_bits(
        std::size_t shift, std::size_t count) const noexcept {
        const std::size_t index = shift / 64;
        const unsigned offset = static_cast<unsigned>(shift % 64);
        std::uint64_t result = limbs_[index] >> offset;

        const std::size_t available = 64 - offset;
        if (count > available) {
            result |= limbs_[index + 1] << available;
        }
        return result;
    }

    std::array<std::uint64_t, limb_count> limbs_{};
};

struct FrequencyMetrics {
    std::size_t distinct_keys = 0;

    /**
     * Total weight.  scaled_total carries the same value as a binary64
     * significand/exponent pair, so it remains representable even when the
     * exact total is outside binary64's finite range.
     */
    long double total_weight = 0.0L;
    ExactWeightSum::ScaledValue scaled_total{};

    // Natural logarithm entropy: -sum(p_i * ln(p_i)).
    long double entropy = 0.0L;
    long double entropy_bits = 0.0L;

    // Simpson dominance D = sum(p_i^2), and Gini-Simpson 1 - D.
    long double simpson_dominance = 0.0L;
    long double gini_simpson_diversity = 0.0L;

    // Share of the single heaviest key: max(p_i).
    long double head_share = 0.0L;

    [[nodiscard]] bool is_finite() const noexcept {
        return std::isfinite(entropy) &&
               std::isfinite(entropy_bits) &&
               std::isfinite(simpson_dominance) &&
               std::isfinite(gini_simpson_diversity) &&
               std::isfinite(head_share);
    }

    [[nodiscard]] bool in_probability_range() const noexcept {
        return simpson_dominance >= 0.0L &&
               simpson_dominance <= 1.0L &&
               gini_simpson_diversity >= 0.0L &&
               gini_simpson_diversity <= 1.0L &&
               head_share >= 0.0L &&
               head_share <= 1.0L;
    }
};

/**
 * Mergeable exact weighted frequency table with a hard memory bound.
 *
 * The table never stores individual samples.  Memory is bounded by
 * max_distinct_keys * (fixed accumulator + at most max_key_bytes of key data).
 * If a new key would exceed either bound, add()/merge() returns false and
 * leaves the table unchanged.
 */
class WeightedFrequencyStats {
public:
    static constexpr std::size_t default_max_distinct_keys = 65536;
    static constexpr std::size_t default_max_key_bytes = 1024;

    explicit WeightedFrequencyStats(
        std::size_t max_distinct_keys = default_max_distinct_keys,
        std::size_t max_key_bytes = default_max_key_bytes)
        : max_distinct_keys_(max_distinct_keys),
          max_key_bytes_(max_key_bytes) {
        if (max_distinct_keys_ == 0) {
            throw std::invalid_argument(
                "max_distinct_keys must be greater than zero");
        }
    }

    /**
     * Adds one positive finite weight.
     *
     * Returns false when the key is new and the configured key capacity would
     * be exceeded.  Invalid weights and overlong keys throw.
     */
    [[nodiscard]] bool add(std::string_view key, double weight) {
        validate_weight(weight);
        validate_key_size(key);

        const auto position = entries_.find(key);
        if (position == entries_.end()) {
            if (entries_.size() >= max_distinct_keys_) {
                return false;
            }

            ExactWeightSum sum;
            if (!sum.add_double(weight)) {
                throw std::overflow_error("exact weight accumulator overflow");
            }
            ExactWeightSum next_total = total_;
            if (!next_total.add_double(weight)) {
                throw std::overflow_error("exact total accumulator overflow");
            }

            entries_.emplace(std::string(key), sum);
            total_ = next_total;
            return true;
        }

        ExactWeightSum next_sum = position->second;
        if (!next_sum.add_double(weight)) {
            throw std::overflow_error("exact weight accumulator overflow");
        }
        ExactWeightSum next_total = total_;
        if (!next_total.add_double(weight)) {
            throw std::overflow_error("exact total accumulator overflow");
        }

        position->second = next_sum;
        total_ = next_total;
        return true;
    }

    /**
     * Merges another summary exactly.
     *
     * Returns false without modifying this table when the combined distinct
     * key count would exceed this table's capacity.
     */
    [[nodiscard]] bool merge(const WeightedFrequencyStats& other) {
        std::size_t additional_keys = 0;
        for (const auto& [key, unused] : other.entries_) {
            (void)unused;
            if (entries_.find(key) == entries_.end()) {
                ++additional_keys;
            }
        }
        if (additional_keys > max_distinct_keys_ - entries_.size()) {
            return false;
        }

        for (const auto& [key, sum] : other.entries_) {
            const auto position = entries_.find(key);
            if (position == entries_.end()) {
                entries_.emplace(key, sum);
            } else {
                ExactWeightSum next_sum = position->second;
                if (!next_sum.add(sum)) {
                    throw std::overflow_error(
                        "exact weight accumulator overflow");
                }
                position->second = next_sum;
            }
        }

        ExactWeightSum next_total = total_;
        if (!next_total.add(other.total_)) {
            throw std::overflow_error("exact total accumulator overflow");
        }
        total_ = next_total;
        return true;
    }

    [[nodiscard]] FrequencyMetrics metrics() const {
        FrequencyMetrics result;
        result.distinct_keys = entries_.size();
        result.total_weight = total_.to_long_double();
        result.scaled_total = total_.scaled_value();

        if (entries_.empty() || total_.is_zero()) {
            return result;
        }

        if (entries_.size() == 1) {
            result.simpson_dominance = 1.0L;
            result.gini_simpson_diversity = 0.0L;
            result.head_share = 1.0L;
            return result;
        }

        const ExactWeightSum* heaviest = &entries_.begin()->second;
        long double entropy = 0.0L;
        long double entropy_compensation = 0.0L;
        long double diversity = 0.0L;
        long double diversity_compensation = 0.0L;

        for (const auto& [key, sum] : entries_) {
            (void)key;
            if (*heaviest < sum) {
                heaviest = &sum;
            }

            long double probability = ExactWeightSum::ratio(sum, total_);
            if (probability > 1.0L) {
                probability = 1.0L;
            } else if (probability < 0.0L) {
                probability = 0.0L;
            }

            if (probability > 0.0L && probability < 1.0L) {
                const long double term =
                    -probability * std::log(probability);
                const long double adjusted =
                    term - entropy_compensation;
                const long double next = entropy + adjusted;
                entropy_compensation =
                    (next - entropy) - adjusted;
                entropy = next;
            }

            // p_i(1-p_i) is algebraically the pair-share contribution to
            // 1-sum(p_i^2).  The complement is formed from exact integer
            // weights, so a heaviest key at 1-1e-100 does not force the tiny
            // diversity term through a cancelling 1-sum(p_i^2) subtraction.
            const long double complement =
                ExactWeightSum::ratio(
                    ExactWeightSum::difference(total_, sum), total_);
            const long double term = probability * complement;
            const long double adjusted = term - diversity_compensation;
            const long double next = diversity + adjusted;
            diversity_compensation =
                (next - diversity) - adjusted;
            diversity = next;
        }

        if (diversity > 1.0L) {
            diversity = 1.0L;
        } else if (diversity < 0.0L) {
            diversity = 0.0L;
        }

        const long double max_entropy =
            std::log(static_cast<long double>(entries_.size()));
        if (entropy < 0.0L) {
            entropy = 0.0L;
        } else if (entropy > max_entropy) {
            entropy = max_entropy;
        }

        result.entropy = entropy;
        result.entropy_bits =
            entropy / std::log(static_cast<long double>(2));
        result.gini_simpson_diversity = diversity;
        result.simpson_dominance = 1.0L - diversity;
        result.head_share =
            ExactWeightSum::ratio(*heaviest, total_);
        return result;
    }

    [[nodiscard]] std::size_t size() const noexcept {
        return entries_.size();
    }

    [[nodiscard]] bool empty() const noexcept {
        return entries_.empty();
    }

    [[nodiscard]] std::size_t max_distinct_keys() const noexcept {
        return max_distinct_keys_;
    }

    [[nodiscard]] std::size_t max_key_bytes() const noexcept {
        return max_key_bytes_;
    }

    void clear() noexcept {
        entries_.clear();
        total_ = ExactWeightSum{};
    }

private:
    static void validate_weight(double weight) {
        if (!(weight > 0.0) || !std::isfinite(weight)) {
            throw std::invalid_argument(
                "weight must be finite and strictly positive");
        }
    }

    void validate_key_size(std::string_view key) const {
        if (key.size() > max_key_bytes_) {
            throw std::length_error("key exceeds max_key_bytes");
        }
    }

    std::size_t max_distinct_keys_;
    std::size_t max_key_bytes_;
    std::map<std::string, ExactWeightSum, std::less<>> entries_;
    ExactWeightSum total_;
};

}  // namespace traffic_audit

#endif  // TRAFFIC_FREQUENCY_HPP
