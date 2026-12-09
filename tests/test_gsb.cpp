#include "gsb/solver.hpp"

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace gsb;

static int failures = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        if (!(condition)) {                                                                      \
            ++failures;                                                                          \
            std::cerr << "CHECK failed: " #condition " at " __FILE__ << ":" << __LINE__ << "\n";   \
        }                                                                                        \
    } while (false)

static Poly linear_factor(BigInt numerator, BigInt denominator = BigInt(1)) {
    // denominator*x - numerator
    return Poly{-numerator, denominator};
}

static void test_constants_and_validation() {
    Solver solver;
    Solution positive_constant = solver.solve(Poly{BigInt(5)});
    CHECK(positive_constant.successful());
    CHECK(positive_constant.positive_content == BigInt(5));
    CHECK(positive_constant.leading_sign == 1);
    CHECK(positive_constant.factors.empty());
    CHECK(positive_constant.roots.empty());
    CHECK(verify_solution(Poly{BigInt(5)}, positive_constant));

    Solution negative_constant = solver.solve(Poly{BigInt(-7)});
    CHECK(negative_constant.successful());
    CHECK(negative_constant.positive_content == BigInt(7));
    CHECK(negative_constant.leading_sign == -1);
    CHECK(verify_solution(Poly{BigInt(-7)}, negative_constant));

    Solution zero = solver.solve(Poly{BigInt(0), BigInt(0)});
    CHECK(zero.status == GsbStatus::ZeroPolynomial);
    CHECK(zero.zero_polynomial);

    Solution empty = solver.solve(Poly{});
    CHECK(empty.status == GsbStatus::EmptyInput);

    Poly degree_too_large(static_cast<std::size_t>(2050), BigInt(0));
    degree_too_large.back() = BigInt(1);
    CHECK(solver.solve(degree_too_large).status == GsbStatus::DegreeTooLarge);

    Poly bits_too_large{BigInt::power_of_two(256), BigInt(1)};
    CHECK(solver.solve(bits_too_large).status == GsbStatus::CoefficientBitsTooLarge);

    Poly allowed_bits{BigInt::power_of_two(255), BigInt(1)};
    Solution allowed = solver.solve(allowed_bits);
    CHECK(allowed.successful());
    CHECK(verify_solution(allowed_bits, allowed, nullptr));

    Poly trailing_zeros{BigInt(1), BigInt(0), BigInt(0)};
    CHECK(solver.solve(trailing_zeros).successful());
    Poly x_trailing{BigInt(0), BigInt(1), BigInt(0)};
    Solution xt = solver.solve(x_trailing);
    CHECK(xt.successful());
    CHECK(xt.roots.size() == 1);
    CHECK(xt.roots[0].exact_rational);
    CHECK(xt.roots[0].rational_numerator == BigInt(0));
    CHECK(xt.roots[0].multiplicity == 1);
}

static void test_simple_and_multiple_roots() {
    Solver solver(SolveLimits{2048, 256, 128});
    Poly p = poly_multiply(poly_power(Poly{BigInt(-2), BigInt(1)}, 3),
                           poly_power(Poly{BigInt(1), BigInt(1)}, 2));
    Solution solution = solver.solve(p);
    std::string report;
    CHECK(solution.successful());
    CHECK(verify_solution(p, solution, &report));
    if (!report.empty()) std::cerr << report << "\n";
    CHECK(solution.factors.size() == 2);
    CHECK(solution.factors[0].multiplicity == 2);
    CHECK(solution.factors[1].multiplicity == 3);
    CHECK(solution.roots.size() == 2);
    CHECK(solution.roots[0].exact_rational);
    CHECK(solution.roots[0].rational_numerator == BigInt(-1));
    CHECK(solution.roots[0].rational_denominator == BigInt(1));
    CHECK(solution.roots[0].multiplicity == 2);
    CHECK(solution.roots[1].rational_numerator == BigInt(2));
    CHECK(solution.roots[1].multiplicity == 3);
}

