#include "traffic_frequency.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using traffic_audit::FrequencyMetrics;
using traffic_audit::WeightedFrequencyStats;

void require(bool condition, std::string_view message) {
    if (!condition) {
        throw std::runtime_error(std::string(message));
    }
}

bool close_relative(long double actual, long double expected,
                    long double tolerance) {
    if (actual == expected) {
        return true;
    }
    const long double scale =
        std::max(std::abs(actual), std::abs(expected));
    return scale > 0.0L &&
           std::abs(actual - expected) <= tolerance * scale;
}

void require_same_metrics(const FrequencyMetrics& actual,
                          const FrequencyMetrics& expected) {
    require(actual.distinct_keys == expected.distinct_keys,
            "distinct key count differs");
    require(actual.entropy == expected.entropy,
            "entropy differs bitwise");
    require(actual.entropy_bits == expected.entropy_bits,
            "binary entropy differs bitwise");
    require(actual.simpson_dominance == expected.simpson_dominance,
            "Simpson dominance differs bitwise");
    require(actual.gini_simpson_diversity ==
                expected.gini_simpson_diversity,
            "Gini-Simpson diversity differs bitwise");
    require(actual.head_share == expected.head_share,
            "head share differs bitwise");
    require(actual.scaled_total.significand ==
                expected.scaled_total.significand &&
            actual.scaled_total.exponent ==
                expected.scaled_total.exponent,
            "scaled total differs bitwise");
}

void require_valid_metrics(const FrequencyMetrics& metrics) {
    require(metrics.is_finite(), "metrics contain a non-finite value");
    require(metrics.in_probability_range(),
            "probability-like metric is outside [0, 1]");
}

std::uint64_t next_random(std::uint64_t& state) {
    state ^= state << 13U;
    state ^= state >> 7U;
    state ^= state << 17U;
    return state;
}

struct Event {
    std::string key;
    double weight;
};

std::vector<Event> make_extreme_events(std::size_t count,
                                      std::uint64_t seed) {
    std::vector<Event> events;
    events.reserve(count);
    std::uint64_t state = seed;
    for (std::size_t i = 0; i < count; ++i) {
        const std::int64_t exponent =
            static_cast<std::int64_t>(next_random(state) % 665U) - 332;
        const double fraction =
            0.5 + static_cast<double>(next_random(state) % 1000000U) /
                      2000000.0;
        events.push_back({
            "key-" + std::to_string(next_random(state) % 257U),
            std::ldexp(fraction, static_cast<int>(exponent))
        });
    }
    return events;
}

WeightedFrequencyStats build(const std::vector<Event>& events) {
    WeightedFrequencyStats stats;
    for (const Event& event : events) {
        require(stats.add(event.key, event.weight),
                "test input unexpectedly exceeded key capacity");
    }
    return stats;
}

void test_known_two_point_distribution() {
    WeightedFrequencyStats stats;
    require(stats.add("a", 2.0), "add a failed");
    require(stats.add("b", 1.0), "add b failed");

    const FrequencyMetrics metrics = stats.metrics();
    const long double p = 2.0L / 3.0L;
    const long double q = 1.0L / 3.0L;
    const long double expected_entropy =
        -(p * std::log(p) + q * std::log(q));

    require(close_relative(metrics.entropy, expected_entropy, 1e-15L),
            "two-point entropy mismatch");
    require(close_relative(metrics.simpson_dominance,
                           p * p + q * q, 1e-15L),
            "two-point Simpson dominance mismatch");
    require(close_relative(metrics.gini_simpson_diversity,
                           2.0L * p * q, 1e-15L),
            "two-point diversity mismatch");
    require(close_relative(metrics.head_share, p, 1e-15L),
            "two-point head share mismatch");
    require(close_relative(metrics.total_weight, 3.0L, 1e-15L),
            "two-point total mismatch");
    require_valid_metrics(metrics);
}

