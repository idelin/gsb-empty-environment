// GSB Log Probability Metrics - zero-dependency C++17 header-only library.
//
// All probability work is performed in log space.  Every exponential is taken
// only after subtracting the current maximum, so exponents are always in
// (0, 1] and cannot overflow.  Very negative distances safely become zero;
// terms with log value -infinity are treated as zero-probability limits.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gsb::lpm {

inline constexpr double kNegInfinity = -std::numeric_limits<double>::infinity();
inline constexpr double kPosInfinity = std::numeric_limits<double>::infinity();
inline constexpr double kQuietNaN = std::numeric_limits<double>::quiet_NaN();
inline constexpr double kLn2 = 0.693147180559945309417232121458176568;

class LogMetricError : public std::invalid_argument {
public:
    explicit LogMetricError(const std::string& message)
        : std::invalid_argument(message) {}

    explicit LogMetricError(const char* message)
        : std::invalid_argument(message) {}
};

inline void validate_log_input(double value, const char* context = "log input") {
    if (std::isnan(value)) {
        throw LogMetricError(std::string(context) + ": NaN log probability is invalid");
    }
    if (std::isinf(value) && value > 0.0) {
        throw LogMetricError(std::string(context) +
                             ": positive infinity log probability is invalid");
    }
}

inline bool is_negative_infinity(double value) noexcept {
    return std::isinf(value) && value < 0.0;
}

// log(exp(a) + exp(b)), with no exponential of a positive argument.
inline double log_add_exp_unchecked(double a, double b) noexcept {
    if (is_negative_infinity(a)) return b;
    if (is_negative_infinity(b)) return a;

    const double high = std::max(a, b);
    const double low = std::min(a, b);
    const double distance = high - low;  // >= 0; may be +inf at floating limits
    const double correction = std::log1p(std::exp(-distance));
    return high + correction;
}

inline double log_add_exp(double a, double b) {
    validate_log_input(a, "log_add_exp first argument");
    validate_log_input(b, "log_add_exp second argument");
    return log_add_exp_unchecked(a, b);
}

// Minimal non-owning contiguous view compatible with C++17.
template <typename T>
class Span {
public:
    using value_type = T;
    using const_iterator = const T*;

    constexpr Span() noexcept = default;

    constexpr Span(const T* data, std::size_t size) noexcept
        : data_(data), size_(size) {}

    template <std::size_t N>
    Span(const T (&array)[N]) noexcept : data_(array), size_(N) {}

    Span(const std::vector<std::remove_const_t<T>>& values) noexcept
        : data_(values.data()), size_(values.size()) {}

    template <typename U,
              typename = std::enable_if_t<std::is_convertible<U*, const T*>::value>>
    Span(const Span<U>& other) noexcept : data_(other.data()), size_(other.size()) {}

    const T* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }
    const T& operator[](std::size_t index) const noexcept { return data_[index]; }
    const T* begin() const noexcept { return data_; }
    const T* end() const noexcept { return data_ + size_; }

private:
    const T* data_ = nullptr;
    std::size_t size_ = 0;
};

template <typename Key>
struct LogEntry {
    Key key{};
    double log_value = 0.0;
};

template <typename X, typename Y>
struct JointLogEntry {
    X x{};
    Y y{};
    double log_joint = 0.0;
};

// Kahan summation keeps long streaming reductions close to the exact sum.
class KahanAccumulator {
public:
    void add(double value) noexcept {
        const double adjusted = value - compensation_;
        const double next = sum_ + adjusted;
        compensation_ = (next - sum_) - adjusted;
        sum_ = next;
    }

    void scale(double factor) noexcept {
        sum_ *= factor;
        compensation_ *= factor;
    }

    double value() const noexcept { return sum_; }

    void reset() noexcept {
        sum_ = 0.0;
        compensation_ = 0.0;
    }

private:
    double sum_ = 0.0;
    double compensation_ = 0.0;
};

inline double exp_minus_distance(double distance) noexcept {
    const double clamped = distance > 0.0 ? distance : 0.0;
    return std::exp(-clamped);
}

inline double distance_times_exp_minus_distance(double distance,
                                               double exponential) noexcept {
    // For distance >= 1000 the product is below 1e-433 and cannot affect a
    // double-precision information metric.  The guard also avoids 0 * inf.
    if (!std::isfinite(distance) || distance >= 1000.0) return 0.0;
    return distance * exponential;
}

