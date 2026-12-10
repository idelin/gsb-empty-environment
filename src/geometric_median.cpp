#include "gsm/geometric_median.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace gsm {

namespace {

bool valid_point(const Point& point) {
    return std::isfinite(point.x) && std::isfinite(point.y) &&
           std::isfinite(point.weight) && point.weight >= 0.0;
}

double normalized_distance(double dx, double dy) {
    return std::sqrt(dx * dx + dy * dy);
}

double objective_fast(std::span<const Point> points, double x, double y) {
    double sum = 0.0;
    double compensation = 0.0;
    for (const Point& point : points) {
        const double dx = point.x - x;
        const double dy = point.y - y;
        const double distance = normalized_distance(dx, dy);
        const double value = point.weight * distance;
        const double adjusted = value - compensation;
        const double next_sum = sum + adjusted;
        compensation = (next_sum - sum) - adjusted;
        sum = next_sum;
    }
    return sum;
}

}  // namespace

const char* status_name(Status status) {
    switch (status) {
        case Status::Ok:
            return "ok";
        case Status::EmptyInput:
            return "empty-input";
        case Status::InvalidPoint:
            return "invalid-point";
        case Status::ZeroTotalWeight:
            return "zero-total-weight";
        case Status::NotConverged:
            return "not-converged";
    }
    return "unknown";
}

double GeometricMedianSolver::weighted_objective(
        std::span<const Point> points, double x, double y) {
    long double total = 0.0L;
    for (const Point& point : points) {
        const long double dx = static_cast<long double>(point.x) - x;
        const long double dy = static_cast<long double>(point.y) - y;
        total += static_cast<long double>(point.weight) *
                 std::hypot(dx, dy);
    }
    return static_cast<double>(total);
}

GeometricMedianSolver::GeometricMedianSolver(std::size_t capacity) {
    reserve(capacity);
}

void GeometricMedianSolver::reserve(std::size_t capacity) {
    nodes_.reserve(capacity);
    line_entries_.reserve(capacity);
}

std::size_t GeometricMedianSolver::working_memory_bytes() const noexcept {
    return nodes_.capacity() * sizeof(Node) +
           line_entries_.capacity() * sizeof(LineEntry);
}

bool GeometricMedianSolver::active_optimum(
        double x, double y, double tolerance, double* residual) const {
    long double gradient_x = 0.0L;
    long double gradient_y = 0.0L;
    long double singular_weight = 0.0L;

    for (const Node& node : nodes_) {
        const long double dx = static_cast<long double>(x) - node.x;
        const long double dy = static_cast<long double>(y) - node.y;
        const long double distance = std::sqrt(dx * dx + dy * dy);

        if (distance == 0.0L) {
            singular_weight += node.weight;
            continue;
        }

        gradient_x += static_cast<long double>(node.weight) * dx / distance;
        gradient_y += static_cast<long double>(node.weight) * dy / distance;
    }

    const long double gradient_norm =
            std::hypot(gradient_x, gradient_y);
    if (residual != nullptr) {
        *residual = static_cast<double>(gradient_norm);
    }

    const long double scale =
            std::max(1.0L, std::max(singular_weight, gradient_norm));
    return gradient_norm <=
           singular_weight + static_cast<long double>(tolerance) * scale;
}

double GeometricMedianSolver::evaluate_normalized(double x, double y) const {
    double total = 0.0;
    for (const Node& node : nodes_) {
        const double dx = node.x - x;
        const double dy = node.y - y;
        total += node.weight * normalized_distance(dx, dy);
    }
    return total;
}

