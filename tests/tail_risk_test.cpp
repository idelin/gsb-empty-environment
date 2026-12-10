#include "tail_risk/tail_risk.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>
#include <vector>

using namespace tail_risk;

namespace {

int g_failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::printf("FAIL %s:%d: %s\n", __FILE__, line, expression);
        ++g_failures;
    }
}

#define CHECK(condition) check(static_cast<bool>(condition), #condition, __LINE__)

bool close_relative(double actual, double expected, double tolerance) {
    if (!std::isfinite(actual) || !std::isfinite(expected)) return false;
    const double scale = std::max(1.0, std::max(std::abs(actual),
                                              std::abs(expected)));
    return std::abs(actual - expected) <= tolerance * scale;
}

struct ExactTail {
    double quantile;
    double cte;
};

ExactTail exact_weighted_tail(const std::vector<double>& values,
                             const std::vector<double>& weights,
                             double confidence) {
    std::vector<std::pair<double, double>> samples;
    samples.reserve(values.size());
    for (std::size_t i = 0; i < values.size(); ++i)
        samples.emplace_back(values[i], weights[i]);
    std::sort(samples.begin(), samples.end(),
              [](const auto& lhs, const auto& rhs) {
                  if (lhs.first != rhs.first) return lhs.first < rhs.first;
                  return lhs.second < rhs.second;
              });

    long double total = 0.0L;
    for (const auto& sample : samples) total += sample.second;

    long double cumulative = 0.0L;
    std::size_t crossing = samples.size() - 1;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        cumulative += samples[i].second;
        if (cumulative / total >= static_cast<long double>(confidence)) {
            crossing = i;
            break;
        }
    }

    long double tail_weight = 0.0L;
    long double tail_moment = 0.0L;
    for (std::size_t i = crossing; i < samples.size(); ++i) {
        tail_weight += samples[i].second;
        tail_moment += static_cast<long double>(samples[i].first) *
                       static_cast<long double>(samples[i].second);
    }
    return {samples[crossing].first,
            static_cast<double>(tail_moment / tail_weight)};
}

std::vector<double> make_values(std::size_t count, std::uint64_t seed,
                                 int distribution) {
    std::mt19937_64 rng(seed);
    std::vector<double> values(count);
    if (distribution == 0) {
        std::normal_distribution<double> distribution_value(0.0, 100.0);
        for (double& value : values) value = distribution_value(rng);
    } else if (distribution == 1) {
        std::exponential_distribution<double> distribution_value(1.0);
        for (double& value : values) value = distribution_value(rng);
    } else {
        std::uniform_real_distribution<double> uniform(0.0, 1.0);
        for (double& value : values)
            value = std::pow(1.0 - uniform(rng), -1.0 / 1.5);
    }
    return values;
}

std::vector<double> make_weights(std::size_t count, std::uint64_t seed,
                                 double low_exponent, double high_exponent) {
    std::mt19937_64 rng(seed);
    std::uniform_real_distribution<double> exponent(low_exponent,
                                                     high_exponent);
    std::vector<double> weights(count);
    for (double& weight : weights)
        weight = std::pow(10.0, exponent(rng));
    return weights;
}

TailRiskEstimate require_estimate(const TailRiskSketch& sketch, double p) {
    Result<TailRiskEstimate> result = sketch.tail_risk(p);
    CHECK(result.ok());
    return result.value();
}

void test_structured_errors() {
    TailRiskSketch sketch;
    CHECK(sketch.update(1.0, 0.0).code() == ErrorCode::InvalidWeight);
    CHECK(sketch.update(1.0, -2.0).code() == ErrorCode::InvalidWeight);
    CHECK(sketch.update(1.0, std::numeric_limits<double>::infinity())
              .code() == ErrorCode::InvalidWeight);
    CHECK(sketch.update(std::numeric_limits<double>::quiet_NaN(), 1.0)
              .code() == ErrorCode::NonFiniteValue);
    CHECK(sketch.update(std::numeric_limits<double>::infinity(), 1.0)
              .code() == ErrorCode::NonFiniteValue);
    CHECK(sketch.sample_count() == 0);

    CHECK(sketch.tail_risk(0.0).code() == ErrorCode::InvalidConfidence);
    CHECK(sketch.tail_risk(1.0).code() == ErrorCode::InvalidConfidence);
    CHECK(sketch.tail_risk(-0.1).code() == ErrorCode::InvalidConfidence);
    CHECK(sketch.tail_risk(std::numeric_limits<double>::quiet_NaN())
              .code() == ErrorCode::InvalidConfidence);
    CHECK(sketch.tail_risk(0.999).code() == ErrorCode::EmptyState);

    const double values[2] = {1.0, 2.0};
    const double weights[2] = {1.0, 1.0};
    CHECK(sketch.update_batch(nullptr, weights, 2).code() ==
          ErrorCode::InvalidArgument);
    CHECK(sketch.update_batch(values, nullptr, 2).code() ==
          ErrorCode::InvalidArgument);
    std::vector<double> bad_weights{1.0};
    CHECK(sketch.update_batch(std::vector<double>{1.0, 2.0}, bad_weights)
              .code() == ErrorCode::InvalidArgument);

    std::vector<std::uint8_t> garbage(32, 0x5a);
    CHECK(TailRiskSketch::deserialize(garbage).code() ==
          ErrorCode::InvalidSerialization);
    CHECK(TailRiskSketch::deserialize(nullptr, 0).code() ==
          ErrorCode::InvalidSerialization);
}