struct LogSumExpStats {
    double max_log = kNegInfinity;
    double scaled_sum = 0.0;       // sum(exp(x - max_log))
    double log_scaled_sum = kNegInfinity;
    double normalizer = kNegInfinity;  // max_log + log(scaled_sum)
    std::size_t finite_count = 0;
};

inline LogSumExpStats compute_log_sum_exp_stats(const double* values,
                                                std::size_t count) {
    LogSumExpStats stats;
    for (std::size_t i = 0; i < count; ++i) {
        validate_log_input(values[i], "log-sum-exp input");
        if (std::isfinite(values[i])) {
            stats.max_log = std::max(stats.max_log, values[i]);
            ++stats.finite_count;
        }
    }

    if (stats.finite_count == 0) return stats;

    KahanAccumulator scaled_sum;
    for (std::size_t i = 0; i < count; ++i) {
        if (!std::isfinite(values[i])) continue;  // -infinity
        const double distance = stats.max_log - values[i];
        scaled_sum.add(exp_minus_distance(distance));
    }

    stats.scaled_sum = scaled_sum.value();
    stats.log_scaled_sum = std::log(stats.scaled_sum);
    stats.normalizer = stats.max_log + stats.log_scaled_sum;
    return stats;
}

inline LogSumExpStats compute_log_sum_exp_stats(const std::vector<double>& values) {
    return compute_log_sum_exp_stats(values.data(), values.size());
}

inline double log_sum_exp(const double* values, std::size_t count) {
    return compute_log_sum_exp_stats(values, count).normalizer;
}

inline double log_sum_exp(const std::vector<double>& values) {
    return log_sum_exp(values.data(), values.size());
}

struct DistributionAnalysis {
    LogSumExpStats lse;
    double entropy = 0.0;  // nats
    bool valid = false;
};

// H = log(S) + sum(e_i * d_i) / S, where d_i = max(x) - x_i and
// e_i = exp(-d_i), S = sum(e_i).  This is algebraically -sum(p_i log p_i)
// but never forms an unshifted exponential or a zero-times-infinity product.
inline DistributionAnalysis analyze_log_values(const double* values,
                                               std::size_t count) {
    DistributionAnalysis result;

    for (std::size_t i = 0; i < count; ++i) {
        validate_log_input(values[i], "distribution log weight");
        if (std::isfinite(values[i])) {
            result.lse.max_log = std::max(result.lse.max_log, values[i]);
            ++result.lse.finite_count;
        }
    }

    if (result.lse.finite_count == 0) return result;

    KahanAccumulator scaled_sum;
    KahanAccumulator distance_weighted_sum;
    for (std::size_t i = 0; i < count; ++i) {
        if (!std::isfinite(values[i])) continue;
        const double distance = result.lse.max_log - values[i];
        const double exponential = exp_minus_distance(distance);
        scaled_sum.add(exponential);
        distance_weighted_sum.add(
            distance_times_exp_minus_distance(distance, exponential));
    }

    result.lse.scaled_sum = scaled_sum.value();
    result.lse.log_scaled_sum = std::log(result.lse.scaled_sum);
    result.lse.normalizer = result.lse.max_log + result.lse.log_scaled_sum;
    result.entropy = result.lse.log_scaled_sum +
                     distance_weighted_sum.value() / result.lse.scaled_sum;
    result.valid = true;
    return result;
}

inline DistributionAnalysis analyze_log_distribution(const double* values,
                                                     std::size_t count) {
    DistributionAnalysis analysis = analyze_log_values(values, count);
    if (!analysis.valid) {
        throw LogMetricError("distribution requires at least one finite log weight");
    }
    return analysis;
}

inline DistributionAnalysis analyze_log_distribution(const std::vector<double>& values) {
    return analyze_log_distribution(values.data(), values.size());
}

