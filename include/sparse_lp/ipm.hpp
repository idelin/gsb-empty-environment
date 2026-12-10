#pragma once

#include "sparse_lp/newton_solver.hpp"

#include <string>
#include <vector>

namespace slp {

enum class LpStatus {
    Optimal,
    Infeasible,
    Unbounded,
    StructurallySingular,
    NumericalFailure,
    MaxIterations,
    InvalidProblem
};

const char* toString(LpStatus status);

struct LpProblem {
    SparseMatrix A;
    std::vector<double> b;
    std::vector<double> c;
    std::vector<double> lower;
    std::vector<double> upper;
};

struct LpOptions {
    int max_iterations = 70;

    // Absolute stopping targets for the benchmark's unit-scale models.  The
    // implementation also tracks scale-normalized metrics for larger data.
    double gap_tolerance = 1.0e-9;
    double residual_tolerance = 1.0e-9;
    double normalized_tolerance = 1.0e-11;

    double centering_factor = 0.12;
    double step_safety = 0.9995;
    double max_reduced_scale = 1.0e8;
    int stall_iterations = 12;
    bool verbose = false;

    NewtonOptions newton;
};

struct LpResult {
    LpStatus status = LpStatus::InvalidProblem;
    std::string message;
    int iterations = 0;

    double objective = 0.0;
    double duality_gap = 0.0;
    double primal_residual_inf = 0.0;
    double dual_residual_inf = 0.0;
    double primal_residual_norm = 0.0;
    double dual_residual_norm = 0.0;

    std::vector<double> x;
    std::vector<double> equality_multiplier;
    std::vector<double> lower_multiplier;
    std::vector<double> upper_multiplier;

    std::vector<double> gap_history;
    std::vector<double> primal_residual_history;
    std::vector<double> dual_residual_history;
    std::vector<double> step_history;

    double solve_seconds = 0.0;
    NewtonSolveDiagnostics last_newton;
};

class LpSolver {
public:
    explicit LpSolver(LpOptions options = {});
    LpResult solve(const LpProblem& problem) const;

private:
    LpOptions options_;
};

}  // namespace slp