Result GeometricMedianSolver::solve(
        std::span<const Point> points, const Options& options) {
    Result result;

    if (points.empty()) {
        result.status = Status::EmptyInput;
        return result;
    }

    const std::size_t count = points.size();
    const double origin_x = points[0].x;
    const double origin_y = points[0].y;

    double weight_max = 0.0;
    std::size_t heavy_index = 0;
    long double weight_sum = 0.0L;
    double coordinate_scale = 0.0;

    for (std::size_t i = 0; i < count; ++i) {
        const Point& point = points[i];
        if (!valid_point(point)) {
            result.status = Status::InvalidPoint;
            return result;
        }

        weight_sum += static_cast<long double>(point.weight);
        if (point.weight > weight_max) {
            weight_max = point.weight;
            heavy_index = i;
        }

        const double dx = point.x - origin_x;
        const double dy = point.y - origin_y;
        coordinate_scale = std::max(
                coordinate_scale, std::max(std::fabs(dx), std::fabs(dy)));
    }

    if (weight_sum == 0.0L) {
        result.x = origin_x;
        result.y = origin_y;
        result.objective = 0.0;
        result.iterations = 1;
        result.status = Status::ZeroTotalWeight;
        return result;
    }

    if (coordinate_scale == 0.0) {
        result.x = origin_x;
        result.y = origin_y;
        result.objective = objective_fast(points, origin_x, origin_y);
        result.iterations = 1;
        result.active_sample = true;
        result.status = Status::Ok;
        return result;
    }

    if (static_cast<long double>(weight_max) >=
        weight_sum - static_cast<long double>(weight_max)) {
        const Point& median = points[heavy_index];
        result.x = median.x;
        result.y = median.y;
        result.objective = objective_fast(points, median.x, median.y);
        result.iterations = 1;
        result.active_sample = true;
        result.status = Status::Ok;
        return result;
    }

    nodes_.resize(count);

    long double centroid_x = 0.0L;
    long double centroid_y = 0.0L;
    long double normalized_weight_sum = 0.0L;
    std::size_t anchor_index = 0;
    double anchor_radius_squared = -1.0;

    for (std::size_t i = 0; i < count; ++i) {
        const Point& point = points[i];
        const double x = (point.x - origin_x) / coordinate_scale;
        const double y = (point.y - origin_y) / coordinate_scale;
        const double weight = point.weight / weight_max;

        nodes_[i] = {x, y, weight};

        centroid_x += static_cast<long double>(weight) * x;
        centroid_y += static_cast<long double>(weight) * y;
        normalized_weight_sum += weight;

        const double radius_squared = x * x + y * y;
        if (radius_squared > anchor_radius_squared) {
            anchor_radius_squared = radius_squared;
            anchor_index = i;
        }
    }

    double start_x = static_cast<double>(centroid_x / normalized_weight_sum);
    double start_y = static_cast<double>(centroid_y / normalized_weight_sum);

    if (options.check_active_sample) {
        double candidate_residual = 0.0;
        if (active_optimum(nodes_[heavy_index].x,
                           nodes_[heavy_index].y,
                           options.kkt_tolerance,
                           &candidate_residual)) {
            const Point& median = points[heavy_index];
            Result active_result;
            active_result.x = median.x;
            active_result.y = median.y;
            active_result.objective =
                    objective_fast(points, median.x, median.y);
            active_result.kkt_residual = candidate_residual;
            active_result.iterations = 2;
            active_result.status = Status::Ok;
            active_result.active_sample = true;
            return active_result;
        }
    }

    bool collinear = false;
    double line_x = 0.0;
    double line_y = 0.0;

    if (options.detect_collinear) {
        line_x = nodes_[anchor_index].x;
        line_y = nodes_[anchor_index].y;
        const double line_length = std::hypot(line_x, line_y);

        if (line_length > 0.0) {
            line_x /= line_length;
            line_y /= line_length;

            double maximum_cross = 0.0;
            for (const Node& node : nodes_) {
                const double cross =
                        node.x * line_y - node.y * line_x;
                maximum_cross = std::max(maximum_cross, std::fabs(cross));
            }

            collinear = maximum_cross <= options.collinear_tolerance;
        }
    }

    if (collinear) {
        return solve_collinear(points, origin_x, origin_y,
                                coordinate_scale, line_x, line_y, options);
    }

    return solve_general(points, origin_x, origin_y, coordinate_scale,
                         start_x, start_y, options);
}