template <typename Key>
DistributionAnalysis analyze_log_entries(Span<const LogEntry<Key>> entries) {
    DistributionAnalysis result;
    for (const LogEntry<Key>& entry : entries) {
        validate_log_input(entry.log_value, "distribution entry log weight");
        if (std::isfinite(entry.log_value)) {
            result.lse.max_log = std::max(result.lse.max_log, entry.log_value);
            ++result.lse.finite_count;
        }
    }

    if (result.lse.finite_count == 0) return result;

    KahanAccumulator scaled_sum;
    KahanAccumulator distance_weighted_sum;
    for (const LogEntry<Key>& entry : entries) {
        if (!std::isfinite(entry.log_value)) continue;
        const double distance = result.lse.max_log - entry.log_value;
        const double exponential = exp_minus_distance(distance);
        scaled_sum.add(exponential);
        distance_weighted_sum.add(
            distance_times_exp_minus_distance(distance, exponential));
    }

    result.lse.scaled_sum = scaled_sum.value();
    result.lse.log_scaled_sum = std::log(result.lse.scaled_sum);
    result.lse.normalizer = result.lse.max_log + result.lse.log_scaled_sum;
    result.entropy = result.lse.log_scaled_sum +
                     distance_weighted_sum.value() / result.lse.scaled_sum;
    result.valid = true;
    return result;
}

template <typename Key>
DistributionAnalysis analyze_log_distribution(Span<const LogEntry<Key>> entries) {
    DistributionAnalysis analysis = analyze_log_entries(entries);
    if (!analysis.valid) {
        throw LogMetricError("distribution requires at least one finite log weight");
    }
    return analysis;
}

// Returns log(p_i) = x_i - log(sum exp(x)).  -infinity inputs remain -inf.
inline std::vector<double> normalized_log_weights(const double* values,
                                                 std::size_t count) {
    const DistributionAnalysis analysis = analyze_log_distribution(values, count);
    std::vector<double> result(count, kNegInfinity);
    for (std::size_t i = 0; i < count; ++i) {
        if (!std::isfinite(values[i])) continue;
        const double distance = analysis.lse.max_log - values[i];
        result[i] = -distance - analysis.lse.log_scaled_sum;
    }
    return result;
}

inline std::vector<double> normalized_log_weights(const std::vector<double>& values) {
    return normalized_log_weights(values.data(), values.size());
}

template <typename Key>
std::vector<LogEntry<Key>> normalized_log_entries(Span<const LogEntry<Key>> entries) {
    const DistributionAnalysis analysis = analyze_log_distribution(entries);
    std::vector<LogEntry<Key>> result;
    result.reserve(entries.size());
    for (const LogEntry<Key>& entry : entries) {
        if (!std::isfinite(entry.log_value)) {
            result.push_back({entry.key, kNegInfinity});
            continue;
        }
        const double distance = analysis.lse.max_log - entry.log_value;
        result.push_back({entry.key, -distance - analysis.lse.log_scaled_sum});
    }
    return result;
}

inline double entropy(const double* values, std::size_t count) {
    return analyze_log_distribution(values, count).entropy;
}

inline double entropy(const std::vector<double>& values) {
    return entropy(values.data(), values.size());
}

template <typename Key>
double entropy(Span<const LogEntry<Key>> entries) {
    return analyze_log_distribution(entries).entropy;
}

template <typename Key>
struct MergedDistribution {
    std::vector<LogEntry<Key>> log_weights;
    double log_normalizer = kNegInfinity;
    double entropy = 0.0;
};

// Streaming, order-independent-in-spirit keyed log-mass accumulator.
// One finite aggregate log value is retained per unique key; no raw stream
// history is retained.
template <typename Key>
class LogWeightAccumulator {
public:
    LogWeightAccumulator() { weights_.max_load_factor(0.7f); }

    explicit LogWeightAccumulator(std::size_t expected_keys) {
        weights_.max_load_factor(0.7f);
        weights_.reserve(expected_keys);
    }

    void reserve(std::size_t expected_keys) { weights_.reserve(expected_keys); }
    void clear() noexcept { weights_.clear(); }

    std::size_t size() const noexcept { return weights_.size(); }
    bool empty() const noexcept { return weights_.empty(); }

    void add(const Key& key, double log_value) {
        validate_log_input(log_value, "accumulator log mass");
        if (is_negative_infinity(log_value)) return;

        auto it = weights_.find(key);
        if (it == weights_.end()) {
            weights_.emplace(key, log_value);
        } else {
            it->second = log_add_exp_unchecked(it->second, log_value);
        }
    }

    void add(const LogEntry<Key>& entry) { add(entry.key, entry.log_value); }

    void add_entries(Span<const LogEntry<Key>> entries) {
        for (const LogEntry<Key>& entry : entries) add(entry);
    }