void test_exact_archive_and_affine_invariants() {
    constexpr std::size_t n = 5000;
    const std::vector<double> base = make_values(n, 101, 1);
    const std::vector<double> weights(n, 1.0);

    TailRiskSketch base_sketch;
    CHECK(base_sketch.update_batch(base, weights).ok());
    CHECK(base_sketch.flush().ok());
    CHECK(base_sketch.archive_count() == n);

    const double levels[] = {0.01, 0.5, 0.9, 0.99, 0.999, 0.9999};
    for (double p : levels) {
        const ExactTail exact = exact_weighted_tail(base, weights, p);
        const TailRiskEstimate estimate = require_estimate(base_sketch, p);
        CHECK(estimate.conditional_tail_expectation >= estimate.quantile);
        CHECK(close_relative(estimate.quantile, exact.quantile, 1e-12));
        CHECK(close_relative(estimate.conditional_tail_expectation,
                             exact.cte, 1e-12));
    }

    std::vector<double> shifted(n);
    std::vector<double> scaled(n);
    for (std::size_t i = 0; i < n; ++i) {
        shifted[i] = base[i] + 1.0e9;
        scaled[i] = base[i] * 2.5;
    }
    TailRiskSketch shifted_sketch;
    TailRiskSketch scaled_sketch;
    TailRiskSketch affine_sketch;
    CHECK(shifted_sketch.update_batch(shifted, weights).ok());
    CHECK(scaled_sketch.update_batch(scaled, weights).ok());
    CHECK(affine_sketch.update_batch(base, weights).ok());
    CHECK(shifted_sketch.flush().ok());
    CHECK(scaled_sketch.flush().ok());
    CHECK(affine_sketch.flush().ok());
    CHECK(affine_sketch.apply_affine(2.5, 1.0e9).ok());

    for (double p : {0.999, 0.9999}) {
        const TailRiskEstimate base_estimate =
            require_estimate(base_sketch, p);
        const TailRiskEstimate shifted_estimate =
            require_estimate(shifted_sketch, p);
        const TailRiskEstimate scaled_estimate =
            require_estimate(scaled_sketch, p);
        const TailRiskEstimate affine_estimate =
            require_estimate(affine_sketch, p);

        CHECK(shifted_estimate.conditional_tail_expectation >=
              shifted_estimate.quantile);
        CHECK(scaled_estimate.conditional_tail_expectation >=
              scaled_estimate.quantile);
        CHECK(std::abs(shifted_estimate.quantile -
                       (base_estimate.quantile + 1.0e9)) <= 1.0e-5);
        CHECK(std::abs(shifted_estimate.conditional_tail_expectation -
                       (base_estimate.conditional_tail_expectation + 1.0e9))
              <= 1.0e-5);
        CHECK(close_relative(scaled_estimate.quantile,
                             2.5 * base_estimate.quantile, 1e-12));
        CHECK(close_relative(scaled_estimate.conditional_tail_expectation,
                             2.5 * base_estimate.conditional_tail_expectation,
                             1e-12));
        CHECK(std::abs(affine_estimate.quantile -
                       (2.5 * base_estimate.quantile + 1.0e9)) <= 1.0e-5);
        CHECK(std::abs(affine_estimate.conditional_tail_expectation -
                       (2.5 * base_estimate.conditional_tail_expectation +
                        1.0e9)) <= 1.0e-5);
    }
}

