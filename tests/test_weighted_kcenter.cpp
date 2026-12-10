#include "weighted_kcenter.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using weighted_kcenter::Config;
using weighted_kcenter::Result;

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

double distance_squared(const std::vector<double>& points,
                        std::size_t dimensions,
                        std::size_t lhs,
                        std::size_t rhs) {
    double sum = 0.0;
    for (std::size_t j = 0; j < dimensions; ++j) {
        const double delta =
            points[lhs * dimensions + j] - points[rhs * dimensions + j];
        sum += delta * delta;
    }
    return sum;
}

double objective(const std::vector<double>& points,
                 std::size_t dimensions,
                 const std::vector<double>& weights,
                 const Result& result) {
    double maximum = 0.0;
    for (std::size_t i = 0; i < weights.size(); ++i) {
        const std::size_t slot = result.assignments[i];
        if (slot >= result.center_indices.size()) {
            return std::numeric_limits<double>::infinity();
        }
        const std::size_t center = result.center_indices[slot];
        const double distance =
            std::sqrt(distance_squared(points, dimensions, i, center));
        maximum = std::max(maximum, weights[i] * distance);
    }
    return maximum;
}

void check_assignments(const std::vector<double>& points,
                       std::size_t dimensions,
                       const std::vector<double>& weights,
                       const Result& result) {
    const std::size_t sample_count = weights.size();
    const std::size_t center_count = result.center_indices.size();
    check(result.assignments.size() == sample_count,
          "assignment length matches sample count");
    check(result.cluster_weighted_radii.size() == center_count,
          "cluster radius length matches center count");

    std::vector<std::uint8_t> seen(sample_count, 0);
    for (std::size_t center : result.center_indices) {
        check(center < sample_count, "center index is in range");
        check(seen[center] == 0, "center indices are distinct");
        seen[center] = 1;
    }

    for (std::size_t i = 0; i < sample_count; ++i) {
        const std::uint32_t assigned_slot = result.assignments[i];
        check(assigned_slot < center_count, "assignment slot is in range");
        if (assigned_slot >= center_count) {
            continue;
        }

        const double assigned_distance = std::sqrt(distance_squared(
            points, dimensions, i, result.center_indices[assigned_slot]));
        const double assigned_weighted = weights[i] * assigned_distance;

        for (std::size_t slot = 0; slot < center_count; ++slot) {
            const double candidate_distance = std::sqrt(distance_squared(
                points, dimensions, i, result.center_indices[slot]));
            const double candidate_weighted =
                weights[i] * candidate_distance;
            if (candidate_weighted < assigned_weighted) {
                std::cerr << "  detail: sample " << i << " slot "
                          << assigned_slot << " weighted "
                          << assigned_weighted << " loses to slot " << slot
                          << " weighted " << candidate_weighted
                          << " weight " << weights[i]
                          << " center " << result.center_indices[slot]
                          << " refinement " << result.refinement_steps
                          << '\n';
                check(false, "assignment is weighted-nearest");
                return;
            }
            if (candidate_weighted == assigned_weighted &&
                candidate_distance < assigned_distance) {
                check(false, "zero-weight assignment uses geometric tie-break");
                return;
            }
        }
    }
}

std::vector<double> make_random_points(std::size_t count,
                                       std::size_t dimensions,
                                       std::uint64_t seed) {
    std::vector<double> points(count * dimensions);
    std::uint64_t state = seed;
    auto next = [&state]() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    };

    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t cluster = i % 23;
        for (std::size_t j = 0; j < dimensions; ++j) {
            const double cluster_coordinate =
                static_cast<double>((cluster * 17 + j * 11) % 101) / 10.0;
            const double noise =
                static_cast<double>(next() % 1000000) / 1000000.0 - 0.5;
            points[i * dimensions + j] = cluster_coordinate + 0.2 * noise;
        }
    }
    return points;
}

