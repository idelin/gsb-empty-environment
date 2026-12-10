#include <robust_stats.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <limits>
#include <numeric>
#include <random>
#include <string_view>
#include <type_traits>
#include <vector>

namespace {

using telemetry::robust::WeightedRobustAccumulator;

int failures = 0;

void check(bool condition, std::string_view test, std::string_view detail = {}) {
  if (!condition) {
    ++failures;
    std::cerr << "FAIL: " << test;
    if (!detail.empty()) {
      std::cerr << " [" << detail << ']';
    }
    std::cerr << '\n';
  }
}

bool close_to(double actual, double expected, double absolute_tolerance,
              double relative_tolerance = 0.0) {
  if (std::isnan(actual) || std::isnan(expected)) {
    return false;
  }
  if (!std::isfinite(actual) || !std::isfinite(expected)) {
    return actual == expected;
  }
  const double difference = std::abs(actual - expected);
  const double scale =
      std::max(std::abs(actual), std::abs(expected));
  return difference <= absolute_tolerance + relative_tolerance * scale;
}

bool same_bits(double lhs, double rhs) {
  return std::bit_cast<std::uint64_t>(lhs) ==
         std::bit_cast<std::uint64_t>(rhs);
}

WeightedRobustAccumulator build(
    const std::vector<double>& values,
    const std::vector<double>& weights = {}) {
  WeightedRobustAccumulator accumulator;
  for (std::size_t i = 0; i < values.size(); ++i) {
    const double weight = weights.empty() ? 1.0 : weights[i];
    (void)accumulator.add(values[i], weight);
  }
  return accumulator;
}

WeightedRobustAccumulator merge_tree(
    const std::vector<double>& values, const std::vector<double>& weights,
    std::size_t shard_size, std::size_t first_shard) {
  std::vector<WeightedRobustAccumulator> shards;
  for (std::size_t begin = first_shard; begin < values.size();
       begin += shard_size) {
    WeightedRobustAccumulator shard;
    const std::size_t end = std::min(values.size(), begin + shard_size);
    for (std::size_t i = begin; i < end; ++i) {
      (void)shard.add(values[i], weights[i]);
    }
    shards.push_back(std::move(shard));
  }

  while (shards.size() > 1) {
    std::vector<WeightedRobustAccumulator> next;
    for (std::size_t i = 0; i < shards.size(); i += 2) {
      WeightedRobustAccumulator merged = shards[i];
      if (i + 1 < shards.size()) {
        (void)merged.merge(shards[i + 1]);
      }
      next.push_back(std::move(merged));
    }
    shards = std::move(next);
  }
  return shards.empty() ? WeightedRobustAccumulator{} : shards.front();
}

void test_empty_and_degenerate_states() {
  {
    WeightedRobustAccumulator accumulator;
    const auto result = accumulator.result();
    check(result.diagnostics.is_empty, "empty state is diagnosed");
    check(!result.diagnostics.usable(), "empty state is not usable");
    check(std::isnan(result.location), "empty location is NaN");
    check(std::isnan(result.scale), "empty scale is NaN");
    check(result.total_weight == 0.0, "empty weight is zero");
  }

  {
    WeightedRobustAccumulator accumulator;
    check(!accumulator.add(std::numeric_limits<double>::infinity()),
          "infinite value is rejected");
    check(!accumulator.add(1.0, -1.0), "negative weight is rejected");
    check(accumulator.add(1.0, 0.0), "zero weight is accepted");
    const auto result = accumulator.result();
    check(result.count == 1, "zero-weight sample is counted");
    check(result.positive_count == 0, "zero weight is not positive");
    check(result.diagnostics.non_finite_input,
          "non-finite rejection is diagnosed");
    check(result.diagnostics.negative_weight,
          "negative-weight rejection is diagnosed");
    check(result.diagnostics.zero_total_weight,
          "zero total weight is diagnosed");
    check(result.diagnostics.rejected_samples == 2,
          "rejected sample count is retained");
    check(!result.diagnostics.usable(), "zero-weight state is not usable");
  }

  {
    WeightedRobustAccumulator accumulator;
    for (int i = 0; i < 16; ++i) {
      (void)accumulator.add(42.0, 1.0 + static_cast<double>(i));
    }
    const auto result = accumulator.result();
    check(result.diagnostics.zero_dispersion,
          "constant values report zero dispersion");
    check(result.scale == 0.0, "constant values have zero scale");
    check(result.diagnostics.usable(),
          "zero dispersion is a valid degenerate scale");
  }
}

void test_translation_and_scale() {
  std::vector<double> base;
  std::vector<double> weights;
  for (int i = 0; i < 257; ++i) {
    const double integer = static_cast<double>((i * 37) % 101 - 50);
    const double quarter = ((i * 11) % 4) * 0.25;
    base.push_back(integer + quarter);
    weights.push_back(0.25 + static_cast<double>((i * 13) % 11) * 0.5);
  }

  const auto reference = build(base, weights).result();
  constexpr double kBias = 1.0e9;

  std::vector<double> shifted;
  shifted.reserve(base.size());
  for (double value : base) {
    shifted.push_back(kBias + value);
  }
  const auto translated = build(shifted, weights).result();

  check(close_to(translated.location, reference.location + kBias, 1.0e-12,
                 1.0e-15),
        "translation moves location by the bias");
  check(same_bits(translated.scale, reference.scale),
        "translation leaves scale bit-identical");
  check(same_bits(translated.variance, reference.variance),
        "translation leaves variance bit-identical");

  constexpr double kFactor = 8.0;
  std::vector<double> scaled;
  scaled.reserve(base.size());
  for (double value : base) {
    scaled.push_back(value * kFactor);
  }
  const auto scaled_result = build(scaled, weights).result();
  check(same_bits(scaled_result.location, reference.location * kFactor),
        "power-of-two scaling is exactly homogeneous for location");
  check(same_bits(scaled_result.scale, reference.scale * kFactor),
        "power-of-two scaling is exactly homogeneous for scale");

  constexpr double kDecimalFactor = 10.0;
  scaled.clear();
  for (double value : base) {
    scaled.push_back(value * kDecimalFactor);
  }
  const auto decimal_scaled = build(scaled, weights).result();
  check(close_to(decimal_scaled.location,
                 reference.location * kDecimalFactor, 1.0e-13, 1.0e-14),
        "decimal scaling is homogeneous for location");
  check(close_to(decimal_scaled.scale, reference.scale * kDecimalFactor,
                 1.0e-13, 1.0e-14),
        "decimal scaling is homogeneous for scale");
}

void test_permutation_and_merge() {
  std::vector<double> values;
  std::vector<double> weights;
  std::mt19937_64 generator(0x5eed1234ULL);
  std::uniform_real_distribution<double> value_distribution(-1000.0, 1000.0);
  std::uniform_real_distribution<double> weight_distribution(0.01, 10.0);
  for (int i = 0; i < 5000; ++i) {
    values.push_back(value_distribution(generator));
    weights.push_back(weight_distribution(generator));
  }

  const auto expected = build(values, weights).result();
  check(expected.diagnostics.usable(), "baseline is usable");

  for (int trial = 0; trial < 8; ++trial) {
    std::vector<std::size_t> order(values.size());
    std::iota(order.begin(), order.end(), 0);
    std::shuffle(order.begin(), order.end(), generator);

    std::vector<double> permuted_values;
    std::vector<double> permuted_weights;
    for (std::size_t index : order) {
      permuted_values.push_back(values[index]);
      permuted_weights.push_back(weights[index]);
    }
    const auto actual = build(permuted_values, permuted_weights).result();
    check(same_bits(actual.location, expected.location),
          "permutation leaves location bit-identical");
    check(same_bits(actual.scale, expected.scale),
          "permutation leaves scale bit-identical");
    check(same_bits(actual.variance, expected.variance),
          "permutation leaves variance bit-identical");
  }

  const std::vector<std::size_t> shard_sizes = {1, 2, 7, 64, 511};
  for (std::size_t shard_size : shard_sizes) {
    for (std::size_t first_shard = 0; first_shard < 4; ++first_shard) {
      const auto merged =
          merge_tree(values, weights, shard_size, first_shard).result();
      std::vector<double> subset_values(values.begin() +
                                            static_cast<std::ptrdiff_t>(
                                                first_shard),
                                        values.end());
      std::vector<double> subset_weights(weights.begin() +
                                             static_cast<std::ptrdiff_t>(
                                                 first_shard),
                                         weights.end());
      const auto subset_expected =
          build(subset_values, subset_weights).result();
      check(same_bits(merged.location, subset_expected.location),
            "shard tree leaves location bit-identical");
      check(same_bits(merged.scale, subset_expected.scale),
            "shard tree leaves scale bit-identical");
      check(merged.count == subset_expected.count,
            "shard tree retains count");
    }
  }

  WeightedRobustAccumulator a;
  WeightedRobustAccumulator b;
  WeightedRobustAccumulator c;
  for (std::size_t i = 0; i < values.size(); i += 3) {
    (void)a.add(values[i], weights[i]);
  }
  for (std::size_t i = 1; i < values.size(); i += 3) {
    (void)b.add(values[i], weights[i]);
  }
  for (std::size_t i = 2; i < values.size(); i += 3) {
    (void)c.add(values[i], weights[i]);
  }
  WeightedRobustAccumulator left = a;
  (void)left.merge(b);
  (void)left.merge(c);
  WeightedRobustAccumulator right = b;
  (void)right.merge(c);
  WeightedRobustAccumulator combined = a;
  (void)combined.merge(right);

  const auto left_result = left.result();
  const auto combined_result = combined.result();
  check(same_bits(left_result.location, combined_result.location),
        "merge is associative for location");
  check(same_bits(left_result.scale, combined_result.scale),
        "merge is associative for scale");
}

void test_weighted_reference_values() {
  const std::vector<double> values = {-4.0, -1.5, 0.0, 2.5, 9.0};
  const std::vector<double> weights = {0.5, 2.0, 3.0, 1.25, 0.75};
  long double total_weight = 0.0L;
  long double first_moment = 0.0L;
  long double second_moment = 0.0L;
  for (std::size_t i = 0; i < values.size(); ++i) {
    total_weight += weights[i];
    first_moment += weights[i] * values[i];
    second_moment += weights[i] * values[i] * values[i];
  }
  const long double mean = first_moment / total_weight;
  const long double variance =
      second_moment / total_weight - mean * mean;

  const auto result = build(values, weights).result();
  check(close_to(result.location, static_cast<double>(mean), 1.0e-14,
                 1.0e-14),
        "weighted location matches reference");
  check(close_to(result.variance, static_cast<double>(variance), 1.0e-14,
                 1.0e-14),
        "weighted variance matches reference");
  check(close_to(result.scale, std::sqrt(static_cast<double>(variance)),
                 1.0e-14, 1.0e-14),
        "weighted scale matches reference");
  check(close_to(result.total_weight, 7.5, 0.0),
        "total weight matches reference");
}

void test_billion_scale_offset_does_not_collapse() {
  WeightedRobustAccumulator accumulator;
  constexpr double kBias = 1.0e9;
  for (int i = 0; i < 100000; ++i) {
    const double value = kBias + 0.001 * static_cast<double>(i % 1000);
    (void)accumulator.add(value);
  }
  const auto result = accumulator.result();
  check(result.diagnostics.usable(), "large-offset stream remains usable");
  check(std::isfinite(result.location), "large-offset location is finite");
  check(std::isfinite(result.scale), "large-offset scale is finite");
  check(result.scale > 0.02 && result.scale < 0.4,
        "large-offset scale is not collapsed or inflated",
        std::to_string(result.scale));
  check(result.variance > 0.0, "large-offset variance is positive");
}

void test_bounded_memory_and_million_updates() {
  static_assert(sizeof(WeightedRobustAccumulator) <= 32 * 1024,
                "accumulator state must remain small and fixed-size");
  static_assert(std::is_trivially_copyable_v<WeightedRobustAccumulator>,
                "accumulator must be copyable without heap ownership");

  WeightedRobustAccumulator accumulator;
  std::uint64_t state = 0x123456789abcdef0ULL;
  constexpr std::uint64_t kCount = 1000000;
  for (std::uint64_t i = 0; i < kCount; ++i) {
    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    const double sign = (state >> 63) == 0 ? 1.0 : -1.0;
    const double value =
        1.0e9 + sign * static_cast<double>(state & 0xffffU) / 65536.0;
    (void)accumulator.add(value, 0.5 + static_cast<double>((i % 7) + 1) / 7.0);
  }
  const auto result = accumulator.result();
  check(result.count == kCount, "million-update count is exact");
  check(result.diagnostics.usable(), "million-update state is usable");
  check(std::isfinite(result.location), "million-update location is finite");
  check(std::isfinite(result.scale), "million-update scale is finite");
  check(result.scale > 0.5 && result.scale < 2.0,
        "million-update scale is stable",
        std::to_string(result.scale));
}

void test_extreme_finite_values() {
  const double maximum = std::numeric_limits<double>::max();
  WeightedRobustAccumulator accumulator;
  check(accumulator.add(maximum), "DBL_MAX is accepted");
  check(accumulator.add(-maximum), "negative DBL_MAX is accepted");
  const auto result = accumulator.result();
  check(result.diagnostics.usable(),
        "opposite DBL_MAX values do not corrupt state");
  check(result.location == 0.0, "symmetric DBL_MAX location is zero");
  check(std::isinf(result.variance), "unrepresentable variance is infinity");
  check(result.scale == maximum,
        "scale is computed without overflowing through variance");

  WeightedRobustAccumulator tiny;
  check(tiny.add(0.0), "zero is accepted in tiny-scale stream");
  check(tiny.add(1.0e-300), "tiny finite value is accepted");
  const auto tiny_result = tiny.result();
  check(tiny_result.variance == 0.0,
        "tiny variance may underflow as a standalone binary64 value");
  check(close_to(tiny_result.scale, 5.0e-301, 0.0, 1.0e-14),
        "tiny scale is computed without squaring underflow");
}

}  // namespace

int main() {
  std::cout << std::setprecision(17);
  test_empty_and_degenerate_states();
  test_translation_and_scale();
  test_permutation_and_merge();
  test_weighted_reference_values();
  test_billion_scale_offset_does_not_collapse();
  test_bounded_memory_and_million_updates();
  test_extreme_finite_values();

  if (failures != 0) {
    std::cerr << failures << " test(s) failed\n";
    return 1;
  }
  std::cout << "All robust statistics tests passed\n";
  return 0;
}