void test_batch_matches_single_and_serialization() {
    constexpr std::size_t n = 120000;
    const std::vector<double> values = make_values(n, 202, 0);
    const std::vector<double> weights = make_weights(n, 203, -3.0, 3.0);

    TailRiskSketch batch_sketch(32768);
    CHECK(batch_sketch.update_batch(values, weights).ok());
    CHECK(batch_sketch.flush().ok());

    TailRiskSketch single_sketch(32768);
    for (std::size_t i = 0; i < n; ++i)
        CHECK(single_sketch.update(values[i], weights[i]).ok());
    CHECK(single_sketch.flush().ok());

    const std::vector<std::uint8_t> batch_bytes = batch_sketch.serialize();
    const std::vector<std::uint8_t> single_bytes = single_sketch.serialize();
    CHECK(batch_bytes == single_bytes);

    const Result<TailRiskSketch> restored =
        TailRiskSketch::deserialize(batch_bytes);
    CHECK(restored.ok());
    if (restored.ok()) {
        CHECK(restored.value().sample_count() == n);
        CHECK(restored.value().serialize() == batch_bytes);
        for (double p : {0.999, 0.9999}) {
            const TailRiskEstimate original = require_estimate(batch_sketch, p);
            const TailRiskEstimate restored_estimate =
                require_estimate(restored.value(), p);
            CHECK(restored_estimate.quantile == original.quantile);
            CHECK(restored_estimate.conditional_tail_expectation ==
                  original.conditional_tail_expectation);
        }
    }

    std::vector<std::uint8_t> corrupted = batch_bytes;
    corrupted[corrupted.size() / 2] ^= 0x01;
    CHECK(TailRiskSketch::deserialize(corrupted).code() ==
          ErrorCode::InvalidSerialization);

    TailRiskSketch pending;
    CHECK(pending.update(1.0, 1.0).ok());
    const std::vector<std::uint8_t> pending_bytes = pending.serialize();
    CHECK(TailRiskSketch::deserialize(pending_bytes).ok());
}

void test_shard_topology_accuracy(int distribution, std::uint64_t seed) {
    constexpr std::size_t n = 500000;
    constexpr int shard_count = 8;
    const std::vector<double> values = make_values(n, seed, distribution);
    const std::vector<double> weights =
        distribution == 2 ? std::vector<double>(n, 1.0)
                          : make_weights(n, seed + 1, -2.0, 2.0);

    TailRiskSketch full;
    CHECK(full.update_batch(values, weights).ok());
    CHECK(full.flush().ok());

    TailRiskSketch sequential;
    std::vector<TailRiskSketch> leaves;
    const std::size_t per_shard = n / shard_count;
    for (int shard = 0; shard < shard_count; ++shard) {
        const std::size_t begin = static_cast<std::size_t>(shard) * per_shard;
        const std::size_t end =
            shard + 1 == shard_count ? n : begin + per_shard;
        TailRiskSketch part;
        CHECK(part.update_batch(values.data() + begin,
                                weights.data() + begin, end - begin).ok());
        CHECK(part.flush().ok());
        CHECK(sequential.merge(part).ok());
        leaves.push_back(std::move(part));
    }

    while (leaves.size() > 1) {
        std::vector<TailRiskSketch> next;
        next.reserve((leaves.size() + 1) / 2);
        for (std::size_t i = 0; i < leaves.size(); i += 2) {
            if (i + 1 < leaves.size()) {
                TailRiskSketch node;
                CHECK(node.merge(leaves[i]).ok());
                CHECK(node.merge(leaves[i + 1]).ok());
                next.push_back(std::move(node));
            } else {
                next.push_back(std::move(leaves[i]));
            }
        }
        leaves = std::move(next);
    }
    const TailRiskSketch& tree = leaves.front();

    for (double p : {0.999, 0.9999}) {
        const ExactTail exact = exact_weighted_tail(values, weights, p);
        const TailRiskEstimate full_estimate = require_estimate(full, p);
        const TailRiskEstimate sequential_estimate =
            require_estimate(sequential, p);
        const TailRiskEstimate tree_estimate = require_estimate(tree, p);

        CHECK(full_estimate.conditional_tail_expectation >=
              full_estimate.quantile);
        CHECK(sequential_estimate.conditional_tail_expectation >=
              sequential_estimate.quantile);
        CHECK(tree_estimate.conditional_tail_expectation >=
              tree_estimate.quantile);
        CHECK(close_relative(full_estimate.quantile, exact.quantile, 1e-4));
        CHECK(close_relative(full_estimate.conditional_tail_expectation,
                             exact.cte, 1e-4));
        CHECK(close_relative(sequential_estimate.quantile, exact.quantile,
                             1e-4));
        CHECK(close_relative(sequential_estimate.conditional_tail_expectation,
                             exact.cte, 1e-4));
        CHECK(close_relative(tree_estimate.quantile, exact.quantile, 1e-4));
        CHECK(close_relative(tree_estimate.conditional_tail_expectation,
                             exact.cte, 1e-4));
        CHECK(sequential_estimate.quantile == tree_estimate.quantile);
        CHECK(sequential_estimate.conditional_tail_expectation ==
              tree_estimate.conditional_tail_expectation);
    }
}