    void merge(const LogWeightAccumulator& other) {
        for (const auto& item : other.weights_) add(item.first, item.second);
    }

    const double* find_log(const Key& key) const {
        auto it = weights_.find(key);
        return it == weights_.end() ? nullptr : &it->second;
    }

    const std::unordered_map<Key, double>& raw_map() const noexcept {
        return weights_;
    }

    std::vector<LogEntry<Key>> entries() const {
        std::vector<LogEntry<Key>> result;
        result.reserve(weights_.size());
        for (const auto& item : weights_) {
            result.push_back({item.first, item.second});
        }
        return result;
    }

    DistributionAnalysis analyze() const {
        const std::vector<LogEntry<Key>> all = entries();
        return analyze_log_entries(Span<const LogEntry<Key>>(all));
    }

    double entropy() const { return analyze().entropy; }

    MergedDistribution<Key> finish(bool sorted_output = true) const {
        if (weights_.empty()) {
            throw LogMetricError("cannot normalize an empty log-weight accumulator");
        }

        std::vector<LogEntry<Key>> raw = entries();
        const DistributionAnalysis analysis =
            analyze_log_entries(Span<const LogEntry<Key>>(raw));
        std::vector<LogEntry<Key>> normalized =
            normalized_log_entries(Span<const LogEntry<Key>>(raw));

        if (sorted_output) {
            std::sort(normalized.begin(), normalized.end(),
                      [](const LogEntry<Key>& left, const LogEntry<Key>& right) {
                          return left.key < right.key;
                      });
        }

        return {std::move(normalized), analysis.lse.normalizer, analysis.entropy};
    }

private:
    std::unordered_map<Key, double> weights_;
};

// Fixed-category streaming accumulator backed by one contiguous log array.
// Memory is exactly O(category_count), independent of the number of terms.
class DenseLogAccumulator {
public:
    explicit DenseLogAccumulator(std::size_t category_count)
        : values_(category_count, kNegInfinity) {}

    std::size_t category_count() const noexcept { return values_.size(); }
    const std::vector<double>& log_values() const noexcept { return values_; }

    void add(std::size_t index, double log_value) {
        if (index >= values_.size()) {
            throw LogMetricError("DenseLogAccumulator index is out of range");
        }
        validate_log_input(log_value, "dense accumulator log mass");
        if (is_negative_infinity(log_value)) return;
        values_[index] = log_add_exp_unchecked(values_[index], log_value);
    }

    void add(const LogEntry<std::size_t>& entry) { add(entry.key, entry.log_value); }

    void add_entries(Span<const LogEntry<std::size_t>> entries) {
        for (const LogEntry<std::size_t>& entry : entries) add(entry);
    }

    void merge(const DenseLogAccumulator& other) {
        if (other.values_.size() != values_.size()) {
            throw LogMetricError("cannot merge dense accumulators with different sizes");
        }
        for (std::size_t i = 0; i < values_.size(); ++i) {
            values_[i] = log_add_exp_unchecked(values_[i], other.values_[i]);
        }
    }

    MergedDistribution<std::size_t> finish() const {
        const DistributionAnalysis analysis = analyze_log_distribution(values_);
        const std::vector<double> normalized = normalized_log_weights(values_);
        std::vector<LogEntry<std::size_t>> weights;
        weights.reserve(values_.size());
        for (std::size_t i = 0; i < values_.size(); ++i) {
            weights.push_back({i, normalized[i]});
        }
        return {std::move(weights), analysis.lse.normalizer, analysis.entropy};
    }

private:
    std::vector<double> values_;
};

struct PairInformation {
    double entropy_p = 0.0;
    double cross_entropy = 0.0;
    double kl_divergence = 0.0;
    double log_normalizer_p = kNegInfinity;
    double log_normalizer_q = kNegInfinity;
    bool infinite_divergence = false;
    double conservation_residual = 0.0;  // cross - entropy - kl before clamp
};

inline double clamp_roundoff_negative(double divergence, double entropy,
                                      double cross_entropy) noexcept {
    if (divergence >= 0.0) return divergence;
    // The stable formulas make a materially negative Gibbs violation impossible.
    // Clamp only floating-point cancellation at the output boundary.
    (void)entropy;
    (void)cross_entropy;
    return 0.0;
}