static void test_irrational_sqrt2() {
    Solver solver(SolveLimits{2048, 256, 128});
    Poly p = poly_from_strings({"-2", "0", "1"});
    Solution solution = solver.solve(p);
    std::string report;
    CHECK(solution.successful());
    CHECK(verify_solution(p, solution, &report));
    if (!report.empty()) std::cerr << report << "\n";
    CHECK(solution.roots.size() == 2);
    for (const RootResult& root : solution.roots) {
        CHECK(!root.exact_rational);
        CHECK(root.multiplicity == 1);
        CHECK(root.achieved_bits >= 128);
        const BigInt left_value = poly_rational_eval_scaled(
            p, root.left.numerator, root.left.denominator);
        const BigInt right_value = poly_rational_eval_scaled(
            p, root.right.numerator, root.right.denominator);
        CHECK(left_value.sign() != 0 && right_value.sign() != 0);
        CHECK(left_value.sign() != right_value.sign());
        std::cout << "sqrt2 interval: [" << root.left.numerator << "/"
                  << root.left.denominator << ", " << root.right.numerator << "/"
                  << root.right.denominator << "] signs=" << left_value.sign()
                  << "," << right_value.sign() << "\n";
    }
}

static void test_extreme_decimal_cluster() {
    Solver solver(SolveLimits{2048, 256, 64});
    BigInt scale = BigInt::power_of_two(100); // 2^100 is about 1.27e30, same extreme scale.
    Poly first = linear_factor(BigInt(1), scale);   // 1/2^100
    Poly second = linear_factor(BigInt(2), scale);  // 2/2^100 = 1/2^99
    Poly p = poly_multiply(first, second);
    Solution solution = solver.solve(p);
    std::string report;
    CHECK(solution.successful());
    CHECK(verify_solution(p, solution, &report));
    if (!report.empty()) std::cerr << report << "\n";
    CHECK(solution.roots.size() == 2);
    CHECK(solution.roots[0].exact_rational && solution.roots[1].exact_rational);
    CHECK(compare_rational(solution.roots[0].rational_numerator,
                           solution.roots[0].rational_denominator,
                           solution.roots[1].rational_numerator,
                           solution.roots[1].rational_denominator) < 0);
    CHECK(poly_rational_sign(p, solution.roots[0].rational_numerator,
                             solution.roots[0].rational_denominator) == 0);
    CHECK(poly_rational_sign(p, solution.roots[1].rational_numerator,
                             solution.roots[1].rational_denominator) == 0);
    std::cout << "cluster roots: " << solution.roots[0].rational_numerator << "/"
              << solution.roots[0].rational_denominator << ", "
              << solution.roots[1].rational_numerator << "/"
              << solution.roots[1].rational_denominator << "\n";

    BigInt ten_power_30("1000000000000000000000000000000");
    Poly decimal_first = linear_factor(BigInt(1), ten_power_30);
    Poly decimal_second = linear_factor(BigInt(2), ten_power_30);
    Poly decimal_p = poly_multiply(decimal_first, decimal_second);
    Solution decimal_solution = solver.solve(decimal_p);
    CHECK(decimal_solution.successful());
    CHECK(verify_solution(decimal_p, decimal_solution));
    CHECK(decimal_solution.roots.size() == 2);
    CHECK(decimal_solution.roots[0].rational_numerator == BigInt(1));
    CHECK(decimal_solution.roots[0].rational_denominator == ten_power_30);
    CHECK(decimal_solution.roots[1].rational_numerator == BigInt(1));
    CHECK(decimal_solution.roots[1].rational_denominator ==
          BigInt("500000000000000000000000000000"));
}