void test_extreme_weights_do_not_break_ranges() {
    WeightedFrequencyStats stats;
    require(stats.add("huge", 1e100), "add huge failed");
    require(stats.add("tiny", 1e-100), "add tiny failed");
    require(stats.add("tiny-2", 1e-100), "add tiny-2 failed");

    const FrequencyMetrics metrics = stats.metrics();
    require_valid_metrics(metrics);
    require(std::isfinite(static_cast<double>(metrics.total_weight)),
            "finite total became non-finite");

    // The exact pair-share path must retain diversity even though the
    // dominant normalized weight rounds to 1.0 and the true diversity is
    // roughly 2e-200.
    require(metrics.gini_simpson_diversity > 0.0L,
            "tiny diversity underflowed to zero");
    require(metrics.gini_simpson_diversity <= 1.0L,
            "tiny diversity exceeded one");
    require(metrics.head_share <= 1.0L,
            "head share exceeded one");
    require(metrics.entropy >= 0.0L,
            "entropy became negative");
}

void test_degenerate_distribution_is_finite() {
    for (const double weight : {1e-100, 1.0, 1e100}) {
        WeightedFrequencyStats stats;
        require(stats.add("only", weight), "degenerate add failed");
        const FrequencyMetrics metrics = stats.metrics();

        require(metrics.is_finite(),
                "degenerate metrics are non-finite");
        require(metrics.entropy == 0.0L,
                "degenerate entropy is not exactly zero");
        require(metrics.entropy_bits == 0.0L,
                "degenerate binary entropy is not exactly zero");
        require(metrics.simpson_dominance == 1.0L,
                "degenerate dominance is not one");
        require(metrics.gini_simpson_diversity == 0.0L,
                "degenerate diversity is not zero");
        require(metrics.head_share == 1.0L,
                "degenerate head share is not one");
    }

    WeightedFrequencyStats empty;
    const FrequencyMetrics empty_metrics = empty.metrics();
    require(empty_metrics.is_finite(),
            "empty metrics are non-finite");
    require(empty_metrics.entropy == 0.0L,
            "empty entropy is not zero");
    require(empty_metrics.gini_simpson_diversity == 0.0L,
            "empty diversity is not zero");
}

void test_uniform_extreme_weights() {
    constexpr std::size_t key_count = 1024;
    WeightedFrequencyStats stats;
    for (std::size_t i = 0; i < key_count; ++i) {
        require(stats.add("uniform-" + std::to_string(i), 1e-100),
                "uniform add failed");
    }

    const FrequencyMetrics metrics = stats.metrics();
    const long double p = 1.0L / static_cast<long double>(key_count);
    require(close_relative(metrics.entropy,
                           std::log(static_cast<long double>(key_count)),
                           1e-14L),
            "uniform entropy mismatch");
    require(close_relative(metrics.simpson_dominance, p, 1e-14L),
            "uniform dominance mismatch");
    require(close_relative(metrics.gini_simpson_diversity,
                           1.0L - p, 1e-14L),
            "uniform diversity mismatch");
    require(close_relative(metrics.head_share, p, 1e-14L),
            "uniform head share mismatch");
    require_valid_metrics(metrics);
}

void test_power_of_two_scaling_is_bitwise_invariant() {
    const std::vector<Event> base = make_extreme_events(512, 0x123456789ULL);
    const FrequencyMetrics reference = build(base).metrics();

    for (const int scale_exponent : {-300, -37, 0, 81, 250}) {
        std::vector<Event> scaled = base;
        for (Event& event : scaled) {
            event.weight =
                std::ldexp(event.weight, scale_exponent);
        }
        const FrequencyMetrics scaled_metrics = build(scaled).metrics();

        require(scaled_metrics.entropy == reference.entropy,
                "power-of-two scaling changed entropy");
        require(scaled_metrics.gini_simpson_diversity ==
                    reference.gini_simpson_diversity,
                "power-of-two scaling changed diversity");
        require(scaled_metrics.simpson_dominance ==
                    reference.simpson_dominance,
                "power-of-two scaling changed dominance");
        require(scaled_metrics.head_share == reference.head_share,
                "power-of-two scaling changed head share");
    }
}