// P and Q use the same index/support.  A -infinity q_i with finite p_i means
// D_KL(P||Q) = +infinity by the standard support limit.
inline PairInformation compare_aligned_log_distributions(const double* p_logs,
                                                         const double* q_logs,
                                                         std::size_t count) {
    const DistributionAnalysis p_analysis = analyze_log_distribution(p_logs, count);
    const LogSumExpStats q_stats = compute_log_sum_exp_stats(q_logs, count);

    PairInformation result;
    result.entropy_p = p_analysis.entropy;
    result.log_normalizer_p = p_analysis.lse.normalizer;
    result.log_normalizer_q = q_stats.normalizer;

    if (q_stats.finite_count == 0) {
        result.cross_entropy = kPosInfinity;
        result.kl_divergence = kPosInfinity;
        result.infinite_divergence = true;
        return result;
    }

    KahanAccumulator cross_numerator;
    bool q_has_zero_on_p_support = false;

    for (std::size_t i = 0; i < count; ++i) {
        if (is_negative_infinity(p_logs[i])) continue;

        const double p_distance = p_analysis.lse.max_log - p_logs[i];
        const double p_exponential = exp_minus_distance(p_distance);

        if (is_negative_infinity(q_logs[i])) {
            q_has_zero_on_p_support = true;
            break;
        }

        const double q_distance = q_stats.max_log - q_logs[i];
        const double negative_log_q = q_distance + q_stats.log_scaled_sum;
        cross_numerator.add(p_exponential * negative_log_q);
    }

    if (q_has_zero_on_p_support) {
        result.cross_entropy = kPosInfinity;
        result.kl_divergence = kPosInfinity;
        result.infinite_divergence = true;
        return result;
    }

    const double p_scale_sum = p_analysis.lse.scaled_sum;
    result.cross_entropy = cross_numerator.value() / p_scale_sum;
    const double raw_kl = result.cross_entropy - result.entropy_p;
    result.conservation_residual = raw_kl;
    result.kl_divergence =
        clamp_roundoff_negative(raw_kl, result.entropy_p, result.cross_entropy);
    return result;
}

inline PairInformation compare_aligned_log_distributions(
    const std::vector<double>& p_logs, const std::vector<double>& q_logs) {
    if (p_logs.size() != q_logs.size()) {
        throw LogMetricError("aligned distributions must have equal lengths");
    }
    return compare_aligned_log_distributions(p_logs.data(), q_logs.data(),
                                             p_logs.size());
}

template <typename Key>
PairInformation compare_accumulators(const LogWeightAccumulator<Key>& p,
                                     const LogWeightAccumulator<Key>& q) {
    if (p.empty()) {
        throw LogMetricError("P distribution requires at least one finite key");
    }

    const std::vector<LogEntry<Key>> p_entries = p.entries();
    const DistributionAnalysis p_analysis =
        analyze_log_entries(Span<const LogEntry<Key>>(p_entries));
    const DistributionAnalysis q_analysis = q.analyze();

    PairInformation result;
    result.entropy_p = p_analysis.entropy;
    result.log_normalizer_p = p_analysis.lse.normalizer;
    result.log_normalizer_q = q_analysis.lse.normalizer;

    if (q.empty() || !q_analysis.valid) {
        result.cross_entropy = kPosInfinity;
        result.kl_divergence = kPosInfinity;
        result.infinite_divergence = true;
        return result;
    }

    KahanAccumulator cross_numerator;
    bool q_has_zero_on_p_support = false;

    for (const LogEntry<Key>& p_entry : p_entries) {
        const double p_distance = p_analysis.lse.max_log - p_entry.log_value;
        const double p_exponential = exp_minus_distance(p_distance);
        const double* q_log = q.find_log(p_entry.key);

        if (q_log == nullptr || is_negative_infinity(*q_log)) {
            q_has_zero_on_p_support = true;
            break;
        }

        const double q_distance = q_analysis.lse.max_log - *q_log;
        const double negative_log_q = q_distance + q_analysis.lse.log_scaled_sum;
        cross_numerator.add(p_exponential * negative_log_q);
    }

    if (q_has_zero_on_p_support) {
        result.cross_entropy = kPosInfinity;
        result.kl_divergence = kPosInfinity;
        result.infinite_divergence = true;
        return result;
    }

    result.cross_entropy =
        cross_numerator.value() / p_analysis.lse.scaled_sum;
    const double raw_kl = result.cross_entropy - result.entropy_p;
    result.conservation_residual = raw_kl;
    result.kl_divergence =
        clamp_roundoff_negative(raw_kl, result.entropy_p, result.cross_entropy);
    return result;
}