void test_validation() {
    std::vector<double> points(32, 1.0);
    std::vector<double> weights(2, 1.0);
    Config config;
    config.center_count = 1;

    bool threw = false;
    points[0] = std::numeric_limits<double>::quiet_NaN();
    try {
        weighted_kcenter::compress(points, 2, 16, weights, config);
    } catch (const weighted_kcenter::validation_error&) {
        threw = true;
    }
    check(threw, "NaN coordinate is rejected");

    points[0] = 1.0;
    points[1] = std::numeric_limits<double>::infinity();
    threw = false;
    try {
        weighted_kcenter::compress(points, 2, 16, weights, config);
    } catch (const weighted_kcenter::validation_error&) {
        threw = true;
    }
    check(threw, "infinite coordinate is rejected");

    points[1] = 1.0;
    weights[1] = -1.0;
    threw = false;
    try {
        weighted_kcenter::compress(points, 2, 16, weights, config);
    } catch (const weighted_kcenter::validation_error&) {
        threw = true;
    }
    check(threw, "negative weight is rejected");

    weights[1] = std::numeric_limits<double>::quiet_NaN();
    threw = false;
    try {
        weighted_kcenter::compress(points, 2, 16, weights, config);
    } catch (const weighted_kcenter::validation_error&) {
        threw = true;
    }
    check(threw, "NaN weight is rejected");

    weights[1] = 1.0;
    config.center_count = 3;
    threw = false;
    try {
        weighted_kcenter::compress(points, 2, 16, weights, config);
    } catch (const weighted_kcenter::validation_error&) {
        threw = true;
    }
    check(threw, "more centers than samples is rejected");
}

void test_quality_and_assignments() {
    constexpr std::size_t dimensions = 16;
    const std::size_t sample_count = 4000;
    std::vector<double> points =
        make_random_points(sample_count, dimensions, 0x123456789abcdefULL);
    std::vector<double> weights(sample_count);
    for (std::size_t i = 0; i < sample_count; ++i) {
        weights[i] = 0.25 + static_cast<double>((i * 37) % 100) / 50.0;
    }

    Config config;
    config.center_count = 32;
    config.refinement_rounds = 4;
    const Result result = weighted_kcenter::compress(
        points, sample_count, dimensions, weights, config);

    check(result.center_indices.size() == config.center_count,
          "requested number of centers returned");
    check_assignments(points, dimensions, weights, result);

    const double recomputed =
        objective(points, dimensions, weights, result);
    check(std::isfinite(recomputed), "objective is finite");
    const double scale = std::max(1.0, recomputed);
    check(std::abs(recomputed - result.maximum_weighted_radius) <=
              1e-10 * scale,
          "reported objective matches full recomputation");

    for (std::size_t slot = 0; slot < result.center_indices.size(); ++slot) {
        double cluster_radius = 0.0;
        for (std::size_t i = 0; i < sample_count; ++i) {
            if (result.assignments[i] != slot) {
                continue;
            }
            const double distance = std::sqrt(distance_squared(
                points, dimensions, i, result.center_indices[slot]));
            cluster_radius = std::max(cluster_radius, weights[i] * distance);
        }
        check(std::abs(cluster_radius -
                       result.cluster_weighted_radii[slot]) <=
                  1e-9 * std::max(1.0, cluster_radius),
              "cluster radius matches full recomputation");
    }

    Config unrefined_config = config;
    unrefined_config.refine = false;
    const Result unrefined = weighted_kcenter::compress(
        points, sample_count, dimensions, weights, unrefined_config);
    check(result.maximum_weighted_radius <=
              unrefined.maximum_weighted_radius +
                  1e-15 * std::max(1.0, unrefined.maximum_weighted_radius),
          "refinement never worsens the objective");
    check_assignments(points, dimensions, weights, unrefined);
}