void test_arbitrary_positive_scaling_is_stable() {
    const std::vector<Event> base = make_extreme_events(512, 0xabcdef123ULL);
    const FrequencyMetrics reference = build(base).metrics();

    for (const double factor : {1e-40, 1e-7, 3.25, 1e7, 1e40}) {
        std::vector<Event> scaled = base;
        for (Event& event : scaled) {
            event.weight *= factor;
        }
        const FrequencyMetrics scaled_metrics = build(scaled).metrics();

        require(close_relative(scaled_metrics.entropy,
                               reference.entropy, 5e-13L),
                "arbitrary scaling changed entropy excessively");
        require(close_relative(scaled_metrics.gini_simpson_diversity,
                               reference.gini_simpson_diversity, 5e-13L),
                "arbitrary scaling changed diversity excessively");
        require(close_relative(scaled_metrics.head_share,
                               reference.head_share, 5e-13L),
                "arbitrary scaling changed head share excessively");
    }
}

void test_permutation_invariance() {
    std::vector<Event> events =
        make_extreme_events(4096, 0x918273645ULL);
    const FrequencyMetrics reference = build(events).metrics();

    std::uint64_t state = 0xfedcba9876543210ULL;
    for (std::size_t i = events.size(); i > 1; --i) {
        const std::size_t j =
            static_cast<std::size_t>(next_random(state) % i);
        std::swap(events[i - 1], events[j]);
    }

    const FrequencyMetrics shuffled = build(events).metrics();
    require_same_metrics(shuffled, reference);
}

void test_shard_merge_and_associativity() {
    const std::vector<Event> events =
        make_extreme_events(8192, 0x0badc0ffeeULL);
    const FrequencyMetrics reference = build(events).metrics();

    std::vector<WeightedFrequencyStats> shards;
    std::size_t begin = 0;
    std::uint64_t state = 0x3141592653589793ULL;
    while (begin < events.size()) {
        const std::size_t remaining = events.size() - begin;
        const std::size_t length =
            std::min<std::size_t>(
                remaining,
                1 + static_cast<std::size_t>(next_random(state) % 97U));
        WeightedFrequencyStats shard;
        for (std::size_t i = 0; i < length; ++i) {
            const Event& event = events[begin + i];
            require(shard.add(event.key, event.weight),
                    "shard add failed");
        }
        shards.push_back(std::move(shard));
        begin += length;
    }

    WeightedFrequencyStats merged;
    for (std::size_t i = shards.size(); i > 0; --i) {
        require(merged.merge(shards[i - 1]),
                "reverse-order shard merge failed");
    }

    // Merge the same shards with a different associative grouping.
    WeightedFrequencyStats left;
    WeightedFrequencyStats right;
    const std::size_t midpoint = shards.size() / 2;
    for (std::size_t i = midpoint; i > 0; --i) {
        require(left.merge(shards[i - 1]), "left group merge failed");
    }
    for (std::size_t i = shards.size(); i > midpoint; --i) {
        require(right.merge(shards[i - 1]), "right group merge failed");
    }
    require(left.merge(right), "final grouped merge failed");

    require_same_metrics(merged.metrics(), reference);
    require_same_metrics(left.metrics(), reference);
}

