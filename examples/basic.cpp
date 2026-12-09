#include "gsb/solver.hpp"

#include <iostream>
#include <string>

using namespace gsb;

int main() {
    // (x + 5)(x + 4)(x - 3) = x^3 + 6x^2 - 7x - 6.
    Poly polynomial = poly_from_strings({"-60", "-7", "6", "1"});
    Solver solver(SolveLimits{2048, 256, 64});
    Solution solution = solver.solve(polynomial);

    if (!solution.successful()) {
        std::cerr << "solve failed: " << status_name(solution.status)
                  << " " << solution.error_message << '\n';
        return 1;
    }

    std::cout << "positive content: " << solution.positive_content << '\n';
    std::cout << "leading sign: " << solution.leading_sign << '\n';
    for (const SquarefreeFactor& factor : solution.factors) {
        std::cout << "squarefree factor multiplicity=" << factor.multiplicity
                  << " degree=" << poly_degree(factor.polynomial) << '\n';
    }
    for (const RootResult& root : solution.roots) {
        if (root.exact_rational) {
            std::cout << "rational root: " << root.rational_numerator << '/'
                      << root.rational_denominator
                      << " multiplicity=" << root.multiplicity << '\n';
        } else {
            std::cout << "irrational root interval: ["
                      << root.left.numerator << '/' << root.left.denominator << ", "
                      << root.right.numerator << '/' << root.right.denominator << "]"
                      << " multiplicity=" << root.multiplicity << '\n';
        }
    }

    std::string report;
    if (!verify_solution(polynomial, solution, &report)) {
        std::cerr << "verification failed: " << report << '\n';
        return 2;
    }
    std::cout << "independent verification passed\n";
    return 0;
}