void test_zero_weights_do_not_move_centers() {
    constexpr std::size_t dimensions = 16;
    const std::size_t sample_count = 1000;
    std::vector<double> points =
        make_random_points(sample_count, dimensions, 99);
    std::vector<double> weights(sample_count, 1.0);
    for (std::size_t i = 0; i < sample_count; i += 3) {
        weights[i] = 0.0;
    }

    Config config;
    config.center_count = 12;
    config.refinement_rounds = 3;
    const Result baseline = weighted_kcenter::compress(
        points, sample_count, dimensions, weights, config);

    std::vector<double> altered = points;
    for (std::size_t i = 0; i < sample_count; i += 3) {
        for (std::size_t j = 0; j < dimensions; ++j) {
            altered[i * dimensions + j] += 1000.0 + static_cast<double>(j);
        }
    }
    const Result changed = weighted_kcenter::compress(
        altered, sample_count, dimensions, weights, config);

    check(baseline.center_indices == changed.center_indices,
          "zero-weight coordinates do not affect selected centers");
    if (baseline.center_indices != changed.center_indices) {
        for (std::size_t slot = 0; slot < config.center_count; ++slot) {
            if (baseline.center_indices[slot] !=
                changed.center_indices[slot]) {
                std::cerr << "  detail: first changed slot " << slot
                          << " baseline " << baseline.center_indices[slot]
                          << " changed " << changed.center_indices[slot]
                          << '\n';
                break;
            }
        }
    }
    check(std::abs(baseline.maximum_weighted_radius -
                   changed.maximum_weighted_radius) <=
              1e-12 * std::max(1.0, baseline.maximum_weighted_radius),
          "zero-weight coordinates do not affect objective");

    for (std::size_t i = 0; i < sample_count; i += 3) {
        const std::uint32_t slot = changed.assignments[i];
        const double assigned = std::sqrt(distance_squared(
            altered, dimensions, i, changed.center_indices[slot]));
        for (std::uint32_t candidate = 0;
             candidate < changed.center_indices.size();
             ++candidate) {
            const double other = std::sqrt(distance_squared(
                altered,
                dimensions,
                i,
                changed.center_indices[candidate]));
            check(other >= assigned,
                  "zero-weight sample uses geometric nearest center");
        }
    }
}

void test_duplicate_clusters() {
    constexpr std::size_t dimensions = 16;
    const std::size_t sample_count = 500;
    std::vector<double> points(sample_count * dimensions, 0.0);
    std::vector<double> weights(sample_count, 2.0);

    for (std::size_t i = 0; i < sample_count; ++i) {
        const std::size_t cluster = i / 20;
        for (std::size_t j = 0; j < dimensions; ++j) {
            points[i * dimensions + j] =
                static_cast<double>(cluster) *
                (static_cast<double>(j) + 1.0);
        }
    }

    Config config;
    config.center_count = 40;
    const Result result = weighted_kcenter::compress(
        points, sample_count, dimensions, weights, config);

    check(result.center_indices.size() == config.center_count,
          "duplicate-heavy input still returns all centers");
    check_assignments(points, dimensions, weights, result);
    check(result.maximum_weighted_radius == 0.0,
          "fully covered duplicate clusters have zero radius");
}

void test_large_scale_and_translation() {
    constexpr std::size_t dimensions = 16;
    const std::size_t sample_count = 512;
    std::vector<double> points(sample_count * dimensions);
    for (std::size_t i = 0; i < sample_count; ++i) {
        for (std::size_t j = 0; j < dimensions; ++j) {
            points[i * dimensions + j] =
                1.0e150 * static_cast<double>(i % 8) +
                1.0e149 * static_cast<double>(j) +
                static_cast<double>((i * 17 + j) % 13);
        }
    }
    std::vector<double> weights(sample_count, 3.0);

    Config config;
    config.center_count = 8;
    const Result result = weighted_kcenter::compress(
        points, sample_count, dimensions, weights, config);

    check(result.center_indices.size() == 8, "large-scale centers returned");
    check(std::isfinite(result.maximum_weighted_radius),
          "large-scale objective is finite");
    for (const auto& radius : result.cluster_weighted_radii) {
        check(std::isfinite(radius), "large-scale cluster radius is finite");
    }
    check_assignments(points, dimensions, weights, result);

    std::vector<double> shifted = points;
    for (double& value : shifted) {
        value += 7.0e150;
    }
    const Result shifted_result = weighted_kcenter::compress(
        shifted, sample_count, dimensions, weights, config);
    check(shifted_result.center_indices.size() == config.center_count,
          "translated output still has all centers");
    check(std::abs(result.maximum_weighted_radius -
                   shifted_result.maximum_weighted_radius) <=
              1e-6 * std::max(1.0, result.maximum_weighted_radius),
          "translation does not change objective");
}