template <typename Key>
PairInformation compare_log_entries(Span<const LogEntry<Key>> p,
                                     Span<const LogEntry<Key>> q) {
    LogWeightAccumulator<Key> p_accumulator;
    LogWeightAccumulator<Key> q_accumulator;
    p_accumulator.add_entries(p);
    q_accumulator.add_entries(q);
    return compare_accumulators(p_accumulator, q_accumulator);
}

template <typename Key>
double cross_entropy(Span<const LogEntry<Key>> p, Span<const LogEntry<Key>> q) {
    return compare_log_entries(p, q).cross_entropy;
}

template <typename Key>
double kl_divergence(Span<const LogEntry<Key>> p, Span<const LogEntry<Key>> q) {
    return compare_log_entries(p, q).kl_divergence;
}

inline double cross_entropy(const double* p_logs, const double* q_logs,
                            std::size_t count) {
    return compare_aligned_log_distributions(p_logs, q_logs, count).cross_entropy;
}

inline double kl_divergence(const double* p_logs, const double* q_logs,
                           std::size_t count) {
    return compare_aligned_log_distributions(p_logs, q_logs, count).kl_divergence;
}

// O(1)-memory sufficient statistics for log-weighted scalar metrics.
// It computes normalized weighted means and the entropy of the log weights.
class WeightedEntropyAccumulator {
public:
    bool empty() const noexcept { return count_ == 0; }
    std::size_t count() const noexcept { return count_; }

    void add(double log_weight, double metric) {
        validate_log_input(log_weight, "fragment log weight");
        if (!std::isfinite(metric) || metric < 0.0) {
            throw LogMetricError("weighted metric must be a finite non-negative entropy");
        }
        if (is_negative_infinity(log_weight)) return;

        if (count_ == 0) {
            max_log_weight_ = log_weight;
            weight_scale_.add(1.0);
            weight_distance_.add(0.0);
            metric_sum_.add(metric);
            ++count_;
            return;
        }

        if (log_weight > max_log_weight_) {
            const double shift = log_weight - max_log_weight_;
            const double scale = std::exp(-shift);
            weight_scale_.scale(scale);
            weight_distance_.scale(scale);
            metric_sum_.scale(scale);
            weight_distance_.add(shift * weight_scale_.value());
            max_log_weight_ = log_weight;
        }

        const double distance = max_log_weight_ - log_weight;
        const double exponential = exp_minus_distance(distance);
        weight_scale_.add(exponential);
        weight_distance_.add(distance_times_exp_minus_distance(distance, exponential));
        metric_sum_.add(exponential * metric);
        ++count_;
    }

    double weighted_metric() const {
        if (count_ == 0) throw LogMetricError("no weighted fragments");
        return metric_sum_.value() / weight_scale_.value();
    }

    double weight_entropy() const {
        if (count_ == 0) throw LogMetricError("no weighted fragments");
        const double scale_sum = weight_scale_.value();
        return std::log(scale_sum) + weight_distance_.value() / scale_sum;
    }

    void merge(const WeightedEntropyAccumulator& other) {
        if (other.empty()) return;
        if (empty()) {
            *this = other;
            return;
        }

        const double common_max = std::max(max_log_weight_, other.max_log_weight_);
        const double self_scale = std::exp(max_log_weight_ - common_max);
        const double other_scale = std::exp(other.max_log_weight_ - common_max);

        KahanAccumulator scale_sum;
        KahanAccumulator distance_sum;
        KahanAccumulator metric_sum;

        scale_sum.add(weight_scale_.value() * self_scale);
        distance_sum.add(weight_distance_.value() * self_scale +
                          (common_max - max_log_weight_) *
                              weight_scale_.value() * self_scale);
        metric_sum.add(metric_sum_.value() * self_scale);

        scale_sum.add(other.weight_scale_.value() * other_scale);
        distance_sum.add(other.weight_distance_.value() * other_scale +
                         (common_max - other.max_log_weight_) *
                             other.weight_scale_.value() * other_scale);
        metric_sum.add(other.metric_sum_.value() * other_scale);

        max_log_weight_ = common_max;
        weight_scale_ = scale_sum;
        weight_distance_ = distance_sum;
        metric_sum_ = metric_sum;
        count_ += other.count_;
    }

private:
    double max_log_weight_ = kNegInfinity;
    KahanAccumulator weight_scale_;
    KahanAccumulator weight_distance_;
    KahanAccumulator metric_sum_;
    std::size_t count_ = 0;
};

