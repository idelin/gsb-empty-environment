#include "gsb/weighted_stats.hpp"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

#define GSB_CHECK(condition)                                                       \
    do {                                                                           \
        if (!(condition)) {                                                        \
            std::cerr << "CHECK failed: " #condition " at line " << __LINE__      \
                      << '\n';                                                     \
            ++g_failures;                                                          \
        }                                                                          \
    } while (false)

bool close_enough(double actual, double expected, double tolerance) {
    return std::isfinite(actual) && std::isfinite(expected) &&
           std::fabs(actual - expected) <= tolerance;
}

void check_metrics_are_valid(const gsb::Metrics& metrics) {
    GSB_CHECK(std::isfinite(metrics.lower_tail));
    GSB_CHECK(std::isfinite(metrics.upper_tail));
    GSB_CHECK(std::isfinite(metrics.spearman));
    GSB_CHECK(std::isfinite(metrics.kendall_tau_b));
    GSB_CHECK(metrics.lower_tail >= 0.0 && metrics.lower_tail <= 1.0);
    GSB_CHECK(metrics.upper_tail >= 0.0 && metrics.upper_tail <= 1.0);
    GSB_CHECK(metrics.spearman >= -1.0 && metrics.spearman <= 1.0);
    GSB_CHECK(metrics.kendall_tau_b >= -1.0 && metrics.kendall_tau_b <= 1.0);
    GSB_CHECK(metrics.lower_tail_given_x >= 0.0 && metrics.lower_tail_given_x <= 1.0);
    GSB_CHECK(metrics.lower_tail_given_y >= 0.0 && metrics.lower_tail_given_y <= 1.0);
    GSB_CHECK(metrics.upper_tail_given_x >= 0.0 && metrics.upper_tail_given_x <= 1.0);
    GSB_CHECK(metrics.upper_tail_given_y >= 0.0 && metrics.upper_tail_given_y <= 1.0);
}

struct Dataset {
    std::vector<double> x;
    std::vector<double> y;
    std::vector<double> weight;
};

Dataset make_dataset(std::size_t count, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    Dataset data;
    data.x.reserve(count);
    data.y.reserve(count);
    data.weight.reserve(count);

    for (std::size_t i = 0; i < count; ++i) {
        const double x = 1.0 + 100.0 * unit(rng);
        const double noise = (unit(rng) - 0.5) * 8.0;
        const double y = 0.75 * x + 12.0 + noise;
        const double weight = 0.5 + 2.0 * unit(rng);
        data.x.push_back(x);
        data.y.push_back(y);
        data.weight.push_back(weight);
    }
    return data;
}

double transform_value(double value, int kind) {
    switch (kind) {
        case 1:
            return std::log(value);
        case 2:
            return std::exp(0.02 * value);
        case 3:
            return value * value * value;
        default:
            return value;
    }
}

Dataset transformed(const Dataset& source, int x_kind, int y_kind,
                    double weight_scale = 1.0) {
    Dataset result;
    result.x.reserve(source.x.size());
    result.y.reserve(source.y.size());
    result.weight.reserve(source.weight.size());
    for (std::size_t i = 0; i < source.x.size(); ++i) {
        result.x.push_back(transform_value(source.x[i], x_kind));
        result.y.push_back(transform_value(source.y[i], y_kind));
        result.weight.push_back(source.weight[i] * weight_scale);
    }
    return result;
}

Dataset swapped(const Dataset& source) {
    return {source.y, source.x, source.weight};
}

Dataset negated(const Dataset& source) {
    Dataset result = source;
    for (double& value : result.x) {
        value = -value;
    }
    for (double& value : result.y) {
        value = -value;
    }
    return result;
}

Dataset shuffled(const Dataset& source, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::vector<std::size_t> order(source.x.size());
    std::iota(order.begin(), order.end(), static_cast<std::size_t>(0));
    std::shuffle(order.begin(), order.end(), rng);
    Dataset result;
    result.x.reserve(source.x.size());
    result.y.reserve(source.y.size());
    result.weight.reserve(source.weight.size());
    for (std::size_t index : order) {
        result.x.push_back(source.x[index]);
        result.y.push_back(source.y[index]);
        result.weight.push_back(source.weight[index]);
    }
    return result;
}

gsb::Metrics run_exact(const Dataset& data, double tail_mass = 0.05) {
    gsb::ExactPairAccumulator accumulator(tail_mass);
    accumulator.reserve(data.x.size());
    for (std::size_t i = 0; i < data.x.size(); ++i) {
        accumulator.add(data.x[i], data.y[i], data.weight[i]);
    }
    return accumulator.metrics();
}

void compare_association(const gsb::Metrics& actual, const gsb::Metrics& expected,
                        double tolerance) {
    GSB_CHECK(close_enough(actual.spearman, expected.spearman, tolerance));
    GSB_CHECK(close_enough(actual.kendall_tau_b, expected.kendall_tau_b, tolerance));
    GSB_CHECK(close_enough(actual.lower_tail, expected.lower_tail, tolerance));
    GSB_CHECK(close_enough(actual.upper_tail, expected.upper_tail, tolerance));
}

