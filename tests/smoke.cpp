#include "lpsens/sparse_lp_sensitivity.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>

int main() {
    using lpsens::SparseMatrix;
    // A = [[2,1],[1,3]], b=[4,5], c=[3,4], x>=0.
    auto A = SparseMatrix::csc(
        2, 2, {0, 2, 4}, {0, 1, 0, 1}, {2.0, 1.0, 1.0, 3.0});
    lpsens::LPModel model;
    model.A = A;
    model.b = {4.0, 5.0};
    model.c = {3.0, 4.0};
    model.lower = {0.0, 0.0};
    model.upper = {std::numeric_limits<double>::infinity(),
                   std::numeric_limits<double>::infinity()};

    auto sol = lpsens::solve_basis_with_sensitivity(model, {0, 1});
    assert(std::abs(sol.primal[0] - 1.4) < 1e-12);
    assert(std::abs(sol.primal[1] - 1.2) < 1e-12);
    assert(sol.feasibility.primal_feasible);
    assert(sol.feasibility.dual_feasible);
    assert(sol.feasibility.complementary_slackness);
    assert(sol.feasibility.primal_residual_norm < 1e-11);
    assert(sol.feasibility.dual_residual_norm < 1e-11);

    bool threw = false;
    try {
        lpsens::solve_basis_with_sensitivity(model, {0, 0});
    } catch (const lpsens::LPSensitivityError&) {
        threw = true;
    }
    assert(threw);

    std::cout << "smoke ok: x=(" << sol.primal[0] << ", " << sol.primal[1]
              << "), y=(" << sol.dual[0] << ", " << sol.dual[1]
              << "), rhs range 0 = [" << sol.rhs_ranges[0].lower << ", "
              << sol.rhs_ranges[0].upper << "]\n";
    return 0;
}