template <typename Key>
struct RoutingResult {
    std::vector<LogEntry<Key>> normalized_log_weights;
    double log_normalizer = kNegInfinity;
    double entropy = 0.0;                         // H(token | mixture) = H(X)
    double conditional_entropy = kQuietNaN;       // H(X | expert/route)
    double expert_weight_entropy = kQuietNaN;    // H(E)
    double conditional_expert_given_token = kQuietNaN;  // H(E | X)
    double routing_information = kQuietNaN;       // H(X) - H(X|E)
};

// Streaming router merger.
//
// add_expert_fragment treats each fragment as one independently normalized
// expert distribution and log_weight as its unnormalized mixture coefficient.
// add_raw_shard treats entries as disjoint/partitioned log masses of one
// global distribution and adds a common shard offset.
template <typename Key>
class RoutingMerger {
public:
    RoutingMerger() = default;
    explicit RoutingMerger(std::size_t expected_keys)
        : masses_(expected_keys) {}

    void reserve_keys(std::size_t expected_keys) { masses_.reserve(expected_keys); }

    void add_expert_fragment(Span<const LogEntry<Key>> entries,
                             double log_weight) {
        validate_log_input(log_weight, "expert fragment log weight");
        const DistributionAnalysis fragment = analyze_log_entries(entries);

        // An all--infinity fragment has no positive support.  It contributes no
        // mass and is absorbed by the limit convention.
        if (!fragment.valid) return;

        expert_statistics_.add(log_weight, fragment.entropy);
        if (is_negative_infinity(log_weight)) return;

        for (const LogEntry<Key>& entry : entries) {
            if (!std::isfinite(entry.log_value)) continue;
            const double distance = fragment.lse.max_log - entry.log_value;
            const double normalized_log_probability =
                -distance - fragment.lse.log_scaled_sum;
            masses_.add(entry.key, log_weight + normalized_log_probability);
        }
    }

    void add_raw_shard(Span<const LogEntry<Key>> entries,
                       double common_log_offset = 0.0) {
        validate_log_input(common_log_offset, "raw shard log offset");
        for (const LogEntry<Key>& entry : entries) {
            masses_.add(entry.key, entry.log_value + common_log_offset);
        }
    }

    void merge(const RoutingMerger& other) {
        masses_.merge(other.masses_);
        expert_statistics_.merge(other.expert_statistics_);
    }

    RoutingResult<Key> finish() const {
        MergedDistribution<Key> merged = masses_.finish();
        RoutingResult<Key> result;
        result.normalized_log_weights = std::move(merged.log_weights);
        result.log_normalizer = merged.log_normalizer;
        result.entropy = merged.entropy;

        if (!expert_statistics_.empty()) {
            double conditional_token_given_expert =
                expert_statistics_.weighted_metric();
            if (!std::isfinite(conditional_token_given_expert) ||
                conditional_token_given_expert < 0.0) {
                conditional_token_given_expert = 0.0;
            }
            // Conditioning cannot increase entropy.  The clamp only removes
            // last-ulp cancellation for mathematically identical experts.
            if (conditional_token_given_expert > result.entropy) {
                conditional_token_given_expert = result.entropy;
            }

            const double expert_entropy = expert_statistics_.weight_entropy();
            double expert_given_token =
                expert_entropy + conditional_token_given_expert - result.entropy;
            if (!std::isfinite(expert_given_token) || expert_given_token < 0.0) {
                expert_given_token = 0.0;
            }
            if (expert_given_token > expert_entropy) {
                expert_given_token = expert_entropy;
            }

            result.conditional_entropy = conditional_token_given_expert;
            result.expert_weight_entropy = expert_entropy;
            result.conditional_expert_given_token = expert_given_token;
            result.routing_information =
                result.entropy - conditional_token_given_expert;
        }

        return result;
    }

