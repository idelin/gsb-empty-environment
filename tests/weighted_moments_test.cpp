#include "gsb/weighted_moments.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <random>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void fail(const char* expression, const char* file, int line) {
  std::fprintf(stderr, "CHECK failed: %s (%s:%d)\n", expression, file, line);
  ++g_failures;
}

#define CHECK(condition)                                                  \
  do {                                                                    \
    if (!(condition)) {                                                  \
      fail(#condition, __FILE__, __LINE__);                              \
    }                                                                     \
  } while (false)

bool close_abs(double actual, double expected, double tolerance) {
  if (!std::isfinite(actual)) {
    return false;
  }
  return std::fabs(actual - expected) <= tolerance;
}

bool close_rel(double actual, double expected, double tolerance) {
  if (!std::isfinite(actual)) {
    return false;
  }
  const double scale = std::max({1.0, std::fabs(actual), std::fabs(expected)});
  return std::fabs(actual - expected) / scale <= tolerance;
}

struct Record {
  double value;
  double weight;
};

double close_rel_error(double actual, double expected);

gsb::WeightedMoments build_sequential(const std::vector<Record>& records) {
  gsb::WeightedMoments moments;
  for (const Record& record : records) {
    moments.update(record.value, record.weight);
  }
  return moments;
}

gsb::WeightedMoments merge_balanced(const std::vector<gsb::WeightedMoments>& states,
                                    std::size_t left, std::size_t right) {
  if (right - left == 1) {
    return states[left];
  }
  const std::size_t middle = left + (right - left) / 2;
  gsb::WeightedMoments merged =
      merge_balanced(states, left, middle);
  merged.merge(merge_balanced(states, middle, right));
  return merged;
}

gsb::WeightedMoments merge_left_fold(
    const std::vector<gsb::WeightedMoments>& states) {
  gsb::WeightedMoments merged;
  for (const auto& state : states) {
    merged.merge(state);
  }
  return merged;
}

gsb::WeightedMoments merge_right_fold(
    const std::vector<gsb::WeightedMoments>& states) {
  gsb::WeightedMoments merged;
  for (std::size_t index = states.size(); index > 0; --index) {
    merged.merge(states[index - 1]);
  }
  return merged;
}

std::vector<gsb::WeightedMoments> shard_states(const std::vector<Record>& records,
                                               const std::vector<std::size_t>& cuts) {
  std::vector<gsb::WeightedMoments> states;
  std::size_t begin = 0;
  for (std::size_t cut : cuts) {
    gsb::WeightedMoments state;
    for (std::size_t i = begin; i < cut; ++i) {
      state.update(records[i].value, records[i].weight);
    }
    states.push_back(state);
    begin = cut;
  }
  gsb::WeightedMoments last;
  for (std::size_t i = begin; i < records.size(); ++i) {
    last.update(records[i].value, records[i].weight);
  }
  states.push_back(last);
  return states;
}

void test_known_weighted_moments() {
  gsb::WeightedMoments moments;
  const std::vector<Record> records = {
      {0.0, 1.0}, {1.0, 2.0}, {2.0, 3.0}, {3.0, 4.0}};
  for (const auto& record : records) {
    moments.update(record.value, record.weight);
  }
  const auto s = moments.snapshot();
  CHECK(s.status == gsb::MomentStatus::Ok);
  CHECK(s.record_count == 4);
  CHECK(close_abs(s.total_weight, 10.0, 1e-15));
  CHECK(close_abs(s.mean, 2.0, 1e-15));
  CHECK(close_abs(s.variance, 1.0, 1e-14));
  CHECK(close_abs(s.standard_deviation, 1.0, 1e-14));
  CHECK(close_abs(s.skewness, -0.6, 1e-14));
  CHECK(close_abs(s.excess_kurtosis, -0.8, 1e-14));

  gsb::WeightedMoments batch;
  const double values[] = {0.0, 1.0, 2.0, 3.0};
  const double weights[] = {1.0, 2.0, 3.0, 4.0};
  const auto result = batch.update_batch(values, weights, 4);
  CHECK(result.all_accepted());
  CHECK(close_abs(batch.skewness(), -0.6, 1e-14));
  CHECK(close_abs(batch.excess_kurtosis(), -0.8, 1e-14));
}

void test_degenerate_and_invalid_inputs() {
  gsb::WeightedMoments constant;
  constant.update(42.0, 1.0);
  constant.update(42.0, 2.0);
  constant.update(42.0, 0.0);
  constant.update(42.0, -1.0);
  constant.update(std::numeric_limits<double>::infinity(), 1.0);
  constant.update(42.0, std::numeric_limits<double>::infinity());
  constant.update(std::numeric_limits<double>::quiet_NaN(), 1.0);
  constant.update(42.0, std::numeric_limits<double>::quiet_NaN());

  const auto s = constant.snapshot();
  CHECK(s.status == gsb::MomentStatus::Degenerate);
  CHECK(s.record_count == 2);
  CHECK(s.zero_weight_records == 1);
  CHECK(s.negative_weight_records == 1);
  CHECK(s.non_finite_records == 4);
  CHECK(close_abs(s.mean, 42.0, 1e-12));
  CHECK(s.variance == 0.0);
  CHECK(s.standard_deviation == 0.0);
  CHECK(s.skewness == 0.0);
  CHECK(s.excess_kurtosis == 0.0);

  gsb::WeightedMoments invalid_only;
  CHECK(invalid_only.snapshot().status == gsb::MomentStatus::Empty);
  invalid_only.update(1.0, 0.0);
  invalid_only.update(1.0, -2.0);
  invalid_only.update(std::nan(""), 1.0);
  invalid_only.update(1.0, std::nan(""));
  const auto empty = invalid_only.snapshot();
  CHECK(empty.status == gsb::MomentStatus::Empty);
  CHECK(empty.record_count == 0);
  CHECK(empty.zero_weight_records == 1);
  CHECK(empty.negative_weight_records == 1);
  CHECK(empty.non_finite_records == 2);
  CHECK(empty.mean == 0.0);
  CHECK(empty.variance == 0.0);

  gsb::WeightedMoments single;
  single.update(-123.5, 1e300);
  const auto one = single.snapshot();
  CHECK(one.status == gsb::MomentStatus::Degenerate);
  CHECK(close_abs(one.mean, -123.5, 1e-12));
  CHECK(one.variance == 0.0);
  CHECK(one.skewness == 0.0);
  CHECK(one.excess_kurtosis == 0.0);

  gsb::WeightedMoments good;
  good.update(1.0, 1.0);
  gsb::WeightedMoments rejection_shard;
  rejection_shard.update(1.0, 0.0);
  rejection_shard.update(1.0, -1.0);
  rejection_shard.update(std::numeric_limits<double>::quiet_NaN(), 1.0);
  good.merge(rejection_shard);
  const auto merged_invalid_counts = good.snapshot();
  CHECK(merged_invalid_counts.record_count == 1);
  CHECK(merged_invalid_counts.zero_weight_records == 1);
  CHECK(merged_invalid_counts.negative_weight_records == 1);
  CHECK(merged_invalid_counts.non_finite_records == 1);
  CHECK(merged_invalid_counts.status == gsb::MomentStatus::Degenerate);

  gsb::WeightedMoments rejection_only;
  rejection_only.update(1.0, 0.0);
  rejection_only.update(1.0, -2.0);
  gsb::WeightedMoments valid_shard;
  valid_shard.update(2.0, 1.0);
  rejection_only.merge(valid_shard);
  const auto promoted = rejection_only.snapshot();
  CHECK(promoted.record_count == 1);
  CHECK(promoted.zero_weight_records == 1);
  CHECK(promoted.negative_weight_records == 1);
  CHECK(close_abs(promoted.mean, 2.0, 1e-15));

  gsb::WeightedMoments empty_a;
  empty_a.update(1.0, 0.0);
  gsb::WeightedMoments empty_b;
  empty_b.update(1.0, -1.0);
  empty_a.merge(empty_b);
  CHECK(empty_a.snapshot().status == gsb::MomentStatus::Empty);
  CHECK(empty_a.snapshot().zero_weight_records == 1);
  CHECK(empty_a.snapshot().negative_weight_records == 1);
}

std::vector<Record> make_translation_records() {
  std::mt19937_64 rng(20261210);
  std::uniform_int_distribution<int> value_distribution(-2000, 2000);
  std::uniform_real_distribution<double> weight_distribution(0.1, 100.0);
  std::vector<Record> records;
  records.reserve(6000);
  for (int i = 0; i < 6000; ++i) {
    records.push_back({static_cast<double>(value_distribution(rng)),
                       weight_distribution(rng)});
  }
  return records;
}

void test_constant_translation() {
  const auto records = make_translation_records();
  const auto base = build_sequential(records);
  constexpr double shift = 1'000'000'000.0;
  std::vector<Record> shifted;
  shifted.reserve(records.size());
  for (const Record& record : records) {
    shifted.push_back({record.value + shift, record.weight});
  }
  const auto shifted_moments = build_sequential(shifted);
  const auto b = base.snapshot();
  const auto s = shifted_moments.snapshot();

  const double mean_shift_error =
      std::fabs((s.mean - b.mean) - shift);
  std::printf("translation: mean_shift_error=%.3e var_rel=%.3e skew_rel=%.3e "
              "kurt_rel=%.3e\n",
              mean_shift_error,
              std::fabs(s.variance - b.variance) / b.variance,
              std::fabs(s.skewness - b.skewness) /
                  std::max(1.0, std::fabs(b.skewness)),
              std::fabs(s.excess_kurtosis - b.excess_kurtosis) /
                  std::max(1.0, std::fabs(b.excess_kurtosis)));
  CHECK(mean_shift_error < 2.0e-6);
  CHECK(close_rel(s.variance, b.variance, 1.0e-11));
  CHECK(close_rel(s.skewness, b.skewness, 1.0e-11));
  CHECK(close_rel(s.excess_kurtosis, b.excess_kurtosis, 1.0e-11));
}

void test_positive_scaling() {
  const std::vector<Record> records = {
      {1.0, 1.0}, {2.0, 2.0}, {3.0, 1.0}, {5.0, 3.0},
      {8.0, 2.0}, {13.0, 4.0}, {21.0, 1.0}, {-4.0, 2.0}};
  const auto base = build_sequential(records);
  const auto b = base.snapshot();
  const double factors[] = {2.0, 0.25, 1.0e12, 1.0e-12, 1.0e150, 1.0e-150};
  for (double factor : factors) {
    std::vector<Record> scaled;
    scaled.reserve(records.size());
    for (const Record& record : records) {
      scaled.push_back({record.value * factor, record.weight});
    }
    const auto m = build_sequential(scaled).snapshot();
    CHECK(std::isfinite(m.mean));
    CHECK(std::isfinite(m.variance));
    CHECK(std::isfinite(m.standard_deviation));
    CHECK(std::isfinite(m.skewness));
    CHECK(std::isfinite(m.excess_kurtosis));
    CHECK(close_rel(m.mean, factor * b.mean, 1.0e-11));
    CHECK(close_rel(m.standard_deviation, std::fabs(factor) * b.standard_deviation,
                    1.0e-11));
    CHECK(close_rel(m.variance, factor * factor * b.variance, 1.0e-11));
    CHECK(close_rel(m.skewness, b.skewness, 1.0e-11));
    CHECK(close_rel(m.excess_kurtosis, b.excess_kurtosis, 1.0e-11));
  }
}

void test_permutation_and_tree_merge() {
  std::mt19937_64 rng(987654321);
  std::uniform_real_distribution<double> value_distribution(-30.0, 30.0);
  std::uniform_real_distribution<double> weight_distribution(0.01, 1000.0);
  std::vector<Record> records;
  records.reserve(2400);
  for (int i = 0; i < 2400; ++i) {
    double value = value_distribution(rng);
    if (i % 17 == 0) {
      value += 1.0e9;
    }
    records.push_back({value, weight_distribution(rng)});
  }
  const auto reference = build_sequential(records).snapshot();

  const std::vector<std::vector<std::size_t>> cut_sets = {
      {}, {1}, {2}, {3}, {7}, {16}, {64}, {127}, {1, 2, 3, 5, 8, 13, 21},
      {100, 300, 900, 1500, 2100}};
  double worst_variance = 0.0;
  double worst_skew = 0.0;
  double worst_kurt = 0.0;
  for (const auto& cuts : cut_sets) {
    auto states = shard_states(records, cuts);
    const auto balanced = merge_balanced(states, 0, states.size()).snapshot();
    const auto left = merge_left_fold(states).snapshot();
    const auto right = merge_right_fold(states).snapshot();
    for (const auto* candidate : {&balanced, &left, &right}) {
      worst_variance = std::max(worst_variance,
                               close_rel_error(candidate->variance, reference.variance));
      worst_skew = std::max(worst_skew,
                            close_rel_error(candidate->skewness, reference.skewness));
      worst_kurt = std::max(
          worst_kurt, close_rel_error(candidate->excess_kurtosis,
                                      reference.excess_kurtosis));
      CHECK(close_rel(candidate->variance, reference.variance, 1.0e-11));
      CHECK(close_rel(candidate->mean, reference.mean, 1.0e-11));
      CHECK(close_rel(candidate->skewness, reference.skewness, 1.0e-10));
      CHECK(close_rel(candidate->excess_kurtosis, reference.excess_kurtosis,
                      1.0e-10));
    }
  }

  std::vector<Record> permuted = records;
  std::shuffle(permuted.begin(), permuted.end(), rng);
  auto permuted_states = shard_states(permuted, {37, 250, 1000, 1800});
  const auto permuted_merged = merge_balanced(
      permuted_states, 0, permuted_states.size()).snapshot();
  CHECK(close_rel(permuted_merged.variance, reference.variance, 1.0e-10));
  CHECK(close_rel(permuted_merged.skewness, reference.skewness, 1.0e-10));
  CHECK(close_rel(permuted_merged.excess_kurtosis, reference.excess_kurtosis,
                  1.0e-10));
  std::printf("tree merge worst relative errors: variance=%.3e skew=%.3e kurt=%.3e\n",
              worst_variance, worst_skew, worst_kurt);
}

double close_rel_error(double actual, double expected) {
  const double scale = std::max({1.0, std::fabs(actual), std::fabs(expected)});
  return std::fabs(actual - expected) / scale;
}

void test_extreme_exponents() {
  const std::vector<Record> records = {
      {1.0e-150, 1.0e150},
      {1.0e150, 1.0e-150},
      {-1.0e150, 1.0e-150},
      {-1.0e-150, 1.0e150},
      {1.0e-149, 1.0e149},
      {-1.0e149, 1.0e149}};
  const auto direct = build_sequential(records);
  const auto s = direct.snapshot();
  std::printf("extreme direct: status=%d W=%g mean=%g var=%g sd=%g skew=%g kurt=%g\n",
              static_cast<int>(s.status), s.total_weight, s.mean, s.variance,
              s.standard_deviation, s.skewness, s.excess_kurtosis);
  CHECK(s.status == gsb::MomentStatus::Ok);
  CHECK(std::isfinite(s.total_weight));
  CHECK(std::isfinite(s.mean));
  CHECK(std::isfinite(s.variance));
  CHECK(std::isfinite(s.standard_deviation));
  CHECK(std::isfinite(s.skewness));
  CHECK(std::isfinite(s.excess_kurtosis));
  CHECK(s.variance > 0.0);

  std::vector<gsb::WeightedMoments> shards;
  for (std::size_t i = 0; i < records.size(); ++i) {
    gsb::WeightedMoments shard;
    shard.update(records[i].value, records[i].weight);
    shards.push_back(shard);
  }
  gsb::WeightedMoments tree = merge_balanced(shards, 0, shards.size());
  const auto t = tree.snapshot();
  CHECK(std::isfinite(t.variance));
  CHECK(close_rel(t.variance, s.variance, 1.0e-12));
  CHECK(close_rel(t.skewness, s.skewness, 1.0e-12));
  CHECK(close_rel(t.excess_kurtosis, s.excess_kurtosis, 1.0e-12));

  gsb::WeightedMoments wide;
  for (double exponent = -150.0; exponent <= 150.0; exponent += 10.0) {
    const double magnitude = std::pow(10.0, exponent);
    wide.update(magnitude, magnitude >= 1.0 ? 1.0 / magnitude : magnitude);
    wide.update(-magnitude, magnitude >= 1.0 ? 1.0 / magnitude : magnitude);
  }
  const auto w = wide.snapshot();
  CHECK(w.status == gsb::MomentStatus::Ok);
  CHECK(std::isfinite(w.variance) && std::isfinite(w.skewness) &&
        std::isfinite(w.excess_kurtosis));
  CHECK(w.variance > 0.0);
}

void test_serialization_roundtrip() {
  const auto original = build_sequential(
      std::vector<Record>{{1.0, 2.0}, {2.0, 3.0}, {4.0, 1.0}, {8.0, 4.0}});
  const std::string text = original.serialize();
  CHECK(text.rfind("GSB-WEIGHTED-MOMENTS/1", 0) == 0);
  const auto restored = gsb::WeightedMoments::deserialize(text);
  CHECK(restored.has_value());
  if (restored.has_value()) {
    const auto a = original.snapshot();
    const auto b = restored->snapshot();
    CHECK(a.record_count == b.record_count);
    CHECK(close_abs(a.total_weight, b.total_weight, 1e-15));
    CHECK(close_abs(a.mean, b.mean, 1e-15));
    CHECK(close_abs(a.variance, b.variance, 1e-15));
    CHECK(close_abs(a.skewness, b.skewness, 1e-15));
    CHECK(close_abs(a.excess_kurtosis, b.excess_kurtosis, 1e-15));

    gsb::WeightedMoments combined = original.merged_with(*restored);
    gsb::WeightedMoments twice;
    twice.merge(original);
    twice.merge(original);
    const auto c = combined.snapshot();
    const auto d = twice.snapshot();
    CHECK(close_rel(c.variance, d.variance, 1e-14));
    CHECK(close_rel(c.skewness, d.skewness, 1e-14));
    CHECK(close_rel(c.excess_kurtosis, d.excess_kurtosis, 1e-14));
  }
  CHECK(!gsb::WeightedMoments::deserialize("not a state\nEND\n").has_value());
  const auto minimal_empty =
      gsb::WeightedMoments::deserialize("GSB-WEIGHTED-MOMENTS/1\nEND\n");
  CHECK(minimal_empty.has_value());
  if (minimal_empty.has_value()) {
    CHECK(minimal_empty->snapshot().status == gsb::MomentStatus::Empty);
  }
}

void test_batch_and_range_api() {
  const double values[] = {1.0, 2.0, 3.0, 4.0};
  gsb::WeightedMoments batch;
  const auto result = batch.update_batch(values, 4);
  CHECK(result.input_count == 4);
  CHECK(result.accepted == 4);
  CHECK(close_abs(batch.mean(), 2.5, 1e-15));
  CHECK(close_abs(batch.variance(), 1.25, 1e-14));

  std::vector<double> v = {10.0, 20.0, 30.0};
  std::vector<double> w = {1.0, 1.0, 1.0};
  gsb::WeightedMoments range;
  const auto range_result = range.update_range(v.begin(), v.end(), w.begin());
  CHECK(range_result.accepted == 3);
  CHECK(close_abs(range.mean(), 20.0, 1e-15));
  CHECK(close_abs(range.variance(), 200.0 / 3.0, 1e-14));
}

}  // namespace

int main() {
  test_known_weighted_moments();
  test_degenerate_and_invalid_inputs();
  test_constant_translation();
  test_positive_scaling();
  test_permutation_and_tree_merge();
  test_extreme_exponents();
  test_serialization_roundtrip();
  test_batch_and_range_api();

  if (g_failures == 0) {
    std::printf("all weighted moments tests passed\n");
    return 0;
  }
  std::fprintf(stderr, "%d check(s) failed\n", g_failures);
  return 1;
}
