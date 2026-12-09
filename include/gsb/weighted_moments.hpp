#ifndef GSB_WEIGHTED_MOMENTS_HPP
#define GSB_WEIGHTED_MOMENTS_HPP

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gsb {

namespace detail {

// A range-independent floating value: value = mantissa * 2^exponent.
// The mantissa is a normal IEEE-754 double in [0.5, 1) for non-zero values.
// The extra exponent removes overflow/underflow from powers and weighted sums.
struct ScaledReal {
  double mantissa = 0.0;
  std::int32_t exponent = 0;

  static ScaledReal zero() noexcept { return ScaledReal{}; }

  static ScaledReal from_double(double value) noexcept {
    if (!std::isfinite(value) || value == 0.0) {
      return ScaledReal{};
    }
    int exponent = 0;
    const double mantissa = std::frexp(value, &exponent);
    return ScaledReal{mantissa, static_cast<std::int32_t>(exponent)};
  }

  double to_double() const noexcept {
    if (mantissa == 0.0) {
      return 0.0;
    }
    return std::ldexp(mantissa, static_cast<int>(exponent));
  }

  bool is_zero() const noexcept { return mantissa == 0.0; }

  static ScaledReal add(const ScaledReal& left, const ScaledReal& right,
                        bool subtract = false) noexcept {
    if (left.is_zero()) {
      return subtract ? ScaledReal{-right.mantissa, right.exponent} : right;
    }
    if (right.is_zero()) {
      return left;
    }

    const std::int32_t common_exponent =
        left.exponent >= right.exponent ? left.exponent : right.exponent;
    const double left_at_common =
        left.mantissa *
        std::ldexp(1.0, static_cast<int>(left.exponent - common_exponent));
    const double right_at_common =
        right.mantissa *
        std::ldexp(1.0, static_cast<int>(right.exponent - common_exponent));
    const double raw = left_at_common + (subtract ? -right_at_common : right_at_common);
    if (raw == 0.0) {
      return ScaledReal{};
    }

    int normalized_exponent = 0;
    const double normalized_mantissa = std::frexp(raw, &normalized_exponent);
    return ScaledReal{
        normalized_mantissa,
        static_cast<std::int32_t>(common_exponent + normalized_exponent)};
  }

  ScaledReal operator+(const ScaledReal& other) const noexcept {
    return add(*this, other, false);
  }

  ScaledReal operator-(const ScaledReal& other) const noexcept {
    return add(*this, other, true);
  }

  ScaledReal operator-() const noexcept {
    return ScaledReal{-mantissa, exponent};
  }

  static ScaledReal multiply(const ScaledReal& left,
                             const ScaledReal& right) noexcept {
    if (left.is_zero() || right.is_zero()) {
      return ScaledReal{};
    }
    double mantissa = left.mantissa * right.mantissa;
    std::int32_t exponent = left.exponent + right.exponent;
    if (std::fabs(mantissa) >= 1.0) {
      mantissa *= 0.5;
      ++exponent;
    }
    return ScaledReal{mantissa, exponent};
  }

  ScaledReal operator*(const ScaledReal& other) const noexcept {
    return multiply(*this, other);
  }

  static ScaledReal divide(const ScaledReal& numerator,
                           const ScaledReal& denominator) noexcept {
    if (numerator.is_zero() || denominator.is_zero()) {
      return ScaledReal{};
    }
    double mantissa = numerator.mantissa / denominator.mantissa;
    std::int32_t exponent = numerator.exponent - denominator.exponent;
    if (std::fabs(mantissa) >= 1.0) {
      mantissa *= 0.5;
      ++exponent;
    } else if (std::fabs(mantissa) < 0.5) {
      mantissa *= 2.0;
      --exponent;
    }
    return ScaledReal{mantissa, exponent};
  }

  ScaledReal operator/(const ScaledReal& other) const noexcept {
    return divide(*this, other);
  }

  ScaledReal square_root() const noexcept {
    if (is_zero()) {
      return ScaledReal{};
    }
    double root_input_mantissa = std::fabs(this->mantissa);
    std::int32_t root_input_exponent = this->exponent;
    if (root_input_exponent % 2 != 0) {
      root_input_mantissa *= 2.0;
      --root_input_exponent;
    }
    double root_mantissa = std::sqrt(root_input_mantissa);
    std::int32_t root_exponent = root_input_exponent / 2;
    if (root_mantissa >= 1.0) {
      root_mantissa *= 0.5;
      ++root_exponent;
    }
    return ScaledReal{root_mantissa, root_exponent};
  }
};

// Kahan-style compensated summation over ScaledReal values. The exponent pair
// keeps extreme magnitudes representable; the correction retains low bits that
// would otherwise be lost while a large moment accumulator grows.
class CompensatedScaled {
 public:
  ScaledReal sum{};
  ScaledReal correction{};

  void add(const ScaledReal& term) noexcept {
    const ScaledReal compensated_term = term - correction;
    const ScaledReal new_sum = sum + compensated_term;
    const ScaledReal rounding_error =
        (new_sum - sum) - compensated_term;
    correction = rounding_error;
    sum = new_sum;
  }
};

// Fast IEEE-754 path for values and weights whose powers stay in range.
// Kahan compensation keeps long streaming sums independent of record count.
struct FastState {
  double weight = 0.0;
  double mean = 0.0;
  double m2 = 0.0;
  double m3 = 0.0;
  double m4 = 0.0;
  double mean_correction = 0.0;
  double m2_correction = 0.0;
  double m3_correction = 0.0;
  double m4_correction = 0.0;

  static void kahan_add(double& sum, double& correction,
                        double term) noexcept {
    const double compensated = term - correction;
    const double new_sum = sum + compensated;
    correction = (new_sum - sum) - compensated;
    sum = new_sum;
  }

  void add(double value, double weight_value) noexcept {
    if (weight == 0.0) {
      weight = weight_value;
      mean = value;
      return;
    }

    const double old_weight = weight;
    const double new_weight = old_weight + weight_value;
    const double delta = value - mean;
    const double weight_fraction = weight_value / new_weight;
    const double mean_shift = weight_fraction * delta;

    const double old_m2 = m2;
    const double old_m3 = m3;

    const double variance_coefficient = old_weight * weight_value / new_weight;
    const double third_coefficient =
        old_weight * weight_value * (old_weight - weight_value) /
        (new_weight * new_weight);
    const double fourth_coefficient =
        old_weight * weight_value *
        (old_weight * old_weight - old_weight * weight_value +
         weight_value * weight_value) /
        (new_weight * new_weight * new_weight);

    const double delta_squared = delta * delta;
    const double delta_cubed = delta_squared * delta;
    const double delta_fourth = delta_squared * delta_squared;

    kahan_add(m2, m2_correction, variance_coefficient * delta_squared);
    kahan_add(m3, m3_correction, -3.0 * mean_shift * old_m2);
    kahan_add(m3, m3_correction, third_coefficient * delta_cubed);
    kahan_add(m4, m4_correction, -4.0 * mean_shift * old_m3);
    kahan_add(m4, m4_correction,
              6.0 * mean_shift * mean_shift * old_m2);
    kahan_add(m4, m4_correction, fourth_coefficient * delta_fourth);

    weight = new_weight;
    kahan_add(mean, mean_correction, mean_shift);
  }

  void merge(const FastState& other) noexcept {
    if (weight == 0.0) {
      *this = other;
      return;
    }

    const double weight_a = weight;
    const double weight_b = other.weight;
    const double weight_sum = weight_a + weight_b;
    const double center_delta = other.mean - mean;
    const double shift_from_a = (weight_b / weight_sum) * center_delta;
    const double shift_from_b = (weight_a / weight_sum) * center_delta;

    const double moment_m2_a = m2;
    const double moment_m3_a = m3;
    const double moment_m2_b = other.m2;
    const double moment_m3_b = other.m3;
    const double moment_m4_b = other.m4;

    const double delta_squared = center_delta * center_delta;
    const double delta_cubed = delta_squared * center_delta;
    const double delta_fourth = delta_squared * delta_squared;

    const double cross_variance =
        (weight_a * weight_b / weight_sum) * delta_squared;
    const double skew_cubic =
        weight_a * weight_b * (weight_a - weight_b) /
        (weight_sum * weight_sum) * delta_cubed;
    const double kurtosis_quartic =
        weight_a * weight_b *
        (weight_a * weight_a - weight_a * weight_b + weight_b * weight_b) /
        (weight_sum * weight_sum * weight_sum) * delta_fourth;

    kahan_add(m2, m2_correction, moment_m2_b);
    kahan_add(m2, m2_correction, cross_variance);

    kahan_add(m3, m3_correction, moment_m3_b);
    kahan_add(m3, m3_correction,
              -3.0 * shift_from_a * moment_m2_a);
    kahan_add(m3, m3_correction,
              3.0 * shift_from_b * moment_m2_b);
    kahan_add(m3, m3_correction, skew_cubic);

    kahan_add(m4, m4_correction, moment_m4_b);
    kahan_add(m4, m4_correction,
              -4.0 * shift_from_a * moment_m3_a);
    kahan_add(m4, m4_correction,
              4.0 * shift_from_b * moment_m3_b);
    kahan_add(m4, m4_correction,
              6.0 * shift_from_a * shift_from_a * moment_m2_a);
    kahan_add(m4, m4_correction,
              6.0 * shift_from_b * shift_from_b * moment_m2_b);
    kahan_add(m4, m4_correction, kurtosis_quartic);

    kahan_add(mean, mean_correction, shift_from_a);
    weight = weight_sum;
  }
 };

}  // namespace detail

enum class MomentStatus : std::uint8_t {
  Empty = 0,
  Ok = 1,
  Degenerate = 2
};

enum class UpdateStatus : std::uint8_t {
  Accepted = 0,
  ZeroWeightIgnored = 1,
  NegativeWeightRejected = 2,
  NonFiniteRejected = 3
};

struct UpdateResult {
  UpdateStatus status = UpdateStatus::Accepted;

  bool accepted() const noexcept {
    return status == UpdateStatus::Accepted;
  }
};

struct BatchResult {
  std::size_t input_count = 0;
  std::uint64_t accepted = 0;
  std::uint64_t zero_weight_ignored = 0;
  std::uint64_t negative_weight_rejected = 0;
  std::uint64_t non_finite_rejected = 0;

  bool all_accepted() const noexcept {
    return accepted == input_count;
  }
};

struct MomentSnapshot {
  MomentStatus status = MomentStatus::Empty;
  std::uint64_t record_count = 0;
  std::uint64_t zero_weight_records = 0;
  std::uint64_t negative_weight_records = 0;
  std::uint64_t non_finite_records = 0;
  double total_weight = 0.0;
  double mean = 0.0;
  double variance = 0.0;
  double standard_deviation = 0.0;
  double skewness = 0.0;
  double excess_kurtosis = 0.0;

  bool ready() const noexcept {
    return status == MomentStatus::Ok || status == MomentStatus::Degenerate;
  }

  bool degenerate() const noexcept {
    return status == MomentStatus::Degenerate;
  }
};

// O(1)-memory, mergeable weighted streaming moments through the fourth
// standardized moment. All arithmetic that can cross the IEEE exponent range
// is carried by detail::ScaledReal. Invalid records are counted and skipped;
// the object never throws or produces NaN/Inf from the supported API.
class WeightedMoments {
 public:
  WeightedMoments() = default;

  UpdateResult update(double value, double weight = 1.0) noexcept {
    if (!std::isfinite(value) || !std::isfinite(weight)) {
      ++non_finite_records_;
      return UpdateResult{UpdateStatus::NonFiniteRejected};
    }
    if (weight == 0.0) {
      ++zero_weight_records_;
      return UpdateResult{UpdateStatus::ZeroWeightIgnored};
    }
    if (weight < 0.0) {
      ++negative_weight_records_;
      return UpdateResult{UpdateStatus::NegativeWeightRejected};
    }

    if (!wide_mode_ && fast_numbers_safe(value, weight)) {
      fast_state_.add(value, weight);
    } else {
      promote_fast_to_wide();
      add_wide_record(value, weight);
    }
    ++accepted_records_;
    return UpdateResult{UpdateStatus::Accepted};
  }

  BatchResult update_batch(const double* values, const double* weights,
                           std::size_t count) noexcept {
    BatchResult result;
    result.input_count = count;
    for (std::size_t index = 0; index < count; ++index) {
      const double weight = weights == nullptr ? 1.0 : weights[index];
      const UpdateResult item = update(values[index], weight);
      account_batch_item(result, item.status);
    }
    return result;
  }

  BatchResult update_batch(const double* values, std::size_t count) noexcept {
    return update_batch(values, nullptr, count);
  }

  template <typename ValueIterator, typename WeightIterator>
  BatchResult update_range(ValueIterator value_first, ValueIterator value_last,
                           WeightIterator weight_first) noexcept {
    BatchResult result;
    for (auto value_it = value_first; value_it != value_last; ++value_it, ++weight_first) {
      ++result.input_count;
      const UpdateResult item =
          update(static_cast<double>(*value_it), static_cast<double>(*weight_first));
      account_batch_item(result, item.status);
    }
    return result;
  }

  void merge(const WeightedMoments& other) noexcept {
    if (accepted_records_ == 0) {
      if (other.accepted_records_ == 0) {
        add_counters_from(other);
        return;
      }
      WeightedMoments merged = other;
      merged.zero_weight_records_ += zero_weight_records_;
      merged.negative_weight_records_ += negative_weight_records_;
      merged.non_finite_records_ += non_finite_records_;
      *this = merged;
      return;
    }
    if (other.accepted_records_ == 0) {
      add_counters_from(other);
      return;
    }

    if (!wide_mode_ && !other.wide_mode_) {
      fast_state_.merge(other.fast_state_);
      add_counters_from(other);
      return;
    }

    promote_fast_to_wide();
    if (other.wide_mode_) {
      merge_wide_with(other);
    } else {
      WeightedMoments wide_other = other;
      wide_other.promote_fast_to_wide();
      merge_wide_with(wide_other);
    }
  }

  void merge_wide_with(const WeightedMoments& other) noexcept {
    if (other.accepted_records_ == 0 || other.weight_.is_zero()) {
      return;
    }
    if (accepted_records_ == 0 || weight_.is_zero()) {
      *this = other;
      return;
    }

    using detail::ScaledReal;
    using detail::CompensatedScaled;
    const ScaledReal weight_a = weight_;
    const ScaledReal weight_b = other.weight_;
    const ScaledReal weight_sum = weight_a + weight_b;
    const ScaledReal center_delta = other.mean_acc_.sum - mean_acc_.sum;
    const ScaledReal fraction_b = weight_b / weight_sum;
    const ScaledReal fraction_a = weight_a / weight_sum;
    const ScaledReal shift_from_a = fraction_b * center_delta;
    const ScaledReal shift_from_b = fraction_a * center_delta;

    const ScaledReal moment_m2_a = m2_acc_.sum;
    const ScaledReal moment_m3_a = m3_acc_.sum;
    const ScaledReal moment_m4_a = m4_acc_.sum;
    const ScaledReal moment_m2_b = other.m2_acc_.sum;
    const ScaledReal moment_m3_b = other.m3_acc_.sum;
    const ScaledReal moment_m4_b = other.m4_acc_.sum;

    const ScaledReal delta_squared = center_delta * center_delta;
    const ScaledReal delta_cubed = delta_squared * center_delta;
    const ScaledReal delta_fourth = delta_squared * delta_squared;

    const ScaledReal cross_variance =
        (weight_a * weight_b / weight_sum) * delta_squared;
    const ScaledReal skew_cubic =
        (weight_a * weight_b * (weight_a - weight_b) /
         (weight_sum * weight_sum)) *
        delta_cubed;
    const ScaledReal kurtosis_quartic =
        (weight_a * weight_b *
         (weight_a * weight_a - weight_a * weight_b + weight_b * weight_b) /
         (weight_sum * weight_sum * weight_sum)) *
        delta_fourth;

    CompensatedScaled merged_mean = mean_acc_;
    merged_mean.add(shift_from_a);

    CompensatedScaled merged_m2;
    merged_m2.add(moment_m2_a);
    merged_m2.add(moment_m2_b);
    merged_m2.add(cross_variance);

    CompensatedScaled merged_m3;
    merged_m3.add(moment_m3_a);
    merged_m3.add(moment_m3_b);
    merged_m3.add(ScaledReal::from_double(-3.0) * shift_from_a * moment_m2_a);
    merged_m3.add(ScaledReal::from_double(3.0) * shift_from_b * moment_m2_b);
    merged_m3.add(skew_cubic);

    CompensatedScaled merged_m4;
    merged_m4.add(moment_m4_a);
    merged_m4.add(moment_m4_b);
    merged_m4.add(ScaledReal::from_double(-4.0) * shift_from_a * moment_m3_a);
    merged_m4.add(ScaledReal::from_double(4.0) * shift_from_b * moment_m3_b);
    merged_m4.add(
        ScaledReal::from_double(6.0) * shift_from_a * shift_from_a * moment_m2_a);
    merged_m4.add(
        ScaledReal::from_double(6.0) * shift_from_b * shift_from_b * moment_m2_b);
    merged_m4.add(kurtosis_quartic);

    weight_ = weight_sum;
    mean_acc_ = merged_mean;
    m2_acc_ = merged_m2;
    m3_acc_ = merged_m3;
    m4_acc_ = merged_m4;
    accepted_records_ += other.accepted_records_;
    zero_weight_records_ += other.zero_weight_records_;
    negative_weight_records_ += other.negative_weight_records_;
    non_finite_records_ += other.non_finite_records_;
  }

  WeightedMoments merged_with(const WeightedMoments& other) const noexcept {
    WeightedMoments result = *this;
    result.merge(other);
    return result;
  }

  MomentSnapshot snapshot() const noexcept {
    MomentSnapshot result;
    result.record_count = accepted_records_;
    result.zero_weight_records = zero_weight_records_;
    result.negative_weight_records = negative_weight_records_;
    result.non_finite_records = non_finite_records_;

    if (accepted_records_ == 0) {
      result.status = MomentStatus::Empty;
      return result;
    }

    if (!wide_mode_) {
      return fill_fast_snapshot(result);
    }

    result.total_weight = weight_.to_double();

    result.mean = mean_acc_.sum.to_double();
    const detail::ScaledReal variance_scaled = m2_acc_.sum / weight_;
    result.variance = variance_scaled.to_double();
    result.standard_deviation = variance_scaled.square_root().to_double();

    if (m2_acc_.sum.is_zero()) {
      result.status = MomentStatus::Degenerate;
      result.variance = 0.0;
      result.standard_deviation = 0.0;
      result.skewness = 0.0;
      result.excess_kurtosis = 0.0;
      return result;
    }

    const detail::ScaledReal third_central = m3_acc_.sum / weight_;
    const detail::ScaledReal variance_power_three_halves =
        variance_scaled * variance_scaled.square_root();
    const detail::ScaledReal skewness_scaled =
        third_central / variance_power_three_halves;

    const detail::ScaledReal raw_kurtosis_scaled =
        (m4_acc_.sum * weight_) / (m2_acc_.sum * m2_acc_.sum);
    const detail::ScaledReal excess_kurtosis_scaled =
        raw_kurtosis_scaled - detail::ScaledReal::from_double(3.0);

    result.skewness = skewness_scaled.to_double();
    result.excess_kurtosis = excess_kurtosis_scaled.to_double();
    result.status = MomentStatus::Ok;
    return result;
  }

  MomentSnapshot fill_fast_snapshot(MomentSnapshot result) const noexcept {
    result.total_weight = fast_state_.weight;
    result.mean = fast_state_.mean;
    const double variance = fast_state_.m2 / fast_state_.weight;
    result.variance = variance;
    result.standard_deviation = std::sqrt(variance > 0.0 ? variance : 0.0);

    if (fast_state_.m2 == 0.0) {
      result.status = MomentStatus::Degenerate;
      result.variance = 0.0;
      result.standard_deviation = 0.0;
      result.skewness = 0.0;
      result.excess_kurtosis = 0.0;
      return result;
    }

    const double third_central = fast_state_.m3 / fast_state_.weight;
    result.skewness =
        third_central / (variance * std::sqrt(variance));
    const double raw_kurtosis =
        fast_state_.m4 * fast_state_.weight /
        (fast_state_.m2 * fast_state_.m2);
    result.excess_kurtosis = raw_kurtosis - 3.0;
    result.status = MomentStatus::Ok;
    return result;
  }

  double mean() const noexcept { return snapshot().mean; }
  double variance() const noexcept { return snapshot().variance; }
  double standard_deviation() const noexcept {
    return snapshot().standard_deviation;
  }
  double skewness() const noexcept { return snapshot().skewness; }
  double excess_kurtosis() const noexcept {
    return snapshot().excess_kurtosis;
  }
  MomentStatus status() const noexcept { return snapshot().status; }
  std::uint64_t record_count() const noexcept { return accepted_records_; }
  bool empty() const noexcept { return accepted_records_ == 0; }

  detail::ScaledReal mean_scaled() const noexcept {
    return wide_mode_ ? mean_acc_.sum
                      : detail::ScaledReal::from_double(fast_state_.mean);
  }
  detail::ScaledReal total_weight_scaled() const noexcept {
    return wide_mode_ ? weight_
                      : detail::ScaledReal::from_double(fast_state_.weight);
  }
  detail::ScaledReal variance_scaled() const noexcept {
    if (wide_mode_) {
      return m2_acc_.sum / weight_;
    }
    return detail::ScaledReal::from_double(
        fast_state_.m2 / fast_state_.weight);
  }
  detail::ScaledReal skewness_scaled() const noexcept {
    if (wide_mode_) {
      const auto variance = m2_acc_.sum / weight_;
      return (m3_acc_.sum / weight_) /
             (variance * variance.square_root());
    }
    const double variance = fast_state_.m2 / fast_state_.weight;
    return detail::ScaledReal::from_double(
        (fast_state_.m3 / fast_state_.weight) /
        (variance * std::sqrt(variance)));
  }
  detail::ScaledReal excess_kurtosis_scaled() const noexcept {
    if (wide_mode_) {
      return (m4_acc_.sum * weight_) /
                 (m2_acc_.sum * m2_acc_.sum) -
             detail::ScaledReal::from_double(3.0);
    }
    const double raw =
        fast_state_.m4 * fast_state_.weight /
        (fast_state_.m2 * fast_state_.m2);
    return detail::ScaledReal::from_double(raw - 3.0);
  }

  std::string serialize() const {
    WeightedMoments canonical = *this;
    canonical.promote_fast_to_wide();
    return canonical.serialize_wide();
  }

  std::string serialize_wide() const {
    std::string text;
    text.reserve(256);
    text += "GSB-WEIGHTED-MOMENTS/1\n";
    append_counter(text, "accepted_records", accepted_records_);
    append_counter(text, "zero_weight_records", zero_weight_records_);
    append_counter(text, "negative_weight_records", negative_weight_records_);
    append_counter(text, "non_finite_records", non_finite_records_);
    append_scaled(text, "weight", weight_);
    append_scaled(text, "mean_sum", mean_acc_.sum);
    append_scaled(text, "mean_correction", mean_acc_.correction);
    append_scaled(text, "m2_sum", m2_acc_.sum);
    append_scaled(text, "m2_correction", m2_acc_.correction);
    append_scaled(text, "m3_sum", m3_acc_.sum);
    append_scaled(text, "m3_correction", m3_acc_.correction);
    append_scaled(text, "m4_sum", m4_acc_.sum);
    append_scaled(text, "m4_correction", m4_acc_.correction);
    text += "END\n";
    return text;
  }

  static std::optional<WeightedMoments> deserialize(std::string_view text) {
    WeightedMoments state;
    bool header_seen = false;
    bool end_seen = false;

    while (!text.empty()) {
      std::size_t newline = text.find('\n');
      std::string_view line =
          newline == std::string_view::npos ? text : text.substr(0, newline);
      text = newline == std::string_view::npos
                 ? std::string_view{}
                 : text.substr(newline + 1);

      if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
      }
      if (line.empty()) {
        continue;
      }
      if (line == "GSB-WEIGHTED-MOMENTS/1") {
        header_seen = true;
        continue;
      }
      if (line == "END") {
        end_seen = true;
        break;
      }

      const std::size_t equals = line.find('=');
      if (equals == std::string_view::npos) {
        return std::nullopt;
      }
      const std::string_view key = line.substr(0, equals);
      const std::string_view value = line.substr(equals + 1);

      if (key == "accepted_records") {
        state.accepted_records_ = parse_u64(value);
      } else if (key == "zero_weight_records") {
        state.zero_weight_records_ = parse_u64(value);
      } else if (key == "negative_weight_records") {
        state.negative_weight_records_ = parse_u64(value);
      } else if (key == "non_finite_records") {
        state.non_finite_records_ = parse_u64(value);
      } else if (key == "weight") {
        detail::ScaledReal scaled;
        if (!parse_scaled(value, scaled)) {
          return std::nullopt;
        }
        state.weight_ = scaled;
      } else if (key == "mean_sum") {
        detail::ScaledReal scaled;
        if (!parse_scaled(value, scaled)) {
          return std::nullopt;
        }
        state.mean_acc_.sum = scaled;
      } else if (key == "mean_correction") {
        detail::ScaledReal scaled;
        if (!parse_scaled(value, scaled)) {
          return std::nullopt;
        }
        state.mean_acc_.correction = scaled;
      } else if (key == "m2_sum") {
        detail::ScaledReal scaled;
        if (!parse_scaled(value, scaled)) {
          return std::nullopt;
        }
        state.m2_acc_.sum = scaled;
      } else if (key == "m2_correction") {
        detail::ScaledReal scaled;
        if (!parse_scaled(value, scaled)) {
          return std::nullopt;
        }
        state.m2_acc_.correction = scaled;
      } else if (key == "m3_sum") {
        detail::ScaledReal scaled;
        if (!parse_scaled(value, scaled)) {
          return std::nullopt;
        }
        state.m3_acc_.sum = scaled;
      } else if (key == "m3_correction") {
        detail::ScaledReal scaled;
        if (!parse_scaled(value, scaled)) {
          return std::nullopt;
        }
        state.m3_acc_.correction = scaled;
      } else if (key == "m4_sum") {
        detail::ScaledReal scaled;
        if (!parse_scaled(value, scaled)) {
          return std::nullopt;
        }
        state.m4_acc_.sum = scaled;
      } else if (key == "m4_correction") {
        detail::ScaledReal scaled;
        if (!parse_scaled(value, scaled)) {
          return std::nullopt;
        }
        state.m4_acc_.correction = scaled;
      } else {
        detail::ScaledReal scaled;
        if (!parse_scaled(value, scaled)) {
          return std::nullopt;
        }
        (void)scaled;
        return std::nullopt;
      }
    }

    if (!header_seen || !end_seen) {
      return std::nullopt;
    }
    if (state.accepted_records_ == 0 && !state.weight_.is_zero()) {
      return std::nullopt;
    }
    if (state.accepted_records_ != 0 && state.weight_.is_zero()) {
      return std::nullopt;
    }
    if (!valid_scaled(state.weight_) ||
        !valid_scaled(state.mean_acc_.sum) ||
        !valid_scaled(state.mean_acc_.correction) ||
        !valid_scaled(state.m2_acc_.sum) ||
        !valid_scaled(state.m2_acc_.correction) ||
        !valid_scaled(state.m3_acc_.sum) ||
        !valid_scaled(state.m3_acc_.correction) ||
        !valid_scaled(state.m4_acc_.sum) ||
        !valid_scaled(state.m4_acc_.correction)) {
      return std::nullopt;
    }
    state.wide_mode_ = true;
    return state;
  }

 private:
  static bool fast_numbers_safe(double value, double weight) noexcept {
    constexpr double minimum_magnitude = 1.0e-50;
    constexpr double maximum_magnitude = 1.0e50;
    auto safe_magnitude = [](double number) noexcept {
      if (number == 0.0) {
        return true;
      }
      const double magnitude = std::fabs(number);
      return magnitude >= minimum_magnitude &&
             magnitude <= maximum_magnitude;
    };
    return safe_magnitude(value) && safe_magnitude(weight);
  }

  void promote_fast_to_wide() noexcept {
    if (wide_mode_) {
      return;
    }
    wide_mode_ = true;
    weight_ = detail::ScaledReal::from_double(fast_state_.weight);
    mean_acc_.sum = detail::ScaledReal::from_double(fast_state_.mean);
    m2_acc_.sum = detail::ScaledReal::from_double(fast_state_.m2);
    m3_acc_.sum = detail::ScaledReal::from_double(fast_state_.m3);
    m4_acc_.sum = detail::ScaledReal::from_double(fast_state_.m4);
  }

  void add_wide_record(double value, double weight) noexcept {
    using detail::ScaledReal;
    using detail::CompensatedScaled;
    const ScaledReal x = ScaledReal::from_double(value);
    const ScaledReal w = ScaledReal::from_double(weight);

    if (weight_.is_zero()) {
      weight_ = w;
      mean_acc_.sum = x;
      return;
    }

    const ScaledReal old_weight = weight_;
    const ScaledReal new_weight = old_weight + w;
    const ScaledReal old_mean = mean_acc_.sum;
    const ScaledReal delta = x - old_mean;
    const ScaledReal weight_fraction = w / new_weight;
    const ScaledReal mean_shift = weight_fraction * delta;

    const ScaledReal old_m2 = m2_acc_.sum;
    const ScaledReal old_m3 = m3_acc_.sum;

    const ScaledReal variance_increment_coefficient =
        old_weight * w / new_weight;
    const ScaledReal third_coefficient =
        old_weight * w * (old_weight - w) / (new_weight * new_weight);
    const ScaledReal fourth_coefficient =
        old_weight * w *
        (old_weight * old_weight - old_weight * w + w * w) /
        (new_weight * new_weight * new_weight);

    const ScaledReal delta_squared = delta * delta;
    const ScaledReal delta_cubed = delta_squared * delta;
    const ScaledReal delta_fourth = delta_squared * delta_squared;

    m2_acc_.add(variance_increment_coefficient * delta_squared);
    m3_acc_.add(ScaledReal::from_double(-3.0) * mean_shift * old_m2);
    m3_acc_.add(third_coefficient * delta_cubed);
    m4_acc_.add(ScaledReal::from_double(-4.0) * mean_shift * old_m3);
    m4_acc_.add(
        ScaledReal::from_double(6.0) * mean_shift * mean_shift * old_m2);
    m4_acc_.add(fourth_coefficient * delta_fourth);

    weight_ = new_weight;
    mean_acc_.add(mean_shift);
  }

  static void account_batch_item(BatchResult& result,
                                 UpdateStatus status) noexcept {
    switch (status) {
      case UpdateStatus::Accepted:
        ++result.accepted;
        break;
      case UpdateStatus::ZeroWeightIgnored:
        ++result.zero_weight_ignored;
        break;
      case UpdateStatus::NegativeWeightRejected:
        ++result.negative_weight_rejected;
        break;
      case UpdateStatus::NonFiniteRejected:
        ++result.non_finite_rejected;
        break;
    }
  }

  void add_counters_from(const WeightedMoments& other) noexcept {
    accepted_records_ += other.accepted_records_;
    zero_weight_records_ += other.zero_weight_records_;
    negative_weight_records_ += other.negative_weight_records_;
    non_finite_records_ += other.non_finite_records_;
  }

  static void append_counter(std::string& text, std::string_view key,
                             std::uint64_t value) {
    text += key;
    text += '=';
    text += std::to_string(value);
    text += '\n';
  }

  static void append_scaled(std::string& text, std::string_view key,
                            const detail::ScaledReal& value) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.17g", value.mantissa);
    text += key;
    text += '=';
    text += buffer;
    text += '@';
    text += std::to_string(static_cast<int>(value.exponent));
    text += '\n';
  }

  static std::uint64_t parse_u64(std::string_view value) {
    std::string copy(value);
    return static_cast<std::uint64_t>(std::strtoull(copy.c_str(), nullptr, 10));
  }

  static bool parse_scaled(std::string_view value,
                           detail::ScaledReal& output) {
    const std::size_t at = value.find('@');
    if (at == std::string_view::npos || at == 0 ||
        at + 1 >= value.size()) {
      return false;
    }
    std::string mantissa_text(value.substr(0, at));
    std::string exponent_text(value.substr(at + 1));
    char* mantissa_end = nullptr;
    char* exponent_end = nullptr;
    const double mantissa = std::strtod(mantissa_text.c_str(), &mantissa_end);
    const long exponent = std::strtol(exponent_text.c_str(), &exponent_end, 10);
    if (mantissa_end != mantissa_text.c_str() + mantissa_text.size() ||
        exponent_end != exponent_text.c_str() + exponent_text.size() ||
        !std::isfinite(mantissa) || exponent < -100000L || exponent > 100000L) {
      return false;
    }
    output = detail::ScaledReal{mantissa, static_cast<std::int32_t>(exponent)};
    return true;
  }

  static bool valid_scaled(const detail::ScaledReal& value) {
    if (!std::isfinite(value.mantissa) || value.exponent < -100000 ||
        value.exponent > 100000) {
      return false;
    }
    if (value.mantissa == 0.0) {
      return value.exponent == 0;
    }
    return std::fabs(value.mantissa) >= 0.5 &&
           std::fabs(value.mantissa) < 1.0;
  }

  bool wide_mode_ = false;
  detail::FastState fast_state_{};
  detail::ScaledReal weight_{};
  detail::CompensatedScaled mean_acc_{};
  detail::CompensatedScaled m2_acc_{};
  detail::CompensatedScaled m3_acc_{};
  detail::CompensatedScaled m4_acc_{};
  std::uint64_t accepted_records_ = 0;
  std::uint64_t zero_weight_records_ = 0;
  std::uint64_t negative_weight_records_ = 0;
  std::uint64_t non_finite_records_ = 0;
};

}  // namespace gsb

#endif