Result GeometricMedianSolver::solve_collinear(
        std::span<const Point> points, double origin_x, double origin_y,
        double scale, double line_x, double line_y,
        const Options& options) {
    const std::size_t count = nodes_.size();
    line_entries_.resize(count);

    for (std::size_t i = 0; i < count; ++i) {
        const double projection =
                nodes_[i].x * line_x + nodes_[i].y * line_y;
        line_entries_[i] = {projection, static_cast<std::uint32_t>(i)};
    }

    std::sort(line_entries_.begin(), line_entries_.end(),
              [](const LineEntry& left, const LineEntry& right) {
                  if (left.projection != right.projection) {
                      return left.projection < right.projection;
                  }
                  return left.index < right.index;
              });

    long double total_weight = 0.0L;
    for (const Node& node : nodes_) {
        total_weight += node.weight;
    }

    long double accumulated_weight = 0.0L;
    std::uint32_t selected = line_entries_.back().index;
    for (const LineEntry& entry : line_entries_) {
        accumulated_weight += nodes_[entry.index].weight;
        if (accumulated_weight * 2.0L >= total_weight) {
            selected = entry.index;
            break;
        }
    }

    const Point& candidate = points[selected];
    const double start_x = (candidate.x - origin_x) / scale;
    const double start_y = (candidate.y - origin_y) / scale;

    if (options.check_active_sample) {
        double residual = 0.0;
        if (active_optimum(start_x, start_y, options.kkt_tolerance,
                           &residual)) {
            Result result;
            result.x = candidate.x;
            result.y = candidate.y;
            result.objective =
                    objective_fast(points, candidate.x, candidate.y);
            result.kkt_residual = residual;
            result.iterations = 2;
            result.status = Status::Ok;
            result.collinear = true;
            result.active_sample = true;
            return result;
        }
    }

    Result result = solve_general(points, origin_x, origin_y, scale,
                                  start_x, start_y, options);
    result.collinear = true;
    result.iterations += 1;
    return result;
}