void test_determinism_and_all_zero_weights() {
    constexpr std::size_t dimensions = 16;
    const std::size_t sample_count = 700;
    const std::vector<double> points =
        make_random_points(sample_count, dimensions, 77123);
    const std::vector<double> weights(sample_count, 0.0);

    Config config;
    config.center_count = 16;
    const Result first = weighted_kcenter::compress(
        points, sample_count, dimensions, weights, config);
    const Result second = weighted_kcenter::compress(
        points, sample_count, dimensions, weights, config);

    check(first.center_indices == second.center_indices,
          "all-zero-weight centers are deterministic");
    check(first.assignments == second.assignments,
          "all-zero-weight assignments are deterministic");
    check(first.maximum_weighted_radius == 0.0,
          "all-zero-weight objective is zero");
    check_assignments(points, dimensions, weights, first);

    std::vector<double> mixed_weights(sample_count, 1.0);
    const Result mixed_first = weighted_kcenter::compress(
        points, sample_count, dimensions, mixed_weights, config);
    const Result mixed_second = weighted_kcenter::compress(
        points, sample_count, dimensions, mixed_weights, config);
    check(mixed_first.center_indices == mixed_second.center_indices,
          "center selection is deterministic");
    check(mixed_first.assignments == mixed_second.assignments,
          "assignment is deterministic");
}

void test_extreme_exponents_and_zero_outlier() {
    constexpr std::size_t dimensions = 16;
    const std::size_t sample_count = 64;
    std::vector<double> points(sample_count * dimensions);
    std::vector<double> weights(sample_count, 1.0e-300);

    for (std::size_t i = 0; i < sample_count; ++i) {
        for (std::size_t j = 0; j < dimensions; ++j) {
            points[i * dimensions + j] =
                static_cast<double>(i % 7) * 1.0e-300 +
                static_cast<double>(j) * 1.0e-301;
        }
    }
    // A valid but enormous zero-weight sample must not poison finite output.
    weights[0] = 0.0;
    for (std::size_t j = 0; j < dimensions; ++j) {
        points[j] = 1.0e300;
    }

    Config config;
    config.center_count = 4;
    const Result result = weighted_kcenter::compress(
        points, sample_count, dimensions, weights, config);
    check(result.center_indices.size() == config.center_count,
          "extreme exponent input returns all centers");
    check(std::isfinite(result.maximum_weighted_radius),
          "weighted objective remains finite with zero-weight outlier");
    check_assignments(points, dimensions, weights, result);

    const std::vector<double> span_points = points;
    const Result span_result = weighted_kcenter::compress(
        std::span<const double>(span_points),
        sample_count,
        dimensions,
        std::span<const double>(weights),
        config);
    check(span_result.center_indices == result.center_indices,
          "span overload matches pointer overload");

    bool threw = false;
    try {
        weighted_kcenter::compress(
            std::span<const double>(span_points),
            sample_count,
            dimensions,
            std::span<const double>(weights).first(sample_count - 1),
            config);
    } catch (const weighted_kcenter::validation_error&) {
        threw = true;
    }
    check(threw, "short weight span is rejected");
}

}  // namespace

int main() {
    try {
        test_validation();
        test_quality_and_assignments();
        test_zero_weights_do_not_move_centers();
        test_duplicate_clusters();
        test_large_scale_and_translation();
        test_determinism_and_all_zero_weights();
        test_extreme_exponents_and_zero_outlier();
    } catch (const std::exception& error) {
        std::cerr << "UNEXPECTED EXCEPTION: " << error.what() << '\n';
        return 2;
    }

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "all weighted_kcenter tests passed\n";
    return 0;
}
