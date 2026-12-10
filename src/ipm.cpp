#include "sparse_lp/ipm.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <utility>

namespace slp {

const char* toString(LpStatus status) {
    switch (status) {
        case LpStatus::Optimal: return "optimal";
        case LpStatus::Infeasible: return "infeasible";
        case LpStatus::Unbounded: return "unbounded";
        case LpStatus::StructurallySingular: return "structurally_singular";
        case LpStatus::NumericalFailure: return "numerical_failure";
        case LpStatus::MaxIterations: return "max_iterations";
        case LpStatus::InvalidProblem: return "invalid_problem";
    }
    return "unknown";
}

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();

double elapsedSeconds(const std::chrono::steady_clock::time_point& start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

struct PreparedProblem {
    LpProblem problem;
    std::vector<int> original_column;
    std::vector<int> split_part;
    std::vector<int> original_to_new;
    int original_n = 0;
};

void validateProblem(const LpProblem& problem) {
    const int m = problem.A.rows();
    const int n = problem.A.cols();
    if (static_cast<int>(problem.b.size()) != m) {
        throw std::invalid_argument("LpProblem b length does not match A rows");
    }
    if (static_cast<int>(problem.c.size()) != n ||
        static_cast<int>(problem.lower.size()) != n ||
        static_cast<int>(problem.upper.size()) != n) {
        throw std::invalid_argument("LpProblem c/bounds length does not match A columns");
    }
    for (int i = 0; i < n; ++i) {
        if (!std::isfinite(problem.c[i])) throw std::invalid_argument("objective contains non-finite value");
        if (!std::isfinite(problem.lower[i]) && problem.lower[i] != -kInf) {
            throw std::invalid_argument("lower bound must be finite or -infinity");
        }
        if (!std::isfinite(problem.upper[i]) && problem.upper[i] != kInf) {
            throw std::invalid_argument("upper bound must be finite or +infinity");
        }
        if (problem.lower[i] > problem.upper[i]) {
            throw std::invalid_argument("variable has lower bound greater than upper bound");
        }
    }
    for (double value : problem.b) {
        if (!std::isfinite(value)) throw std::invalid_argument("rhs contains non-finite value");
    }
}

PreparedProblem prepareProblem(const LpProblem& original) {
    validateProblem(original);
    const int m = original.A.rows();
    const int n = original.A.cols();

    std::vector<int> split_first(n, -1);
    std::vector<int> split_second(n, -1);
    int new_n = 0;
    for (int j = 0; j < n; ++j) {
        const bool free_variable =
            !std::isfinite(original.lower[j]) && !std::isfinite(original.upper[j]);
        if (free_variable) {
            split_first[j] = new_n++;
            split_second[j] = new_n++;
        } else {
            split_first[j] = new_n++;
        }
    }

    PreparedProblem prepared;
    prepared.original_n = n;
    prepared.original_column.resize(new_n);
    prepared.split_part.assign(new_n, -1);
    prepared.original_to_new.assign(n, -1);
    prepared.problem.b = original.b;
    prepared.problem.c.reserve(new_n);
    prepared.problem.lower.reserve(new_n);
    prepared.problem.upper.reserve(new_n);

    for (int j = 0; j < n; ++j) {
        const bool free_variable = split_second[j] != -1;
        const int q1 = split_first[j];
        prepared.original_to_new[j] = q1;
        prepared.original_column[q1] = j;
        prepared.split_part[q1] = free_variable ? 0 : -1;
        prepared.problem.c.push_back(original.c[j]);
        prepared.problem.lower.push_back(original.lower[j]);
        prepared.problem.upper.push_back(original.upper[j]);

        if (free_variable) {
            const int q2 = split_second[j];
            prepared.original_column[q2] = j;
            prepared.split_part[q2] = 1;
            prepared.problem.c.push_back(-original.c[j]);
            prepared.problem.lower.push_back(0.0);
            prepared.problem.upper.push_back(kInf);
            // The first copy also becomes a non-negative split variable.
            prepared.problem.lower[q1] = 0.0;
            prepared.problem.upper[q1] = kInf;
        }
    }

    std::vector<Triplet> triplets;
    triplets.reserve(original.A.nnz() + static_cast<std::size_t>(n));
    const auto& ptr = original.A.rowPtr();
    const auto& idx = original.A.colInd();
    const auto& val = original.A.values();
    for (int row = 0; row < m; ++row) {
        for (int p = ptr[row]; p < ptr[row + 1]; ++p) {
            const int old_col = idx[p];
            const double value = val[p];
            const int q1 = split_first[old_col];
            triplets.push_back({row, q1, value});
            if (split_second[old_col] != -1) {
                triplets.push_back({row, split_second[old_col], -value});
            }
        }
    }
    prepared.problem.A = SparseMatrix(m, new_n, std::move(triplets));
    return prepared;
}

void mapResult(const PreparedProblem& prepared, const LpResult& raw, LpResult& result) {
    const int n = prepared.original_n;
    result.x.assign(n, 0.0);
    result.lower_multiplier.assign(n, 0.0);
    result.upper_multiplier.assign(n, 0.0);

    for (int q = 0; q < static_cast<int>(raw.x.size()); ++q) {
        const int old_col = prepared.original_column[q];
        if (prepared.split_part[q] == 0) {
            result.x[old_col] = raw.x[q];
        } else if (prepared.split_part[q] == 1) {
            result.x[old_col] -= raw.x[q];
        } else {
            result.x[old_col] = raw.x[q];
        }
    }

    result.equality_multiplier = raw.equality_multiplier;
    for (int j = 0; j < n; ++j) {
        const int q = prepared.original_to_new[j];
        if (q >= 0 && q < static_cast<int>(raw.lower_multiplier.size()) &&
            prepared.split_part[q] == -1) {
            result.lower_multiplier[j] = raw.lower_multiplier[q];
            result.upper_multiplier[j] = raw.upper_multiplier[q];
        }
    }
}

LpResult runInteriorPoint(const LpProblem& problem, const LpOptions& options) {
    const auto wall_start = std::chrono::steady_clock::now();
    LpResult result;
    const int m = problem.A.rows();
    const int n = problem.A.cols();

    SparseNewtonSolver newton(problem.A, options.newton);

    std::vector<double> x(n), y(m, 0.0), z(n, 0.0), w(n, 0.0);
    for (int i = 0; i < n; ++i) {
        const double lo = problem.lower[i];
        const double hi = problem.upper[i];
        if (std::isfinite(lo) && std::isfinite(hi)) {
            if (lo >= hi) {
                result.status = LpStatus::InvalidProblem;
                result.message = "interior-point component requires a positive bound interval";
                result.solve_seconds = elapsedSeconds(wall_start);
                return result;
            }
            x[i] = lo + 0.35 * (hi - lo);
        } else if (std::isfinite(lo)) {
            x[i] = lo + std::max(1.0, 0.05 * std::max(std::abs(lo), 1.0));
        } else if (std::isfinite(hi)) {
            x[i] = hi - std::max(1.0, 0.05 * std::max(std::abs(hi), 1.0));
        } else {
            x[i] = 1.0;
        }
        if (std::isfinite(lo)) z[i] = 1.0;
        if (std::isfinite(hi)) w[i] = 1.0;
    }

    std::vector<double> rp(m), rd(n), aty(n), ax(m);
    std::vector<double> r_lower(n), r_upper(n), diagonal(n), qstat(n);
    std::vector<double> scale(n), rhs(m), direction_y(m), direction_x(n);
    std::vector<double> direction_z(n), direction_w(n);
    std::vector<double> affine_y(m), affine_x(n), affine_z(n), affine_w(n);
    std::vector<double> quad_lower(n), quad_upper(n);
    std::vector<double> scaled_q(n);

    auto compute_newton_direction = [&](double mu_target,
                                        const std::vector<double>& quadratic_lower,
                                        const std::vector<double>& quadratic_upper,
                                        const char* phase,
                                        std::vector<double>& out_y,
                                        std::vector<double>& out_x,
                                        std::vector<double>& out_z,
                                        std::vector<double>& out_w,
                                        NewtonSolveDiagnostics& newton_diag) -> bool {
        std::fill(diagonal.begin(), diagonal.end(), 0.0);
        qstat = rd;
        std::fill(r_lower.begin(), r_lower.end(), 0.0);
        std::fill(r_upper.begin(), r_upper.end(), 0.0);

        for (int i = 0; i < n; ++i) {
            if (std::isfinite(problem.lower[i])) {
                const double p = x[i] - problem.lower[i];
                if (p <= 0.0 || !std::isfinite(p) || z[i] <= 0.0) {
                    result.status = LpStatus::NumericalFailure;
                    result.message = "lower bound interior point violated";
                    result.solve_seconds = elapsedSeconds(wall_start);
                    return false;
                }
                r_lower[i] = mu_target - p * z[i] - quadratic_lower[i];
                diagonal[i] += z[i] / p;
                qstat[i] -= r_lower[i] / p;
            }
            if (std::isfinite(problem.upper[i])) {
                const double q = problem.upper[i] - x[i];
                if (q <= 0.0 || !std::isfinite(q) || w[i] <= 0.0) {
                    result.status = LpStatus::NumericalFailure;
                    result.message = "upper bound interior point violated";
                    result.solve_seconds = elapsedSeconds(wall_start);
                    return false;
                }
                r_upper[i] = mu_target - q * w[i] + quadratic_upper[i];
                diagonal[i] += w[i] / q;
                qstat[i] += r_upper[i] / q;
            }
            if (diagonal[i] <= 0.0 || !std::isfinite(diagonal[i])) {
                result.status = LpStatus::InvalidProblem;
                result.message = "variable has no finite bound and was not split";
                result.solve_seconds = elapsedSeconds(wall_start);
                return false;
            }
            scale[i] = 1.0 / diagonal[i];
            if (options.max_reduced_scale > 0.0) {
                scale[i] = std::min(scale[i], options.max_reduced_scale);
            }
        }
        double scale_min = std::numeric_limits<double>::infinity();
        double scale_max = 0.0;
        for (double value : scale) {
            scale_min = std::min(scale_min, value);
            scale_max = std::max(scale_max, value);
        }

        for (int i = 0; i < n; ++i) scaled_q[i] = scale[i] * qstat[i];
        problem.A.multiply(scaled_q.data(), rhs.data());
        for (int i = 0; i < m; ++i) rhs[i] += rp[i];

        if (!newton.solve(scale, rhs, out_y, newton_diag)) {
            result.status = newton_diag.status == FactorStatus::StructurallySingular
                               ? LpStatus::StructurallySingular
                               : LpStatus::NumericalFailure;
            result.message = std::string(phase) + ": " + newton_diag.message +
                             " (relative residual " +
                             std::to_string(newton_diag.relative_residual) +
                             ", min pivot " + std::to_string(newton_diag.minimum_pivot) +
                             ", scale [" + std::to_string(scale_min) + ", " +
                             std::to_string(scale_max) + "])";
            result.solve_seconds = elapsedSeconds(wall_start);
            return false;
        }

        problem.A.multiplyTranspose(out_y.data(), aty.data());
        for (int i = 0; i < n; ++i) {
            out_x[i] = scale[i] * (aty[i] - qstat[i]);
            out_z[i] = 0.0;
            out_w[i] = 0.0;
            if (std::isfinite(problem.lower[i])) {
                const double p = x[i] - problem.lower[i];
                out_z[i] = (r_lower[i] - z[i] * out_x[i]) / p;
            }
            if (std::isfinite(problem.upper[i])) {
                const double q = problem.upper[i] - x[i];
                out_w[i] = (r_upper[i] + w[i] * out_x[i]) / q;
            }
        }
        return true;
    };

    auto boundary_step_lengths = [&](const std::vector<double>& dx,
                                     const std::vector<double>& dz,
                                     const std::vector<double>& dw) {
        double alpha_x = 1.0;
        double alpha_d = 1.0;
        for (int i = 0; i < n; ++i) {
            if (std::isfinite(problem.lower[i])) {
                const double gap_lower = x[i] - problem.lower[i];
                if (dx[i] < 0.0) {
                    alpha_x = std::min(alpha_x,
                                       options.step_safety * gap_lower / (-dx[i]));
                }
                if (dz[i] < 0.0) {
                    alpha_d = std::min(alpha_d,
                                       options.step_safety * z[i] / (-dz[i]));
                }
            }
            if (std::isfinite(problem.upper[i])) {
                const double gap_upper = problem.upper[i] - x[i];
                if (dx[i] > 0.0) {
                    alpha_x = std::min(alpha_x,
                                       options.step_safety * gap_upper / dx[i]);
                }
                if (dw[i] < 0.0) {
                    alpha_d = std::min(alpha_d,
                                       options.step_safety * w[i] / (-dw[i]));
                }
            }
        }
        if (!std::isfinite(alpha_x) || alpha_x <= 0.0) alpha_x = 1.0e-12;
        if (!std::isfinite(alpha_d) || alpha_d <= 0.0) alpha_d = 1.0e-12;
        return std::pair<double, double>{alpha_x, alpha_d};
    };

    double last_alpha = 1.0;
    int low_progress_count = 0;

    for (int iteration = 0; iteration < options.max_iterations; ++iteration) {
        problem.A.multiply(x.data(), ax.data());
        for (int i = 0; i < m; ++i) rp[i] = problem.b[i] - ax[i];
        problem.A.multiplyTranspose(y.data(), aty.data());
        for (int i = 0; i < n; ++i) {
            rd[i] = problem.c[i] - aty[i] - z[i] + w[i];
        }

        const double rp_inf = vectorNormInf(rp);
        const double rd_inf = vectorNormInf(rd);
        double gap = 0.0;
        int bound_sides = 0;
        for (int i = 0; i < n; ++i) {
            if (std::isfinite(problem.lower[i])) {
                gap += (x[i] - problem.lower[i]) * z[i];
                ++bound_sides;
            }
            if (std::isfinite(problem.upper[i])) {
                gap += (problem.upper[i] - x[i]) * w[i];
                ++bound_sides;
            }
        }
        const double objective = dot(problem.c, x);

        result.iterations = iteration;
        result.gap_history.push_back(gap);
        result.primal_residual_history.push_back(rp_inf);
        result.dual_residual_history.push_back(rd_inf);
        result.step_history.push_back(last_alpha);

        if (options.verbose) {
            std::cout << "iter=" << iteration
                      << " gap=" << std::scientific << gap
                      << " rp=" << rp_inf << " rd=" << rd_inf
                      << " alpha=" << last_alpha << '\n';
        }

        const double rhs_scale = std::max(1.0, vectorNormInf(problem.b));
        const double cost_scale = std::max(1.0, vectorNormInf(problem.c));
        const bool absolute_converged =
            gap <= options.gap_tolerance &&
            rp_inf <= options.residual_tolerance &&
            rd_inf <= options.residual_tolerance;
        const bool scaled_converged =
            gap <= options.normalized_tolerance * std::max(1.0, std::abs(objective)) &&
            rp_inf <= options.normalized_tolerance * rhs_scale &&
            rd_inf <= options.normalized_tolerance * cost_scale &&
            gap <= 1.0e-7;
        if (absolute_converged || scaled_converged) {
            result.status = LpStatus::Optimal;
            result.message = "primal-dual gap and residuals below tolerance";
            result.duality_gap = gap;
            result.primal_residual_inf = rp_inf;
            result.dual_residual_inf = rd_inf;
            result.primal_residual_norm = rp_inf / rhs_scale;
            result.dual_residual_norm = rd_inf / cost_scale;
            result.objective = objective;
            result.x = x;
            result.equality_multiplier = y;
            result.lower_multiplier = z;
            result.upper_multiplier = w;
            result.solve_seconds = elapsedSeconds(wall_start);
            return result;
        }

        // A bounded polyhedral feasibility contradiction leaves a non-zero
        // equality residual while the primal step collapses against a bound.
        if (iteration >= 4 && rp_inf > 1.0e-6 * rhs_scale &&
            last_alpha < 1.0e-6) {
            result.status = LpStatus::Infeasible;
            result.message = "equality residual stalls at bounds; no feasible interior point";
            result.duality_gap = gap;
            result.primal_residual_inf = rp_inf;
            result.dual_residual_inf = rd_inf;
            result.primal_residual_norm = rp_inf / rhs_scale;
            result.dual_residual_norm = rd_inf / cost_scale;
            result.objective = objective;
            result.iterations = iteration;
            result.x = x;
            result.equality_multiplier = y;
            result.lower_multiplier = z;
            result.upper_multiplier = w;
            result.solve_seconds = elapsedSeconds(wall_start);
            return result;
        }

        if (iteration >= 3 && rp_inf > 1.0e-5 * rhs_scale &&
            last_alpha < 1.0e-5) {
            ++low_progress_count;
        } else {
            low_progress_count = 0;
        }
        if (low_progress_count >= options.stall_iterations) {
            if (rp_inf > 1.0e-6 * rhs_scale) {
                result.status = LpStatus::Infeasible;
                result.message = "equality/bound feasibility cannot be restored; primal residual stalls";
            } else {
                result.status = LpStatus::NumericalFailure;
                result.message = "interior-point progress stalled";
            }
            result.duality_gap = gap;
            result.primal_residual_inf = rp_inf;
            result.dual_residual_inf = rd_inf;
            result.objective = objective;
            result.x = x;
            result.equality_multiplier = y;
            result.lower_multiplier = z;
            result.upper_multiplier = w;
            result.solve_seconds = elapsedSeconds(wall_start);
            return result;
        }

        const double mu_average = gap / std::max(1, bound_sides);
        std::fill(quad_lower.begin(), quad_lower.end(), 0.0);
        std::fill(quad_upper.begin(), quad_upper.end(), 0.0);

        NewtonSolveDiagnostics predictor_diag;
        if (!compute_newton_direction(0.0, quad_lower, quad_upper,
                                      "predictor",
                                      affine_y, affine_x, affine_z, affine_w,
                                      predictor_diag)) {
            result.iterations = iteration;
            result.last_newton = predictor_diag;
            return result;
        }

        const auto [affine_alpha_x, affine_alpha_d] =
            boundary_step_lengths(affine_x, affine_z, affine_w);
        double affine_gap = 0.0;
        for (int i = 0; i < n; ++i) {
            if (std::isfinite(problem.lower[i])) {
                const double lower_gap = x[i] - problem.lower[i];
                const double predicted_gap =
                    lower_gap + affine_alpha_x * affine_x[i];
                const double predicted_multiplier =
                    z[i] + affine_alpha_d * affine_z[i];
                affine_gap += predicted_gap * predicted_multiplier;
            }
            if (std::isfinite(problem.upper[i])) {
                const double upper_gap = problem.upper[i] - x[i];
                const double predicted_gap =
                    upper_gap - affine_alpha_x * affine_x[i];
                const double predicted_multiplier =
                    w[i] + affine_alpha_d * affine_w[i];
                affine_gap += predicted_gap * predicted_multiplier;
            }
        }

        const double mu_affine = affine_gap / std::max(1, bound_sides);
        const double progress_ratio = mu_affine / std::max(mu_average, 1.0e-300);
        const double sigma = std::clamp(progress_ratio * progress_ratio * progress_ratio,
                                       1.0e-5, 0.5);
        const double mu_center = sigma * mu_average;

        for (int i = 0; i < n; ++i) {
            if (std::isfinite(problem.lower[i])) {
                quad_lower[i] = affine_x[i] * affine_z[i];
            }
            if (std::isfinite(problem.upper[i])) {
                quad_upper[i] = affine_x[i] * affine_w[i];
            }
        }

        NewtonSolveDiagnostics corrector_diag;
        if (!compute_newton_direction(mu_center, quad_lower, quad_upper,
                                      "corrector",
                                      direction_y, direction_x, direction_z,
                                      direction_w, corrector_diag)) {
            result.iterations = iteration;
            result.last_newton = corrector_diag;
            return result;
        }
        result.last_newton = corrector_diag;

        const auto [alpha_x, alpha_d] =
            boundary_step_lengths(direction_x, direction_z, direction_w);
        const double alpha = std::min(alpha_x, alpha_d);
        last_alpha = alpha;

        if (options.verbose) {
            std::cout << "  mehrotra sigma=" << sigma
                      << " mu_aff=" << std::scientific << mu_affine
                      << " alpha=" << std::fixed << std::setprecision(4) << alpha
                      << " newton_rel=" << std::scientific
                      << corrector_diag.relative_residual << '\n';
        }

        for (int i = 0; i < n; ++i) {
            x[i] += alpha * direction_x[i];
            z[i] += alpha * direction_z[i];
            w[i] += alpha * direction_w[i];
        }
        for (int i = 0; i < m; ++i) y[i] += alpha * direction_y[i];
    }

    const double final_x_inf = vectorNormInf(x);
    const double final_objective = dot(problem.c, x);
    bool has_unbounded_upper_side = false;
    for (double upper_bound : problem.upper) {
        if (!std::isfinite(upper_bound)) has_unbounded_upper_side = true;
    }
    const double cost_inf = std::max(1.0, vectorNormInf(problem.c));
    const bool diverging_along_recession =
        has_unbounded_upper_side &&
        (!std::isfinite(final_objective) ||
         final_objective < -1.0e8 * cost_inf ||
         final_x_inf > 1.0e9);

    if (diverging_along_recession) {
        result.status = LpStatus::Unbounded;
        result.message = "objective and primal trajectory diverge along an unbounded recession direction";
    } else {
        result.status = LpStatus::MaxIterations;
        result.message = "interior point reached maximum iterations without convergence";
    }
    result.iterations = options.max_iterations;
    result.x = x;
    result.equality_multiplier = y;
    result.lower_multiplier = z;
    result.upper_multiplier = w;
    result.objective = final_objective;
    if (!result.gap_history.empty()) result.duality_gap = result.gap_history.back();
    if (!result.primal_residual_history.empty()) {
        result.primal_residual_inf = result.primal_residual_history.back();
        result.dual_residual_inf = result.dual_residual_history.back();
    }
    result.solve_seconds = elapsedSeconds(wall_start);
    return result;
}

}  // namespace

LpSolver::LpSolver(LpOptions options) : options_(std::move(options)) {}

LpResult LpSolver::solve(const LpProblem& problem) const {
    const auto start = std::chrono::steady_clock::now();
    PreparedProblem prepared = prepareProblem(problem);
    LpResult raw = runInteriorPoint(prepared.problem, options_);

    LpResult result = raw;
    if (raw.status == LpStatus::Optimal) {
        mapResult(prepared, raw, result);
        result.objective = dot(problem.c, result.x);
        result.solve_seconds = elapsedSeconds(start);
    } else {
        // Still map the best current primal point for diagnostics.
        mapResult(prepared, raw, result);
        result.objective = dot(problem.c, result.x);
        result.solve_seconds = elapsedSeconds(start);
    }
    return result;
}

}  // namespace slp