static void test_x_power_2048() {
    Solver solver(SolveLimits{2048, 256, 64});
    Poly p(static_cast<std::size_t>(2049), BigInt(0));
    p.back() = BigInt(1);
    auto start = std::chrono::steady_clock::now();
    Solution solution = solver.solve(p);
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    std::string report;
    CHECK(solution.successful());
    CHECK(verify_solution(p, solution, &report));
    if (!report.empty()) std::cerr << report << "\n";
    CHECK(solution.factors.size() == 1);
    CHECK(solution.factors[0].multiplicity == 2048);
    CHECK(solution.roots.size() == 1);
    CHECK(solution.roots[0].exact_rational);
    CHECK(solution.roots[0].multiplicity == 2048);
    std::cout << "x^2048 solve ms=" << elapsed << "\n";
}

static bool same_rational(const RootResult& root, const BigInt& numerator,
                         const BigInt& denominator) {
    return root.exact_rational &&
           compare_rational(root.rational_numerator, root.rational_denominator,
                            numerator, denominator) == 0;
}

static void test_fuzz_known_rational_roots() {
    std::mt19937_64 rng(0x5eed1234ULL);
    Solver solver(SolveLimits{512, 128, 64});
    for (int trial = 0; trial < 250; ++trial) {
        Poly polynomial{BigInt(1)};
        std::vector<std::tuple<BigInt, BigInt, int>> expected;
        const int root_count = 1 + static_cast<int>(rng() % 7);

        for (int r = 0; r < root_count; ++r) {
            BigInt numerator;
            BigInt denominator;
            if (trial % 2 == 0) {
                numerator = BigInt(static_cast<long long>(static_cast<int>(rng() % 13) - 6));
                denominator = BigInt(1);
            } else {
                denominator = BigInt(1 + static_cast<int>(rng() % 6));
                numerator = BigInt(static_cast<long long>(static_cast<int>(rng() % 15) - 7));
                const BigInt common = BigInt::gcd(numerator.abs(), denominator);
                if (!common.is_zero() && common != BigInt(1)) {
                    numerator /= common;
                    denominator /= common;
                }
            }
            bool duplicate = false;
            for (const auto& [expected_num, expected_den, multiplicity] : expected) {
                (void)multiplicity;
                if (compare_rational(expected_num, expected_den, numerator, denominator) == 0) {
                    duplicate = true;
                    break;
                }
            }
            if (duplicate) continue;

            const int multiplicity = 1 + static_cast<int>(rng() % 3);
            Poly linear_factor;
            linear_factor.push_back(-numerator);
            linear_factor.push_back(denominator);
            polynomial = poly_multiply(polynomial, poly_power(linear_factor, multiplicity));
            expected.emplace_back(numerator, denominator, multiplicity);
        }

        Solution solution = solver.solve(polynomial);
        std::string report;
        CHECK(solution.successful());
        CHECK(verify_solution(polynomial, solution, &report));
        if (!report.empty()) {
            std::cerr << "fuzz trial " << trial << " verify: " << report << "\n";
            ++failures;
        }
        if (solution.roots.size() != expected.size()) {
            std::cerr << "fuzz trial " << trial << " roots=" << solution.roots.size()
                      << " expected=" << expected.size() << "\n";
            ++failures;
            continue;
        }
        for (const auto& [numerator, denominator, multiplicity] : expected) {
            bool found = false;
            for (const RootResult& root : solution.roots) {
                if (same_rational(root, numerator, denominator) &&
                    root.multiplicity == multiplicity) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                std::cerr << "fuzz trial " << trial << " missing root " << numerator << "/"
                          << denominator << " multiplicity " << multiplicity << "\n";
                ++failures;
            }
        }
    }
    std::cout << "fuzz rational-root trials completed\n";
}

int main() {
    test_constants_and_validation();
    test_simple_and_multiple_roots();
    test_irrational_sqrt2();
    test_extreme_decimal_cluster();
    test_x_power_2048();
    test_fuzz_known_rational_roots();
    if (failures == 0) {
        std::cout << "all functional tests passed\n";
        return 0;
    }
    std::cerr << failures << " test failures\n";
    return 1;
}
