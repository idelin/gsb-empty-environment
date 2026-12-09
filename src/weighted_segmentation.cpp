#include "wsb/weighted_segmentation.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>

namespace wsb {
namespace {

using u32 = std::uint32_t;
using Real = double;

struct Prefixes {
    const double* coordinates = nullptr;
    const double* weights = nullptr;
    std::vector<Real> weight;
    std::vector<Real> weighted_coordinate;
};

Prefixes build_prefixes(const double* coordinates,
                        const double* weights,
                        u32 count) {
    Prefixes prefixes;
    prefixes.coordinates = coordinates;
    prefixes.weights = weights;
    prefixes.weight.assign(static_cast<std::size_t>(count) + 1, 0.0);
    prefixes.weighted_coordinate.assign(static_cast<std::size_t>(count) + 1, 0.0);

    Real weight_sum = 0.0;
    Real weight_compensation = 0.0;
    Real coordinate_weight_sum = 0.0;
    Real coordinate_weight_compensation = 0.0;

    for (u32 i = 0; i < count; ++i) {
        const Real weight = static_cast<Real>(weights[i]);
        const Real coordinate = static_cast<Real>(coordinates[i]);

        Real adjusted_weight = weight - weight_compensation;
        Real new_weight_sum = weight_sum + adjusted_weight;
        weight_compensation = (new_weight_sum - weight_sum) - adjusted_weight;
        weight_sum = new_weight_sum;
        prefixes.weight[i + 1] = weight_sum;

        const Real weighted_value = weight * coordinate;
        Real adjusted_value = weighted_value - coordinate_weight_compensation;
        Real new_weighted_sum = coordinate_weight_sum + adjusted_value;
        coordinate_weight_compensation =
            (new_weighted_sum - coordinate_weight_sum) - adjusted_value;
        coordinate_weight_sum = new_weighted_sum;
        prefixes.weighted_coordinate[i + 1] = coordinate_weight_sum;

        if (!std::isfinite(weight_sum) || !std::isfinite(coordinate_weight_sum)) {
            throw SegmentationError(
                "weighted prefix sums overflow the supported floating-point range");
        }
    }
    return prefixes;
}

// Returns q in [begin + 1, end], where q - 1 is the lower weighted median index.
u32 median_prefix_position(const std::vector<Real>& prefix_weight,
                          u32 begin,
                          u32 end) {
    const Real target =
        prefix_weight[begin] + 0.5 * (prefix_weight[end] - prefix_weight[begin]);
    const auto first = std::lower_bound(prefix_weight.begin() + begin + 1,
                                        prefix_weight.begin() + end + 1,
                                        target);
    return static_cast<u32>(first - prefix_weight.begin());
}

Real cost_at_median(const Prefixes& prefixes,
                    u32 begin,
                    u32 end,
                    u32 median_prefix) {
    const u32 median_index = median_prefix - 1;
    const Real median_coordinate = static_cast<Real>(prefixes.coordinates[median_index]);

    const Real left_weight =
        prefixes.weight[median_prefix] - prefixes.weight[begin];
    const Real left_weighted_coordinate =
        prefixes.weighted_coordinate[median_prefix] -
        prefixes.weighted_coordinate[begin];
    const Real right_weight =
        prefixes.weight[end] - prefixes.weight[median_prefix];
    const Real right_weighted_coordinate =
        prefixes.weighted_coordinate[end] -
        prefixes.weighted_coordinate[median_prefix];

    const Real left_cost =
        std::fma(median_coordinate, left_weight, -left_weighted_coordinate);
    const Real right_cost =
        std::fma(-median_coordinate, right_weight, right_weighted_coordinate);
    Real cost = left_cost + right_cost;
    if (!std::isfinite(cost)) {
        throw SegmentationError("segment cost is non-finite");
    }
    return cost < 0.0 ? 0.0 : cost;
}

Real segment_cost_with_prefixes(const Prefixes& prefixes,
                               u32 begin,
                               u32 end,
                               u32* median_index_out = nullptr) {
    const u32 median_prefix = median_prefix_position(prefixes.weight, begin, end);
    if (median_index_out != nullptr) {
        *median_index_out = median_prefix - 1;
    }
    return cost_at_median(prefixes, begin, end, median_prefix);
}

std::vector<Segment> reconstruct(const Prefixes& prefixes,
                                 u32 sample_count,
                                 u32 segment_count,
                                 const std::vector<u32>& parent) {
    const std::size_t stride = static_cast<std::size_t>(sample_count) + 1;
    std::vector<Segment> segments;
    segments.reserve(segment_count);

    u32 end = sample_count;
    for (u32 k = segment_count; k >= 1; --k) {
        const u32 begin = parent[static_cast<std::size_t>(k) * stride + end];
        if (begin >= end) {
            throw SegmentationError("internal segmentation produced an empty segment");
        }
        u32 median_index = 0;
        segment_cost_with_prefixes(prefixes, begin, end, &median_index);
        Segment segment;
        segment.begin = begin;
        segment.end = end;
        segment.median = prefixes.coordinates[median_index];
        Real direct_cost = 0.0;
        Real cost_compensation = 0.0;
        for (u32 i = begin; i < end; ++i) {
            const Real deviation =
                std::fabs(prefixes.coordinates[i] - segment.median);
            const Real term = prefixes.weights[i] * deviation;
            const Real adjusted = term - cost_compensation;
            const Real next_cost = direct_cost + adjusted;
            cost_compensation = (next_cost - direct_cost) - adjusted;
            direct_cost = next_cost;
        }
        segment.cost = direct_cost;
        segments.push_back(segment);
        end = begin;
    }
    if (end != 0) {
        throw SegmentationError("internal segmentation does not cover all samples");
    }
    std::reverse(segments.begin(), segments.end());

    for (std::size_t i = 1; i < segments.size(); ++i) {
        if (segments[i - 1].end != segments[i].begin ||
            segments[i - 1].begin >= segments[i - 1].end ||
            segments[i].begin >= segments[i].end) {
            throw SegmentationError("internal segmentation has invalid boundaries");
        }
        if (segments[i - 1].median > segments[i].median) {
            throw SegmentationError("internal codebook is not monotone");
        }
    }
    return segments;
}

Result solve_divide_conquer_rolling(const double* coordinates,
                                    const double* weights,
                                    u32 sample_count,
                                    u32 segment_count) {
    const Prefixes prefixes = build_prefixes(coordinates, weights, sample_count);
    const std::size_t stride = static_cast<std::size_t>(sample_count) + 1;
    const Real infinity = std::numeric_limits<Real>::infinity();

    std::vector<Real> previous(stride, 0.0);
    std::vector<Real> current(stride, 0.0);
    std::vector<u32> parent(
        (static_cast<std::size_t>(segment_count) + 1) * stride, 0);
    std::uint64_t evaluations = static_cast<std::uint64_t>(sample_count);

    for (u32 end = 1; end <= sample_count; ++end) {
        previous[end] = segment_cost_with_prefixes(prefixes, 0, end);
        parent[stride + end] = 0;
    }

    for (u32 k = 2; k <= segment_count; ++k) {
        std::fill(current.begin(), current.end(), infinity);
        const std::size_t parent_layer = static_cast<std::size_t>(k) * stride;

        auto solve_node = [&](auto&& self,
                              u32 column_left,
                              u32 column_right,
                              u32 row_left,
                              u32 row_right) -> void {
            if (column_left > column_right) {
                return;
            }
            const u32 column =
                column_left + (column_right - column_left) / 2;
            const u32 first_row = std::max(row_left, k - 1u);
            const u32 last_row = std::min(row_right, column - 1u);

            if (first_row > last_row) {
                throw SegmentationError("DP optimization reached an empty transition range");
            }

            u32 median_prefix =
                median_prefix_position(prefixes.weight, first_row, column);
            const double* prefix_weight = prefixes.weight.data();
            const double* prefix_x_weight = prefixes.weighted_coordinate.data();
            const double* coordinates = prefixes.coordinates;

            auto evaluate = [&](u32 row, u32 q) -> Real {
                const u32 median_index = q - 1;
                const Real median_coordinate = coordinates[median_index];
                const Real left_weight = prefix_weight[q] - prefix_weight[row];
                const Real left_xw =
                    prefix_x_weight[q] - prefix_x_weight[row];
                const Real right_weight =
                    prefix_weight[column] - prefix_weight[q];
                const Real right_xw =
                    prefix_x_weight[column] - prefix_x_weight[q];
                const Real left_cost =
                    std::fma(median_coordinate, left_weight, -left_xw);
                const Real right_cost =
                    std::fma(-median_coordinate, right_weight, right_xw);
                Real cost = left_cost + right_cost;
                return cost < 0.0 ? 0.0 : cost;
            };

            Real best_value = previous[first_row] + evaluate(first_row, median_prefix);
            u32 best_row = first_row;
            evaluations += 1;

            for (u32 row = first_row + 1; row <= last_row; ++row) {
                ++evaluations;
                const Real target =
                    prefix_weight[row] +
                    0.5 * (prefix_weight[column] - prefix_weight[row]);
                const u32 minimum_prefix = row + 1;
                if (median_prefix < minimum_prefix) {
                    median_prefix = minimum_prefix;
                }
                while (median_prefix > minimum_prefix &&
                       prefix_weight[median_prefix - 1] >= target) {
                    --median_prefix;
                }
                while (median_prefix <= column &&
                       prefix_weight[median_prefix] < target) {
                    ++median_prefix;
                }

                const Real candidate =
                    previous[row] + evaluate(row, median_prefix);
                if (candidate < best_value) {
                    best_value = candidate;
                    best_row = row;
                }
            }

            current[column] = best_value;
            parent[parent_layer + column] = best_row;

            self(self, column_left, column - 1, row_left, best_row);
            self(self, column + 1, column_right, best_row, row_right);
        };

        solve_node(solve_node, k, sample_count, k - 1, sample_count - 1);
        previous.swap(current);
    }

    Result result;
    result.segments = reconstruct(prefixes, sample_count, segment_count, parent);
    result.cost_evaluations =
        static_cast<std::size_t>(evaluations + segment_count);

    Real total = 0.0;
    Real compensation = 0.0;
    for (const Segment& segment : result.segments) {
        Real adjusted = segment.cost - compensation;
        Real next_total = total + adjusted;
        compensation = (next_total - total) - adjusted;
        total = next_total;
    }
    result.total_cost = total;
    return result;
}

Result solve_smawk(const double* coordinates,
                   const double* weights,
                   u32 sample_count,
                   u32 segment_count) {
    const Prefixes prefixes = build_prefixes(coordinates, weights, sample_count);
    const std::size_t stride = static_cast<std::size_t>(sample_count) + 1;
    const Real infinity = std::numeric_limits<Real>::infinity();

    std::vector<Real> previous(stride, 0.0);
    std::vector<Real> current(stride, 0.0);
    std::vector<u32> parent(
        (static_cast<std::size_t>(segment_count) + 1) * stride, 0);
    std::uint64_t evaluations = static_cast<std::uint64_t>(sample_count);

    for (u32 end = 1; end <= sample_count; ++end) {
        previous[end] = segment_cost_with_prefixes(prefixes, 0, end);
        parent[stride + end] = 0;
    }

    auto transition_value = [&](u32 split, u32 end) -> Real {
        ++evaluations;
        if (split >= end) {
            return infinity;
        }
        return previous[split] +
               segment_cost_with_prefixes(prefixes, split, end);
    };

    for (u32 k = 2; k <= segment_count; ++k) {
        std::fill(current.begin(), current.end(), infinity);
        const std::size_t parent_layer = static_cast<std::size_t>(k) * stride;

        std::vector<u32> outputs;
        std::vector<u32> candidates;
        outputs.reserve(sample_count - k + 1);
        candidates.reserve(sample_count - (k - 1));
        for (u32 end = k; end <= sample_count; ++end) {
            outputs.push_back(end);
        }
        for (u32 split = k - 1; split < sample_count; ++split) {
            candidates.push_back(split);
        }

        auto smawk = [&](auto&& self,
                         const std::vector<u32>& output_rows,
                         const std::vector<u32>& candidate_columns) -> void {
            if (output_rows.empty()) {
                return;
            }

            std::vector<u32> reduced;
            reduced.reserve(std::min(candidate_columns.size(), output_rows.size()));
            for (u32 candidate : candidate_columns) {
                while (!reduced.empty()) {
                    const u32 output = output_rows[reduced.size() - 1];
                    const Real incoming = transition_value(candidate, output);
                    const Real incumbent =
                        transition_value(reduced.back(), output);
                    if (incoming < incumbent) {
                        reduced.pop_back();
                    } else {
                        break;
                    }
                }
                if (reduced.size() < output_rows.size()) {
                    reduced.push_back(candidate);
                }
            }

            std::vector<u32> odd_outputs;
            odd_outputs.reserve(output_rows.size() / 2);
            for (std::size_t i = 1; i < output_rows.size(); i += 2) {
                odd_outputs.push_back(output_rows[i]);
            }
            self(self, odd_outputs, reduced);

            std::size_t boundary_position = 0;
            std::size_t previous_upper = 0;
            bool has_previous_upper = false;
            for (std::size_t index = 0, block = 0;
                 index < output_rows.size(); index += 2, ++block) {
                const u32 output = output_rows[index];
                const std::size_t lower_position =
                    has_previous_upper ? previous_upper : 0;
                std::size_t upper_position;

                if (index + 1 < output_rows.size()) {
                    const u32 next_odd_output = output_rows[index + 1];
                    const u32 upper_row =
                        parent[parent_layer + next_odd_output];
                    while (boundary_position < reduced.size() &&
                           reduced[boundary_position] < upper_row) {
                        ++boundary_position;
                    }
                    upper_position = boundary_position;
                    if (upper_position >= reduced.size() ||
                        reduced[upper_position] != upper_row) {
                        throw SegmentationError("SMAWK monotone boundary is missing");
                    }
                } else {
                    upper_position = reduced.size() - 1;
                }

                Real best_value = infinity;
                u32 best_row = reduced[lower_position];
                for (std::size_t position = lower_position;
                     position <= upper_position; ++position) {
                    const u32 candidate = reduced[position];
                    const Real value = transition_value(candidate, output);
                    if (value < best_value) {
                        best_value = value;
                        best_row = candidate;
                    }
                }
                current[output] = best_value;
                parent[parent_layer + output] = best_row;
                previous_upper = upper_position;
                has_previous_upper = true;
            }
        };

        smawk(smawk, outputs, candidates);
        previous.swap(current);
    }

    Result result;
    result.segments = reconstruct(prefixes, sample_count, segment_count, parent);
    result.cost_evaluations =
        static_cast<std::size_t>(evaluations + segment_count);
    Real total = 0.0;
    Real compensation = 0.0;
    for (const Segment& segment : result.segments) {
        Real adjusted = segment.cost - compensation;
        Real next_total = total + adjusted;
        compensation = (next_total - total) - adjusted;
        total = next_total;
    }
    result.total_cost = total;
    return result;
}

Result run_engine(const double* coordinates,
                  const double* weights,
                  std::size_t count,
                  std::size_t segments,
                  Engine engine) {
    const auto start = std::chrono::steady_clock::now();
    Result result;
    if (engine == Engine::smawk) {
        result = solve_smawk(coordinates, weights,
                             static_cast<u32>(count),
                             static_cast<u32>(segments));
    } else {
        result = solve_divide_conquer_rolling(
            coordinates, weights,
            static_cast<u32>(count),
            static_cast<u32>(segments));
    }
    const auto finish = std::chrono::steady_clock::now();
    result.elapsed_ms =
        std::chrono::duration<double, std::milli>(finish - start).count();
    return result;
}

}  // namespace

bool is_valid_input(const double* coordinates,
                  const double* weights,
                  std::size_t sample_count,
                  std::size_t segment_count,
                  std::string* error_out) {
    auto fail = [&](const std::string& message) {
        if (error_out != nullptr) {
            *error_out = message;
        }
        return false;
    };
    if (sample_count == 0) {
        return fail("sample count must be positive");
    }
    if (coordinates == nullptr || weights == nullptr) {
        return fail("coordinate and weight pointers must be non-null");
    }
    if (segment_count == 0 || segment_count > sample_count) {
        return fail("segment count must satisfy 1 <= K <= N");
    }
    if (sample_count > static_cast<std::size_t>(UINT32_MAX)) {
        return fail("sample count exceeds the supported 32-bit index range");
    }
    for (std::size_t i = 0; i < sample_count; ++i) {
        if (!std::isfinite(coordinates[i])) {
            return fail("coordinates must be finite");
        }
        if (!std::isfinite(weights[i])) {
            return fail("weights must be finite");
        }
        if (weights[i] < 0.0) {
            return fail("weights must be non-negative");
        }
        if (i > 0 && coordinates[i] < coordinates[i - 1]) {
            return fail("coordinates must be non-decreasing");
        }
    }
    return true;
}

double weighted_segment_cost(const double* coordinates,
                            const double* weights,
                            std::size_t begin,
                            std::size_t end,
                            double* median_out) {
    if (begin > end) {
        throw SegmentationError("segment begin exceeds end");
    }
    if (end > static_cast<std::size_t>(UINT32_MAX)) {
        throw SegmentationError("segment range exceeds supported index range");
    }
    const u32 b = static_cast<u32>(begin);
    const u32 e = static_cast<u32>(end);
    double total_weight = 0.0;
    double compensation = 0.0;
    for (u32 i = b; i < e; ++i) {
        const double adjusted = weights[i] - compensation;
        const double next = total_weight + adjusted;
        compensation = (next - total_weight) - adjusted;
        total_weight = next;
    }
    u32 median_index = b;
    if (total_weight > 0.0) {
        const double half = total_weight * 0.5;
        double cumulative = 0.0;
        for (u32 i = b; i < e; ++i) {
            cumulative += weights[i];
            if (cumulative >= half) {
                median_index = i;
                break;
            }
        }
    }
    if (median_out != nullptr) {
        *median_out = coordinates[median_index];
    }
    double cost = 0.0;
    compensation = 0.0;
    for (u32 i = b; i < e; ++i) {
        const double deviation = std::fabs(coordinates[i] - coordinates[median_index]);
        const double term = weights[i] * deviation;
        const double adjusted = term - compensation;
        const double next = cost + adjusted;
        compensation = (next - cost) - adjusted;
        cost = next;
    }
    return cost;
}

Result solve_weighted_segments(const double* coordinates,
                             const double* weights,
                             std::size_t sample_count,
                             std::size_t segment_count,
                             const Options& options) {
    std::string error;
    if (!is_valid_input(coordinates, weights, sample_count, segment_count, &error)) {
        throw SegmentationError(error);
    }
    Engine engine = options.engine;
    if (engine == Engine::auto_) {
        engine = Engine::divide_conquer_rolling;
    }
    return run_engine(coordinates, weights, sample_count, segment_count, engine);
}

Result solve_weighted_segments(const std::vector<double>& coordinates,
                             const std::vector<double>& weights,
                             std::size_t segment_count,
                             const Options& options) {
    if (coordinates.size() != weights.size()) {
        throw SegmentationError("coordinate and weight vectors have different sizes");
    }
    return solve_weighted_segments(coordinates.data(), weights.data(),
                                 coordinates.size(), segment_count, options);
}

}  // namespace wsb