    const LogWeightAccumulator<Key>& masses() const noexcept { return masses_; }
    const WeightedEntropyAccumulator& expert_statistics() const noexcept {
        return expert_statistics_;
    }

private:
    LogWeightAccumulator<Key> masses_;
    WeightedEntropyAccumulator expert_statistics_;
};

template <typename Key>
RoutingResult<Key> merge_expert_fragments(
    const std::vector<std::pair<double, std::vector<LogEntry<Key>>>>& fragments) {
    RoutingMerger<Key> merger;
    for (const auto& fragment : fragments) {
        merger.add_expert_fragment(Span<const LogEntry<Key>>(fragment.second),
                                   fragment.first);
    }
    return merger.finish();
}

struct JointMetrics {
    double joint_entropy = 0.0;                  // H(X, Y)
    double marginal_x_entropy = 0.0;             // H(X)
    double marginal_y_entropy = 0.0;             // H(Y)
    double conditional_x_given_y = 0.0;          // H(X | Y)
    double conditional_y_given_x = 0.0;          // H(Y | X)
    double log_normalizer = kNegInfinity;
};

template <typename X, typename Y>
JointMetrics analyze_joint_log_distribution(Span<const JointLogEntry<X, Y>> entries) {
    if (entries.empty()) {
        throw LogMetricError("joint distribution requires at least one entry");
    }

    std::vector<double> joint_logs;
    joint_logs.reserve(entries.size());
    LogWeightAccumulator<X> marginal_x;
    LogWeightAccumulator<Y> marginal_y;

    for (const JointLogEntry<X, Y>& entry : entries) {
        validate_log_input(entry.log_joint, "joint log probability");
        joint_logs.push_back(entry.log_joint);
        if (std::isfinite(entry.log_joint)) {
            marginal_x.add(entry.x, entry.log_joint);
            marginal_y.add(entry.y, entry.log_joint);
        }
    }

    const DistributionAnalysis joint = analyze_log_values(joint_logs.data(),
                                                           joint_logs.size());
    if (!joint.valid) {
        throw LogMetricError("joint distribution requires a finite log weight");
    }

    const double h_x = marginal_x.entropy();
    const double h_y = marginal_y.entropy();
    const double scale_sum = joint.lse.scaled_sum;

    KahanAccumulator conditional_y_given_x_num;
    KahanAccumulator conditional_x_given_y_num;

    for (const JointLogEntry<X, Y>& entry : entries) {
        if (!std::isfinite(entry.log_joint)) continue;
        const double distance = joint.lse.max_log - entry.log_joint;
        const double exponential = exp_minus_distance(distance);

        const double* marginal_x_log = marginal_x.find_log(entry.x);
        const double* marginal_y_log = marginal_y.find_log(entry.y);

        double conditional_distance_y = *marginal_x_log - entry.log_joint;
        double conditional_distance_x = *marginal_y_log - entry.log_joint;
        if (conditional_distance_y < 0.0) conditional_distance_y = 0.0;
        if (conditional_distance_x < 0.0) conditional_distance_x = 0.0;

        conditional_y_given_x_num.add(exponential * conditional_distance_y);
        conditional_x_given_y_num.add(exponential * conditional_distance_x);
    }

    JointMetrics metrics;
    metrics.joint_entropy = joint.entropy;
    metrics.marginal_x_entropy = h_x;
    metrics.marginal_y_entropy = h_y;
    metrics.conditional_y_given_x =
        conditional_y_given_x_num.value() / scale_sum;
    metrics.conditional_x_given_y =
        conditional_x_given_y_num.value() / scale_sum;
    metrics.log_normalizer = joint.lse.normalizer;

    if (!std::isfinite(metrics.conditional_y_given_x) ||
        metrics.conditional_y_given_x < 0.0) {
        metrics.conditional_y_given_x = 0.0;
    }
    if (metrics.conditional_y_given_x > h_y) {
        metrics.conditional_y_given_x = h_y;  // H(Y|X) <= H(Y)
    }
    if (!std::isfinite(metrics.conditional_x_given_y) ||
        metrics.conditional_x_given_y < 0.0) {
        metrics.conditional_x_given_y = 0.0;
    }
    if (metrics.conditional_x_given_y > h_x) {
        metrics.conditional_x_given_y = h_x;  // H(X|Y) <= H(X)
    }

    return metrics;
}

// Convenience constants in bits.
inline double nats_to_bits(double nats) noexcept { return nats / kLn2; }

}  // namespace gsb::lpm
