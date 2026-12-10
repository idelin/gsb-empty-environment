#include "sparse_lp/ipm.hpp"

#include <cmath>
#include <iostream>
#include <vector>

using namespace slp;

static int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    } else {
        std::cout << "PASS: " << message << '\n';
    }
}

int main() {
    {
        std::vector<Triplet> trips = {
            {0, 0, 2.0}, {1, 1, 3.0}, {2, 2, 4.0}};
        SparseMatrix A(3, 3, trips);
        NewtonOptions opt;
        opt.ordering = OrderingKind::Natural;
        SparseNewtonSolver solver(A, opt);
        std::vector<double> scale(3, 1.0), rhs = {1.0, 2.0, 3.0}, y;
        NewtonSolveDiagnostics diag;
        bool ok = solver.solve(scale, rhs, y, diag);
        check(ok, "diagonal normal solve succeeds");
        check(std::abs(y[0] - 0.25) < 1e-12, "diagonal solution y0");
        check(std::abs(y[1] - 2.0 / 9.0) < 1e-12, "diagonal solution y1");
        check(std::abs(y[2] - 3.0 / 16.0) < 1e-12, "diagonal solution y2");
        std::cout << "residual=" << diag.relative_residual << " time=" << diag.total_seconds << "\n";
    }

    {
        std::vector<Triplet> trips = {
            {0, 0, 1.0}, {0, 3, 1.0},
            {1, 1, 1.0}, {1, 3, 1.0},
            {2, 2, 1.0}, {2, 3, 1.0}};
        SparseMatrix A(3, 4, trips);
        NewtonOptions opt;
        opt.dense_columns = {3};
        opt.ordering = OrderingKind::Natural;
        SparseNewtonSolver solver(A, opt);
        std::vector<double> scale(4, 1.0), rhs = {1.0, 2.0, 3.0}, y;
        NewtonSolveDiagnostics diag;
        bool ok = solver.solve(scale, rhs, y, diag);
        check(ok, "Woodbury dense-column solve succeeds");
        // H = I + J; H^{-1} = I - J/4.  For rhs [1,2,3], J*rhs = 6*ones.
        std::vector<double> expected = {-0.5, 0.5, 1.5};
        for (int i = 0; i < 3; ++i) {
            check(std::abs(y[i] - expected[i]) < 1e-10,
                  "Woodbury solution component " + std::to_string(i));
        }
        std::cout << "woodbury residual=" << diag.relative_residual
                  << " dense=" << diag.dense_column_count
                  << " core_nnz=" << diag.core_nnz << "\n";
    }

    {
        std::vector<Triplet> trips = {{0, 0, 1.0}, {0, 1, 1.0},
                                      {1, 0, 1.0}, {1, 1, 1.0}};
        SparseMatrix A(2, 2, trips);
        NewtonOptions opt;
        opt.ordering = OrderingKind::Natural;
        SparseNewtonSolver solver(A, opt);
        std::vector<double> scale(2, 1.0), rhs = {1.0, 1.0}, y;
        NewtonSolveDiagnostics diag;
        bool ok = solver.solve(scale, rhs, y, diag);
        check(!ok && diag.status == FactorStatus::StructurallySingular,
              "duplicate rows diagnosed as structurally singular");
        std::cout << "singular diag row=" << diag.singular_row
                  << " msg=" << diag.message << "\n";
    }

    {
        SparseMatrix A(0, 1, {});
        LpProblem problem;
        problem.A = A;
        problem.b = {};
        problem.c = {1.0};
        problem.lower = {0.0};
        problem.upper = {10.0};
        LpOptions options;
        options.verbose = false;
        options.max_iterations = 30;
        LpSolver solver(options);
        LpResult result = solver.solve(problem);
        std::cout << "LP min x: status=" << toString(result.status)
                  << " iter=" << result.iterations << " gap=" << result.duality_gap
                  << " rp=" << result.primal_residual_inf
                  << " rd=" << result.dual_residual_inf
                  << " x=" << (result.x.empty() ? -1 : result.x[0]) << "\n";
        check(result.status == LpStatus::Optimal, "bounded one-variable LP converges");
        check(result.duality_gap < 1e-9, "one-variable gap below 1e-9");
    }

    {
        std::vector<Triplet> trips = {{0, 0, 1.0}};
        SparseMatrix A(1, 1, trips);
        LpProblem problem;
        problem.A = A;
        problem.b = {1.0};
        problem.c = {0.0};
        problem.lower = {0.0};
        problem.upper = {0.5};
        LpOptions options;
        options.verbose = false;
        options.max_iterations = 12;
        LpSolver solver(options);
        LpResult result = solver.solve(problem);
        std::cout << "infeasible: status=" << toString(result.status)
                  << " iter=" << result.iterations << " rp=" << result.primal_residual_inf
                  << " alpha=" << result.step_history.back()
                  << " msg=" << result.message << "\n";
        check(result.status == LpStatus::Infeasible,
              "contradictory equality/bounds LP diagnosed infeasible");
    }

    {
        SparseMatrix A(0, 1, {});
        LpProblem problem;
        problem.A = A;
        problem.b = {};
        problem.c = {-1.0};
        problem.lower = {0.0};
        problem.upper = {std::numeric_limits<double>::infinity()};
        LpOptions options;
        options.verbose = false;
        options.max_iterations = 40;
        LpSolver solver(options);
        LpResult result = solver.solve(problem);
        std::cout << "unbounded: status=" << toString(result.status)
                  << " iter=" << result.iterations << " gap=" << result.duality_gap
                  << " x=" << (result.x.empty() ? -1 : result.x[0])
                  << " objective=" << result.objective << "\n";
        check(result.status == LpStatus::Unbounded,
              "negative-cost lower-bounded LP diagnosed unbounded");
    }

    std::cout << (failures == 0 ? "ALL SMOKE CHECKS PASSED\n" : "SMOKE FAILURES\n");
    return failures == 0 ? 0 : 1;
}