void test_extreme_weights_and_bounded_memory() {
    constexpr std::size_t n = 200000;
    std::vector<double> values(n);
    std::mt19937_64 rng(777);
    std::normal_distribution<double> normal(1.0e9, 1000.0);
    std::uniform_real_distribution<double> exponent(-120.0, 120.0);
    std::vector<double> weights(n);
    for (std::size_t i = 0; i < n; ++i) {
        values[i] = normal(rng);
        weights[i] = std::pow(10.0, exponent(rng));
    }

    TailRiskSketch sketch;
    CHECK(sketch.update_batch(values, weights).ok());
    CHECK(sketch.flush().ok());
    for (double p : {0.999, 0.9999}) {
        const TailRiskEstimate estimate = require_estimate(sketch, p);
        CHECK(std::isfinite(estimate.quantile));
        CHECK(std::isfinite(estimate.conditional_tail_expectation));
        CHECK(estimate.conditional_tail_expectation >= estimate.quantile);
    }
    CHECK(sketch.archive_count() <= kDefaultArchiveCapacity);
    CHECK(sketch.segment_count() <= kDefaultCapacity);
    CHECK(sketch.resident_bytes() < 64ULL * 1024ULL * 1024ULL);

    std::vector<double> power_large(n), power_small(n);
    for (std::size_t i = 0; i < n; ++i) {
        power_large[i] = std::ldexp(weights[i], 400);
        power_small[i] = std::ldexp(weights[i], -400);
        CHECK(std::isfinite(power_large[i]));
        CHECK(std::isfinite(power_small[i]));
    }
    TailRiskSketch large_scale;
    TailRiskSketch small_scale;
    CHECK(large_scale.update_batch(values, power_large).ok());
    CHECK(small_scale.update_batch(values, power_small).ok());
    CHECK(large_scale.flush().ok());
    CHECK(small_scale.flush().ok());
    for (double p : {0.999, 0.9999}) {
        const TailRiskEstimate original = require_estimate(sketch, p);
        const TailRiskEstimate large = require_estimate(large_scale, p);
        const TailRiskEstimate small = require_estimate(small_scale, p);
        CHECK(close_relative(large.quantile, original.quantile, 1e-12));
        CHECK(close_relative(large.conditional_tail_expectation,
                             original.conditional_tail_expectation, 1e-12));
        CHECK(close_relative(small.quantile, original.quantile, 1e-12));
        CHECK(close_relative(small.conditional_tail_expectation,
                             original.conditional_tail_expectation, 1e-12));
    }

    const std::vector<double> unit_weights(n, 1.0);
    std::vector<double> exact_large(n), exact_small(n);
    for (std::size_t i = 0; i < n; ++i) {
        exact_large[i] = std::ldexp(1.0, 400);
        exact_small[i] = std::ldexp(1.0, -400);
    }
    TailRiskSketch unit;
    TailRiskSketch unit_large;
    TailRiskSketch unit_small;
    CHECK(unit.update_batch(values, unit_weights).ok());
    CHECK(unit_large.update_batch(values, exact_large).ok());
    CHECK(unit_small.update_batch(values, exact_small).ok());
    CHECK(unit.flush().ok());
    CHECK(unit_large.flush().ok());
    CHECK(unit_small.flush().ok());
    for (double p : {0.999, 0.9999}) {
        const TailRiskEstimate base = require_estimate(unit, p);
        const TailRiskEstimate large = require_estimate(unit_large, p);
        const TailRiskEstimate small = require_estimate(unit_small, p);
        CHECK(large.quantile == base.quantile);
        CHECK(large.conditional_tail_expectation ==
              base.conditional_tail_expectation);
        CHECK(small.quantile == base.quantile);
        CHECK(small.conditional_tail_expectation ==
              base.conditional_tail_expectation);
    }
}

} // namespace

int main() {
    test_structured_errors();
    test_exact_archive_and_affine_invariants();
    test_batch_matches_single_and_serialization();
    test_shard_topology_accuracy(0, 301);
    test_shard_topology_accuracy(1, 302);
    test_shard_topology_accuracy(2, 303);
    test_extreme_weights_and_bounded_memory();
    if (g_failures == 0) {
        std::printf("tail_risk tests: ALL PASSED\n");
        return 0;
    }
    std::printf("tail_risk tests: %d FAILURES\n", g_failures);
    return 1;
}