void test_capacity_is_a_hard_boundary() {
    WeightedFrequencyStats bounded(3, 8);
    require(bounded.add("a", 1.0), "add a failed");
    require(bounded.add("b", 2.0), "add b failed");
    require(bounded.add("c", 3.0), "add c failed");
    require(!bounded.add("d", 4.0),
            "capacity did not reject a fourth key");
    require(bounded.size() == 3, "rejected key changed table size");
    require(bounded.metrics().distinct_keys == 3,
            "rejected key changed metrics");

    WeightedFrequencyStats unmergeable(3, 8);
    require(unmergeable.add("d", 4.0), "unmergeable add failed");
    require(!bounded.merge(unmergeable),
            "merge accepted work beyond capacity");
    require(bounded.size() == 3, "failed merge changed table size");

    bool threw_overlong = false;
    try {
        const bool added = bounded.add("123456789", 1.0);
        (void)added;
    } catch (const std::length_error&) {
        threw_overlong = true;
    }
    require(threw_overlong, "overlong key was not rejected");

    bool threw_invalid = false;
    try {
        const bool added = bounded.add("x", 0.0);
        (void)added;
    } catch (const std::invalid_argument&) {
        threw_invalid = true;
    }
    require(threw_invalid, "non-positive weight was not rejected");
}

void test_scaled_total_representation() {
    WeightedFrequencyStats stats(4, 32);
    require(stats.add("a", 1e100), "scaled total add failed");
    require(stats.add("b", 5e99), "scaled total add failed");
    const FrequencyMetrics metrics = stats.metrics();

    const long double reconstructed = std::ldexp(
        static_cast<long double>(metrics.scaled_total.significand),
        metrics.scaled_total.exponent);
    require(close_relative(reconstructed, metrics.total_weight, 1e-14L),
            "scaled total does not reconstruct total weight");
    require(metrics.scaled_total.significand >= 0.5,
            "scaled total significand is not normalized");
    require(metrics.scaled_total.significand < 1.0,
            "scaled total significand is not normalized");
}

void test_exact_sum_arithmetic_primitives() {
    for (int exponent = -330; exponent <= 330; exponent += 15) {
        const double a = std::ldexp(1.0, exponent);
        const double b = std::ldexp(1.0, exponent - 17);

        traffic_audit::ExactWeightSum total;
        require(total.add_double(a), "exact sum add a failed");
        require(total.add_double(b), "exact sum add b failed");

        traffic_audit::ExactWeightSum only_b;
        require(only_b.add_double(b), "exact sum add b failed");
        const traffic_audit::ExactWeightSum result =
            traffic_audit::ExactWeightSum::difference(total, only_b);

        traffic_audit::ExactWeightSum only_a;
        require(only_a.add_double(a), "exact sum add a failed");
        require(result == only_a, "exact subtraction is incorrect");

        const auto scaled = total.scaled_value();
        const long double reconstructed = std::ldexp(
            static_cast<long double>(scaled.significand), scaled.exponent);
        require(close_relative(reconstructed, total.to_long_double(), 1e-15L),
                "exact sum scaled representation is incorrect");

        require(close_relative(
                    traffic_audit::ExactWeightSum::ratio(only_a, total),
                    static_cast<long double>(a) /
                        static_cast<long double>(a + b),
                    1e-14L),
                "exact sum ratio is incorrect");
    }
}

void test_clear_resets_all_state() {
    WeightedFrequencyStats stats(8, 16);
    require(stats.add("a", 1e100), "clear test add failed");
    require(stats.add("b", 1e-100), "clear test add failed");
    stats.clear();
    require(stats.empty(), "clear did not remove entries");
    require(stats.metrics().total_weight == 0.0L,
            "clear did not reset exact total");
}

}  // namespace

int main() {
    try {
        test_known_two_point_distribution();
        test_extreme_weights_do_not_break_ranges();
        test_degenerate_distribution_is_finite();
        test_uniform_extreme_weights();
        test_power_of_two_scaling_is_bitwise_invariant();
        test_arbitrary_positive_scaling_is_stable();
        test_permutation_invariance();
        test_shard_merge_and_associativity();
        test_capacity_is_a_hard_boundary();
        test_scaled_total_representation();
        test_exact_sum_arithmetic_primitives();
        test_clear_resets_all_state();
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }

    std::cout << "all traffic_frequency tests passed\n";
    return 0;
}