void test_known_cases() {
    {
        gsb::Options options;
        options.tail_mass = 0.25;
        gsb::ExactPairAccumulator accumulator(options);
        const std::vector<double> x = {1.0, 2.0, 3.0, 4.0};
        const std::vector<double> y = {2.0, 4.0, 6.0, 8.0};
        for (std::size_t i = 0; i < x.size(); ++i) {
            accumulator.add(x[i], y[i], 1.0);
        }
        const gsb::Metrics metrics = accumulator.metrics();
        check_metrics_are_valid(metrics);
        GSB_CHECK(close_enough(metrics.spearman, 1.0, 1e-14));
        GSB_CHECK(close_enough(metrics.kendall_tau_b, 1.0, 1e-14));
        GSB_CHECK(close_enough(metrics.lower_tail, 1.0, 1e-14));
        GSB_CHECK(close_enough(metrics.upper_tail, 1.0, 1e-14));
    }

    {
        gsb::Options options;
        options.tail_mass = 0.25;
        gsb::ExactPairAccumulator accumulator(options);
        const std::vector<double> x = {1.0, 2.0, 3.0, 4.0};
        const std::vector<double> y = {8.0, 6.0, 4.0, 2.0};
        for (std::size_t i = 0; i < x.size(); ++i) {
            accumulator.add(x[i], y[i], 1.0);
        }
        const gsb::Metrics metrics = accumulator.metrics();
        check_metrics_are_valid(metrics);
        GSB_CHECK(close_enough(metrics.spearman, -1.0, 1e-14));
        GSB_CHECK(close_enough(metrics.kendall_tau_b, -1.0, 1e-14));
        GSB_CHECK(close_enough(metrics.lower_tail, 0.0, 1e-14));
        GSB_CHECK(close_enough(metrics.upper_tail, 0.0, 1e-14));
    }

    {
        gsb::ExactPairAccumulator constant_x;
        constant_x.add(5.0, 1.0);
        constant_x.add(5.0, 2.0);
        constant_x.add(5.0, 3.0);
        const gsb::Metrics metrics = constant_x.metrics();
        check_metrics_are_valid(metrics);
        GSB_CHECK(metrics.spearman == 0.0);
        GSB_CHECK(metrics.kendall_tau_b == 0.0);
    }

    {
        gsb::ExactPairAccumulator empty;
        const gsb::Metrics metrics = empty.metrics();
        GSB_CHECK(!metrics.has_data);
        check_metrics_are_valid(metrics);
    }

    {
        gsb::ExactPairAccumulator invalid;
        GSB_CHECK(invalid.add(std::nan(""), 1.0) == gsb::AddStatus::InvalidCoordinate);
        GSB_CHECK(invalid.add(1.0, std::numeric_limits<double>::infinity()) ==
                  gsb::AddStatus::InvalidCoordinate);
        GSB_CHECK(invalid.add(1.0, 2.0, -1.0) == gsb::AddStatus::InvalidWeight);
        GSB_CHECK(invalid.add(1.0, 2.0, 0.0) == gsb::AddStatus::Accepted);
        GSB_CHECK(invalid.size() == 1);
        GSB_CHECK(invalid.rejected_count() == 3);
        const gsb::Metrics metrics = invalid.metrics();
        check_metrics_are_valid(metrics);
    }
}