Result GeometricMedianSolver::solve_general(
        std::span<const Point> points, double origin_x, double origin_y,
        double scale, double initial_x, double initial_y,
        const Options& options) {
    Result result;
    result.status = Status::Ok;

    double x = initial_x;
    double y = initial_y;
    int scans = 0;
    bool converged = false;
    double last_move = std::numeric_limits<double>::infinity();
    double last_gradient = std::numeric_limits<double>::infinity();

    auto return_active = [&](std::size_t index, double residual) -> Result {
        const Point& median = points[index];
        Result active;
        active.x = median.x;
        active.y = median.y;
        active.objective = objective_fast(points, median.x, median.y);
        active.kkt_residual = residual;
        active.iterations = scans;
        active.status = Status::Ok;
        active.active_sample = true;
        return active;
    };

    const int weiszfeld_steps = std::max(0, options.weiszfeld_steps);
    for (int step = 0; step < weiszfeld_steps; ++step) {
        double numerator_x = 0.0;
        double numerator_y = 0.0;
        double denominator = 0.0;
        double gradient_x = 0.0;
        double gradient_y = 0.0;
        double singular_weight = 0.0;
        std::size_t singular_index = nodes_.size();

        for (std::size_t i = 0; i < nodes_.size(); ++i) {
            const Node& node = nodes_[i];
            const double dx = node.x - x;
            const double dy = node.y - y;
            const double distance_squared = dx * dx + dy * dy;

            if (distance_squared == 0.0) {
                singular_weight += node.weight;
                singular_index = i;
                continue;
            }

            const double distance = normalized_distance(dx, dy);
            const double inverse_distance = 1.0 / distance;
            const double weighted_inverse = node.weight * inverse_distance;

            numerator_x += weighted_inverse * node.x;
            numerator_y += weighted_inverse * node.y;
            denominator += weighted_inverse;

            gradient_x -= node.weight * dx * inverse_distance;
            gradient_y -= node.weight * dy * inverse_distance;
        }

        ++scans;
        last_gradient = std::hypot(gradient_x, gradient_y);

        if (singular_weight > 0.0 && options.check_active_sample) {
            double residual = 0.0;
            if (active_optimum(x, y, options.kkt_tolerance, &residual)) {
                return return_active(singular_index, residual);
            }
        }

        if (!(denominator > 0.0) || !std::isfinite(numerator_x) ||
            !std::isfinite(numerator_y)) {
            break;
        }

        const double next_x = numerator_x / denominator;
        const double next_y = numerator_y / denominator;
        last_move = std::hypot(next_x - x, next_y - y);
        x = next_x;
        y = next_y;

        if (last_move <= options.step_tolerance) {
            converged = true;
            break;
        }
    }

    for (int iteration = 0; iteration < options.max_newton_iterations;
         ++iteration) {
        double gradient_x = 0.0;
        double gradient_y = 0.0;
        double hessian_xx = 0.0;
        double hessian_yy = 0.0;
        double hessian_xy = 0.0;
        double current_objective = 0.0;
        double weiszfeld_x = 0.0;
        double weiszfeld_y = 0.0;
        double weiszfeld_denominator = 0.0;
        double singular_weight = 0.0;
        std::size_t singular_index = nodes_.size();

        for (std::size_t i = 0; i < nodes_.size(); ++i) {
            const Node& node = nodes_[i];
            const double dx = node.x - x;
            const double dy = node.y - y;
            const double distance_squared = dx * dx + dy * dy;

            if (distance_squared == 0.0) {
                singular_weight += node.weight;
                singular_index = i;
                continue;
            }

            const double distance = normalized_distance(dx, dy);
            const double inverse_distance = 1.0 / distance;
            const double inverse_distance_cubed =
                    inverse_distance * inverse_distance * inverse_distance;

            gradient_x -= node.weight * dx * inverse_distance;
            gradient_y -= node.weight * dy * inverse_distance;

            hessian_xx += node.weight * dy * dy * inverse_distance_cubed;
            hessian_yy += node.weight * dx * dx * inverse_distance_cubed;
            hessian_xy -= node.weight * dx * dy * inverse_distance_cubed;

            current_objective += node.weight * distance;

            const double weighted_inverse = node.weight * inverse_distance;
            weiszfeld_x += weighted_inverse * node.x;
            weiszfeld_y += weighted_inverse * node.y;
            weiszfeld_denominator += weighted_inverse;
        }

        ++scans;
        last_gradient = std::hypot(gradient_x, gradient_y);

        if (singular_weight > 0.0 && options.check_active_sample) {
            double residual = 0.0;
            if (active_optimum(x, y, options.kkt_tolerance, &residual)) {
                return return_active(singular_index, residual);
            }
        }

        if (last_gradient <= options.kkt_tolerance) {
            converged = true;
            break;
        }

        const double hessian_scale = std::max({
                1.0, std::fabs(hessian_xx), std::fabs(hessian_yy),
                std::fabs(hessian_xy)});
        const double hessian_trace = hessian_xx + hessian_yy;
        const double difference = hessian_xx - hessian_yy;
        const double discriminant = std::sqrt(std::max(
                0.0, difference * difference +
                         4.0 * hessian_xy * hessian_xy));
        const double minimum_eigenvalue =
                (hessian_trace - discriminant) * 0.5;
        const double maximum_eigenvalue =
                (hessian_trace + discriminant) * 0.5;

        double regularization = 0.0;
        if (!std::isfinite(hessian_trace) || !std::isfinite(discriminant) ||
            minimum_eigenvalue < 0.0) {
            regularization = 1.0e-12 * hessian_scale;
        } else if (maximum_eigenvalue > 0.0 &&
                   minimum_eigenvalue <= 1.0e-12 * maximum_eigenvalue) {
            regularization = 1.0e-12 * hessian_scale;
        }

        const double matrix_xx = hessian_xx + regularization;
        const double matrix_yy = hessian_yy + regularization;
        const double matrix_xy = hessian_xy;
        const double determinant =
                matrix_xx * matrix_yy - matrix_xy * matrix_xy;

        double step_x = 0.0;
        double step_y = 0.0;
        bool newton_valid = determinant > 0.0 && std::isfinite(determinant);

        if (newton_valid) {
            const double right_x = -gradient_x;
            const double right_y = -gradient_y;
            step_x = (right_x * matrix_yy - matrix_xy * right_y) /
                     determinant;
            step_y = (matrix_xx * right_y - matrix_xy * right_x) /
                     determinant;

            const double step_norm = std::hypot(step_x, step_y);
            if (!std::isfinite(step_x) || !std::isfinite(step_y) ||
                step_norm > 1.0e6) {
                newton_valid = false;
            }
        }

        const double directional_derivative =
                gradient_x * step_x + gradient_y * step_y;

        if (!newton_valid || !(directional_derivative < 0.0)) {
            if (weiszfeld_denominator > 0.0) {
                const double next_x =
                        weiszfeld_x / weiszfeld_denominator;
                const double next_y =
                        weiszfeld_y / weiszfeld_denominator;
                last_move = std::hypot(next_x - x, next_y - y);
                x = next_x;
                y = next_y;
                if (last_move <= options.step_tolerance) {
                    converged = true;
                    break;
                }
            } else {
                break;
            }
            continue;
        }

        const double full_step = std::hypot(step_x, step_y);

        if (full_step <= options.step_tolerance) {
            x += step_x;
            y += step_y;
            last_move = full_step;
            converged = true;
            break;
        }

        double damping = 1.0;
        constexpr double tail_step_limit = 1.0e-5;
        constexpr double trust_step_limit = 0.25;

        if (full_step > tail_step_limit) {
            double line_step = 1.0;
            if (full_step > trust_step_limit) {
                line_step = trust_step_limit / full_step;
            }
            const double maximum_damping = std::min(1.0, line_step);

            double trial_x = x + line_step * step_x;
            double trial_y = y + line_step * step_y;
            double trial_objective = evaluate_normalized(trial_x, trial_y);
            double accepted_step = 0.0;

            for (int line_search = 0;
                 line_search < options.max_line_search_trials;
                 ++line_search) {
                if (std::isfinite(trial_objective) &&
                    trial_objective <= current_objective +
                            1.0e-4 * line_step * directional_derivative) {
                    accepted_step = line_step;
                    break;
                }

                line_step *= 0.5;
                trial_x = x + line_step * step_x;
                trial_y = y + line_step * step_y;
                trial_objective = evaluate_normalized(trial_x, trial_y);
            }

            if (accepted_step > 0.0) {
                damping = accepted_step;
            } else {
                damping = std::min(0.5, maximum_damping);
            }
        }

        last_move = damping * full_step;
        x += damping * step_x;
        y += damping * step_y;

        if (last_move <= options.step_tolerance) {
            converged = true;
            break;
        }
    }

    result.x = origin_x + scale * x;
    result.y = origin_y + scale * y;
    result.objective = objective_fast(points, result.x, result.y);
    result.kkt_residual = last_gradient;
    result.iterations = scans;
    result.collinear = false;
    result.active_sample = false;
    result.status = (converged || last_move <= 1.0e-10)
                            ? Status::Ok
                            : Status::NotConverged;
    return result;
}

std::vector<Result> GeometricMedianSolver::solve_batch(
        std::span<const GroupView> groups, const Options& options) {
    std::vector<Result> results;
    results.reserve(groups.size());
    for (const GroupView& group : groups) {
        results.push_back(solve(group.points, options));
    }
    return results;
}

Result geometric_median(std::span<const Point> points,
                         const Options& options) {
    GeometricMedianSolver solver;
    return solver.solve(points, options);
}

std::vector<Result> solve_geometric_median_batch(
        std::span<const GroupView> groups, const Options& options) {
    GeometricMedianSolver solver;
    return solver.solve_batch(groups, options);
}

}  // namespace gsm
