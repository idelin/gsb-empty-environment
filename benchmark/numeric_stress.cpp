#include "gsb/weighted_moments.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <utility>
#include <vector>

using gsb::WeightedMoments;
struct Record {
  double x;
  double w;
};

static double rel_err(double a, double b) {
  return std::fabs(a - b) / std::max({1.0, std::fabs(a), std::fabs(b)});
}

static WeightedMoments sequential(const std::vector<Record>& records) {
  WeightedMoments moments;
  for (const Record& record : records) {
    moments.update(record.x, record.w);
  }
  return moments;
}

static WeightedMoments random_tree(std::vector<WeightedMoments> states,
                                  std::mt19937_64& rng) {
  while (states.size() > 1) {
    std::vector<WeightedMoments> next;
    next.reserve((states.size() + 1) / 2);
    for (std::size_t i = 0; i + 1 < states.size(); i += 2) {
      if (rng() & 1ULL) {
        states[i].merge(states[i + 1]);
        next.push_back(std::move(states[i]));
      } else {
        next.push_back(states[i + 1].merged_with(states[i]));
      }
    }
    if (states.size() % 2 == 1) {
      next.push_back(std::move(states.back()));
    }
    states.swap(next);
  }
  return std::move(states.front());
}

int main() {
  std::mt19937_64 rng(777);
  double max_shift_var = 0.0;
  double max_shift_skew = 0.0;
  double max_shift_kurt = 0.0;
  double max_scale_skew = 0.0;
  double max_scale_kurt = 0.0;
  double max_tree_var = 0.0;
  double max_tree_skew = 0.0;
  double max_tree_kurt = 0.0;

  for (int case_index = 0; case_index < 40; ++case_index) {
    const std::size_t n = 2000 + (rng() % 20000);
    std::uniform_real_distribution<double> xdist(-500.0, 500.0);
    std::uniform_real_distribution<double> wdist(0.01, 500.0);
    std::vector<Record> records(n);
    for (Record& record : records) {
      record.x = xdist(rng);
      record.w = wdist(rng);
    }
    const auto base = sequential(records).snapshot();

    std::vector<Record> shifted = records;
    for (Record& record : shifted) {
      record.x += 1.0e9;
    }
    const auto shifted_snapshot = sequential(shifted).snapshot();
    max_shift_var = std::max(max_shift_var,
                             rel_err(shifted_snapshot.variance, base.variance));
    max_shift_skew = std::max(
        max_shift_skew, rel_err(shifted_snapshot.skewness, base.skewness));
    max_shift_kurt = std::max(
        max_shift_kurt,
        rel_err(shifted_snapshot.excess_kurtosis, base.excess_kurtosis));

    for (double factor : {2.0, 0.5, 1.0e8, 1.0e-8}) {
      std::vector<Record> scaled = records;
      for (Record& record : scaled) {
        record.x *= factor;
      }
      const auto scaled_snapshot = sequential(scaled).snapshot();
      max_scale_skew = std::max(
          max_scale_skew, rel_err(scaled_snapshot.skewness, base.skewness));
      max_scale_kurt = std::max(
          max_scale_kurt,
          rel_err(scaled_snapshot.excess_kurtosis, base.excess_kurtosis));
      if (rel_err(scaled_snapshot.variance,
                  factor * factor * base.variance) > 1.0e-10) {
        std::printf("scale variance failure case=%d factor=%g err=%g\n",
                    case_index, factor,
                    rel_err(scaled_snapshot.variance,
                            factor * factor * base.variance));
        return 1;
      }
    }

    std::vector<WeightedMoments> states;
    std::size_t position = 0;
    while (position < n) {
      const std::size_t chunk = 1 + rng() % 512;
      const std::size_t end = std::min(n, position + chunk);
      WeightedMoments state;
      for (std::size_t i = position; i < end; ++i) {
        state.update(records[i].x, records[i].w);
      }
      states.push_back(std::move(state));
      position = end;
    }
    const auto tree_snapshot = random_tree(std::move(states), rng).snapshot();
    max_tree_var =
        std::max(max_tree_var, rel_err(tree_snapshot.variance, base.variance));
    max_tree_skew = std::max(
        max_tree_skew, rel_err(tree_snapshot.skewness, base.skewness));
    max_tree_kurt = std::max(
        max_tree_kurt,
        rel_err(tree_snapshot.excess_kurtosis, base.excess_kurtosis));

    const std::string text = sequential(records).serialize();
    const auto restored = WeightedMoments::deserialize(text);
    if (!restored.has_value()) {
      std::printf("deserialize failure case=%d\n", case_index);
      return 1;
    }
    const auto restored_snapshot = restored->snapshot();
    if (rel_err(restored_snapshot.variance, base.variance) > 1.0e-12 ||
        rel_err(restored_snapshot.skewness, base.skewness) > 1.0e-12 ||
        rel_err(restored_snapshot.excess_kurtosis, base.excess_kurtosis) >
            1.0e-12) {
      std::printf("serialization mismatch case=%d\n", case_index);
      return 1;
    }
  }

  std::printf("max shift errors: var=%.3e skew=%.3e kurt=%.3e\n",
              max_shift_var, max_shift_skew, max_shift_kurt);
  std::printf("max scale shape errors: skew=%.3e kurt=%.3e\n",
              max_scale_skew, max_scale_kurt);
  std::printf("max tree errors: var=%.3e skew=%.3e kurt=%.3e\n",
              max_tree_var, max_tree_skew, max_tree_kurt);
  const bool passed = max_shift_var < 1.0e-10 && max_shift_skew < 1.0e-10 &&
                      max_shift_kurt < 1.0e-10 && max_tree_var < 1.0e-10 &&
                      max_tree_skew < 1.0e-10 && max_tree_kurt < 1.0e-10;
  std::printf(passed ? "numeric stress passed\n" : "numeric stress failed\n");
  return passed ? 0 : 1;
}