void test_exact_invariants_and_merge() {
    const Dataset data = make_dataset(420, 0x123456789abcdef0ULL);
    const gsb::Metrics base = run_exact(data);
    check_metrics_are_valid(base);
    GSB_CHECK(base.spearman > 0.8);

    for (int x_kind = 0; x_kind < 4; ++x_kind) {
        for (int y_kind = 0; y_kind < 4; ++y_kind) {
            const Dataset transformed_data = transformed(data, x_kind, y_kind);
            const gsb::Metrics result = run_exact(transformed_data);
            check_metrics_are_valid(result);
            compare_association(result, base, 1e-11);
        }
    }

    const gsb::Metrics swapped_result = run_exact(swapped(data));
    compare_association(swapped_result, base, 1e-12);

    const Dataset negative = negated(data);
    const gsb::Metrics negated_metrics = run_exact(negative);
    check_metrics_are_valid(negated_metrics);
    GSB_CHECK(close_enough(negated_metrics.lower_tail, base.upper_tail, 1e-11));
    GSB_CHECK(close_enough(negated_metrics.upper_tail, base.lower_tail, 1e-11));
    GSB_CHECK(close_enough(negated_metrics.spearman, base.spearman, 1e-12));
    GSB_CHECK(close_enough(negated_metrics.kendall_tau_b, base.kendall_tau_b, 1e-12));

    const double scales[] = {1e-12, 1e-6, 1e6, 1e12, 1e100};
    for (double scale : scales) {
        const Dataset scaled = transformed(data, 0, 0, scale);
        const gsb::Metrics result = run_exact(scaled);
        check_metrics_are_valid(result);
        compare_association(result, base, 1e-11);
    }

    const gsb::Metrics shuffled_metrics = run_exact(shuffled(data, 987654321ULL));
    compare_association(shuffled_metrics, base, 1e-11);

    gsb::ExactPairAccumulator single;
    single.reserve(data.x.size());
    for (std::size_t i = 0; i < data.x.size(); ++i) {
        single.add(data.x[i], data.y[i], data.weight[i]);
    }
    const gsb::Metrics single_metrics = single.metrics();

    const std::size_t shard_count = 7;
    std::vector<gsb::ExactPairAccumulator> shards(shard_count);
    const std::size_t chunk = (data.x.size() + shard_count - 1) / shard_count;
    for (std::size_t shard = 0; shard < shard_count; ++shard) {
        const std::size_t begin = shard * chunk;
        const std::size_t end = std::min(data.x.size(), begin + chunk);
        for (std::size_t i = begin; i < end; ++i) {
            shards[shard].add(data.x[i], data.y[i], data.weight[i]);
        }
    }

    gsb::ExactPairAccumulator merged;
    for (gsb::ExactPairAccumulator& shard : shards) {
        merged.merge(shard);
    }
    const gsb::Metrics merged_metrics = merged.metrics();
    compare_association(merged_metrics, single_metrics, 1e-14);

    gsb::ExactPairAccumulator reversed_merge;
    for (auto it = shards.rbegin(); it != shards.rend(); ++it) {
        reversed_merge.merge(*it);
    }
    const gsb::Metrics reversed_metrics = reversed_merge.metrics();
    compare_association(reversed_metrics, single_metrics, 1e-11);
}

void test_grid_monitor_invariants_and_memory() {
    const Dataset data = make_dataset(2600, 0x0fedcba987654321ULL);
    gsb::Options options;
    options.grid_bins = 128;
    options.calibration_samples = 1025;
    options.tail_mass = 0.05;

    auto run_grid = [&](const Dataset& dataset) {
        gsb::RankGridMonitor monitor(options);
        for (std::size_t i = 0; i < dataset.x.size(); ++i) {
            monitor.add(dataset.x[i], dataset.y[i], dataset.weight[i]);
        }
        return monitor.metrics();
    };

    const gsb::Metrics base = run_grid(data);
    check_metrics_are_valid(base);
    GSB_CHECK(base.state_bytes < 256ULL * 1024ULL);

    const gsb::Metrics exact_reference = run_exact(data);
    GSB_CHECK(close_enough(base.spearman, exact_reference.spearman, 2.0e-4));
    GSB_CHECK(close_enough(base.lower_tail, exact_reference.lower_tail, 2.0e-2));
    GSB_CHECK(close_enough(base.upper_tail, exact_reference.upper_tail, 2.0e-2));

    for (int x_kind = 0; x_kind < 4; ++x_kind) {
        for (int y_kind = 0; y_kind < 4; ++y_kind) {
            const gsb::Metrics result = run_grid(transformed(data, x_kind, y_kind));
            check_metrics_are_valid(result);
            compare_association(result, base, 1e-12);
        }
    }

    const gsb::Metrics swapped_result = run_grid(swapped(data));
    compare_association(swapped_result, base, 1e-12);

    const gsb::Metrics negative = run_grid(negated(data));
    check_metrics_are_valid(negative);
    GSB_CHECK(close_enough(negative.lower_tail, base.upper_tail, 1e-12));
    GSB_CHECK(close_enough(negative.upper_tail, base.lower_tail, 1e-12));

    const gsb::Metrics scaled = run_grid(transformed(data, 0, 0, 1.0e6));
    compare_association(scaled, base, 1e-11);

    gsb::Options large_grid_options;
    large_grid_options.grid_bins = 1024;
    large_grid_options.calibration_samples = 65537;
    gsb::RankGridMonitor large_monitor(large_grid_options);
    for (std::size_t i = 0; i < 70000; ++i) {
        const double x = static_cast<double>(i % 997) + 0.25 * (i % 17);
        const double y = 0.8 * x + 0.1 * static_cast<double>(i % 13);
        large_monitor.add(x, y, 1.0);
    }
    GSB_CHECK(large_monitor.state_bytes() <= 16ULL * gsb::kMiB);
    const gsb::Metrics large_metrics = large_monitor.metrics();
    check_metrics_are_valid(large_metrics);
}

}  // namespace

int main() {
    test_known_cases();
    test_exact_invariants_and_merge();
    test_grid_monitor_invariants_and_memory();

    if (g_failures == 0) {
        std::cout << "gsb property tests passed\n";
        return 0;
    }
    std::cerr << g_failures << " check(s) failed\n";
    return 1;
}
