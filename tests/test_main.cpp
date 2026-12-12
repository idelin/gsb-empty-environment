#include "symra/solver.hpp"

#include "exact_dense.hpp"

#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using symra::BigInt;
using symra::MatrixEntry;
using symra::Rational;
using symra::SolveOptions;
using symra::SolveResult;
using symra::SparseMatrix;
using symra::SparseVector;
using symra::Triplet;
using symra::VectorEntry;

int failures = 0;

void expect(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << "\n";
        ++failures;
    }
}

template <typename Exception, typename Function>
void expect_throwing(Function&& function, const std::string& message) {
    try {
        function();
        expect(false, message + " (no exception)");
    } catch (const Exception&) {
    } catch (...) {
        expect(false, message + " (wrong exception type)");
    }
}

BigInt random_big(std::mt19937_64& generator, int limbs,
                  bool allow_zero = false) {
    BigInt value(0);
    for (int i = 0; i < limbs; ++i) {
        value <<= 32;
        value = value.add_u64(generator());
    }
    if (!allow_zero && value.is_zero()) {
        value = BigInt(1);
    }
    return value;
}

Rational random_rational(std::mt19937_64& generator, int limbs) {
    BigInt numerator = random_big(generator, limbs);
    if ((generator() & 1) != 0) {
        numerator = -numerator;
    }
    BigInt denominator = random_big(generator, limbs);
    return Rational(numerator, denominator);
}

void check_reduced(const SolveResult& result) {
    auto check = [](const Rational& value) {
        if (value.is_zero()) {
            return true;
        }
        return BigInt::gcd(value.numerator(), value.denominator()) == BigInt(1) &&
               value.denominator().is_positive();
    };
    for (const VectorEntry& entry : result.particular_solution.entries()) {
        expect(check(entry.value), "particular fraction is not reduced");
    }
    for (const SparseVector& vector : result.kernel_basis) {
        for (const VectorEntry& entry : vector.entries()) {
            expect(check(entry.value), "kernel fraction is not reduced");
        }
    }
    for (const VectorEntry& entry : result.dual_certificate.entries()) {
        expect(check(entry.value), "dual fraction is not reduced");
    }
}

void test_bigint() {
    BigInt value = BigInt::parse(
        "123456789012345678901234567890123456789012345678901234567890");
    expect(BigInt::parse(value.to_string()) == value,
           "BigInt decimal round-trip");

    int64_t large = int64_t{1} << 40;
    auto division = BigInt::divmod(BigInt(large), BigInt(37));
    expect(division.first.to_string() == std::to_string(large / 37),
           "BigInt small quotient");
    expect(division.second.to_string() == std::to_string(large % 37),
           "BigInt small remainder");

    std::mt19937_64 generator(12345);
    for (int i = 0; i < 200; ++i) {
        uint64_t numerator = generator();
        uint64_t denominator = generator() | 1;
        auto reduced =
            BigInt::divmod(BigInt::from_uint64(numerator),
                           BigInt::from_uint64(denominator));
        expect(reduced.first.to_string() == std::to_string(numerator / denominator),
               "BigInt divmod quotient");
        expect(reduced.second.to_string() ==
                   std::to_string(numerator % denominator),
               "BigInt divmod remainder");
    }

    BigInt left = random_big(generator, 20);
    BigInt right = random_big(generator, 15);
    uint64_t multiplier = generator();
    expect(left.mul_u64(multiplier) ==
               left * BigInt::from_uint64(multiplier),
           "BigInt mul_u64 large multiplier");
    expect(BigInt::gcd(left, right) == BigInt::gcd(right, left),
           "BigInt gcd symmetry");
}

void test_rational() {
    Rational half = Rational::parse("1/2");
    Rational negative = Rational::parse("-6/8");
    expect(negative.numerator().to_string() == "-3" &&
               negative.denominator().to_string() == "4",
           "Rational canonical sign/gcd");
    expect(Rational::parse("0.125") == Rational::parse("1/8"),
           "Rational decimal parse");
    expect((half + negative) == Rational::parse("-1/4"),
           "Rational addition");
    expect((half * negative) == Rational::parse("-3/8"),
           "Rational multiplication");
    expect_throwing<std::domain_error>(
        [] { (void)Rational::parse("1/0"); },
        "zero denominator must throw");
}

void test_sparse_validation() {
    expect_throwing<std::out_of_range>(
        [] {
            SparseMatrix matrix(
                2, 2, {{0, 3, Rational(1)}});
            (void)matrix;
        },
        "matrix column out of range must throw");
    expect_throwing<std::out_of_range>(
        [] {
            SparseVector vector(2, {{5, Rational(1)}});
            (void)vector;
        },
        "vector index out of range must throw");
    expect_throwing<std::out_of_range>(
        [] {
            SparseMatrix matrix(2, 2);
            matrix.set(4, 0, Rational(1));
        },
        "matrix set out of range must throw");
}

void test_full_rank() {
    SparseMatrix matrix(
        2, 2,
        {{0, 0, Rational(1)},
         {0, 1, Rational(2)},
         {1, 0, Rational(3)},
         {1, 1, Rational(4)}});
    SparseVector rhs(2, {{0, Rational(5)}, {1, Rational(6)}});
    SolveResult result = symra::solve(matrix, rhs);
    expect(result.consistent(), "full rank system is consistent");
    expect(result.rank == 2, "full rank system has rank 2");
    expect(result.kernel_basis.empty(), "full rank system has trivial kernel");
    expect(result.particular_solution.coefficient(0) == Rational(-4),
           "full rank x0");
    expect(result.particular_solution.coefficient(1) == Rational(9, 2),
           "full rank x1");
    expect(symra::verify_result(matrix, rhs, result), "full rank certificate");
    check_reduced(result);
}

void test_rank_deficient_consistent() {
    SparseMatrix matrix(
        2, 2,
        {{0, 0, Rational(1)},
         {0, 1, Rational(2)},
         {1, 0, Rational(2)},
         {1, 1, Rational(4)}});
    SparseVector rhs(2, {{0, Rational(3)}, {1, Rational(6)}});
    SolveResult result = symra::solve(matrix, rhs);
    expect(result.consistent(), "singular consistent system status");
    expect(result.rank == 1, "singular consistent rank");
    expect(result.kernel_basis.size() == 1, "singular consistent nullity");
    expect(result.kernel_basis[0].coefficient(0) == Rational(-2),
           "kernel first coordinate");
    expect(result.kernel_basis[0].coefficient(1) == Rational(1),
           "kernel second coordinate");
    expect(symra::verify_result(matrix, rhs, result),
           "singular consistent certificate");
    check_reduced(result);
}

void test_inconsistent_dual() {
    SparseMatrix matrix(
        2, 2,
        {{0, 0, Rational(1)},
         {0, 1, Rational(2)},
         {1, 0, Rational(2)},
         {1, 1, Rational(4)}});
    SparseVector rhs(2, {{0, Rational(3)}, {1, Rational(7)}});
    SolveResult result = symra::solve(matrix, rhs);
    expect(!result.consistent(), "inconsistent system status");
    expect(result.dual_certificate.nnz() == 2,
           "inconsistent system dual support");
    expect(symra::verify_result(matrix, rhs, result),
           "inconsistent dual certificate");
    check_reduced(result);
}

void test_all_zero_and_zero_rows() {
    SparseMatrix zero(5, 4);
    SparseVector zero_rhs(5);
    SolveResult result = symra::solve(zero, zero_rhs);
    expect(result.consistent(), "zero matrix consistent");
    expect(result.rank == 0, "zero matrix rank");
    expect(result.kernel_basis.size() == 4, "zero matrix kernel dimension");
    for (uint32_t i = 0; i < 4; ++i) {
        expect(result.kernel_basis[i].nnz() == 1 &&
                   result.kernel_basis[i].coefficient(i) == Rational(1),
               "zero matrix kernel is identity");
    }

    SparseMatrix mixed(
        4, 3,
        {{0, 0, Rational(1)},
         {0, 1, Rational(1)},
         {1, 0, Rational(2)},
         {1, 1, Rational(2)},
         {2, 0, Rational(3)},
         {2, 1, Rational(3)}});
    SparseVector mixed_rhs(4, {{0, Rational(2)}, {1, Rational(4)},
                                {2, Rational(6)}});
    SolveResult mixed_result = symra::solve(mixed, mixed_rhs);
    expect(mixed_result.consistent(), "zero rows consistent");
    expect(mixed_result.rank == 1, "zero rows rank");
    expect(mixed_result.kernel_basis.size() == 2, "zero rows nullity");

    SparseVector bad_rhs(4, {{3, Rational(1)}});
    SolveResult bad = symra::solve(mixed, bad_rhs);
    expect(!bad.consistent(), "nonzero rhs on zero row is inconsistent");
    expect(symra::verify_result(mixed, bad_rhs, bad),
           "zero row dual certificate");
}

void test_degenerate_edges() {
    SparseMatrix zero_inconsistent(3, 2);
    SparseVector nonzero_rhs(3, {{1, Rational(1)}});
    SolveResult result = symra::solve(zero_inconsistent, nonzero_rhs);
    expect(!result.consistent(), "zero matrix with nonzero rhs is inconsistent");
    expect(result.rank == 0, "zero matrix inconsistent rank");
    expect(result.kernel_basis.size() == 2, "zero matrix inconsistent nullity");
    expect(symra::verify_result(zero_inconsistent, nonzero_rhs, result),
           "zero matrix inconsistent certificate");

    SparseMatrix no_columns(2, 0);
    SparseVector zero_rhs(2);
    SolveResult zero_result = symra::solve(no_columns, zero_rhs);
    expect(zero_result.consistent(), "zero-column system with zero rhs");
    expect(zero_result.rank == 0 && zero_result.kernel_basis.empty(),
           "zero-column system rank and kernel");

    SparseVector bad_rhs(2, {{0, Rational(1)}});
    SolveResult bad_result = symra::solve(no_columns, bad_rhs);
    expect(!bad_result.consistent(), "zero-column system with nonzero rhs");
    expect(symra::verify_result(no_columns, bad_rhs, bad_result),
           "zero-column dual certificate");
}

void test_huge_denominators() {
    const std::vector<std::string> denominators = {
        "10000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000267",
        "10000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000413",
        "10000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000619",
        "10000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000781"};
    std::vector<Triplet> entries;
    for (uint32_t i = 0; i < denominators.size(); ++i) {
        entries.push_back(
            Triplet{i, i, Rational(BigInt::parse(denominators[i]), BigInt(1))});
    }
    SparseMatrix matrix(4, 4, entries);
    SparseVector rhs(4, {{0, Rational(1)}, {1, Rational(1)},
                         {2, Rational(1)}, {3, Rational(1)}});
    SolveResult result = symra::solve(matrix, rhs);
    expect(result.consistent(), "huge denominator system consistent");
    expect(result.rank == 4, "huge denominator rank");
    expect(result.particular_solution.coefficient(0).denominator().to_string() ==
               denominators[0],
           "huge denominator reconstructed exactly");
    expect(result.particular_solution.coefficient(0).numerator() == BigInt(1),
           "huge denominator numerator");
    expect(symra::verify_result(matrix, rhs, result),
           "huge denominator certificate");
    check_reduced(result);
}

void test_high_deficiency() {
    uint32_t n = 24;
    std::vector<Triplet> entries;
    for (uint32_t row = 0; row < 3; ++row) {
        for (uint32_t col = 0; col < n; ++col) {
            if ((row + col) % 3 == 0) {
                entries.push_back(
                    Triplet{row, col, Rational(static_cast<int64_t>(col + 1))});
            }
        }
    }
    SparseMatrix matrix(20, n, entries);
    SparseVector rhs(20);
    SolveResult result = symra::solve(matrix, rhs);
    expect(result.consistent(), "high deficiency consistent");
    expect(result.rank <= 3, "high deficiency rank bound");
    expect(result.rank + result.kernel_basis.size() == n,
           "high deficiency rank/nullity");
    expect(symra::verify_result(matrix, rhs, result),
           "high deficiency certificate");
}

void test_under_over_determined() {
    // Underdetermined: one equation in three variables.
    SparseMatrix under(
        1, 3,
        {{0, 0, Rational(1)}, {0, 1, Rational(2)}, {0, 2, Rational(3)}});
    SparseVector under_rhs(1, {{0, Rational(6)}});
    SolveResult under_result = symra::solve(under, under_rhs);
    expect(under_result.consistent(), "underdetermined consistent");
    expect(under_result.rank == 1 && under_result.kernel_basis.size() == 2,
           "underdetermined rank/nullity");
    expect(symra::verify_result(under, under_rhs, under_result),
           "underdetermined certificate");

    // Overdetermined consistent.
    SparseMatrix over(
        3, 2,
        {{0, 0, Rational(1)},
         {0, 1, Rational(1)},
         {1, 0, Rational(2)},
         {1, 1, Rational(2)},
         {2, 0, Rational(3)},
         {2, 1, Rational(3)}});
    SparseVector over_rhs(3, {{0, Rational(2)}, {1, Rational(4)},
                               {2, Rational(6)}});
    SolveResult over_result = symra::solve(over, over_rhs);
    expect(over_result.consistent(), "overdetermined consistent");
    expect(over_result.rank == 1, "overdetermined rank");

    SparseVector over_bad(3, {{0, Rational(1)}, {1, Rational(2)},
                              {2, Rational(4)}});
    SolveResult over_bad_result = symra::solve(over, over_bad);
    expect(!over_bad_result.consistent(), "overdetermined inconsistent");
    expect(symra::verify_result(over, over_bad, over_bad_result),
           "overdetermined dual certificate");
}

void test_random_against_dense_oracle() {
    std::mt19937_64 generator(987654321);
    for (int iteration = 0; iteration < 16; ++iteration) {
        const uint32_t rows = 1 + static_cast<uint32_t>(generator() % 7);
        const uint32_t cols = 1 + static_cast<uint32_t>(generator() % 7);
        std::vector<Triplet> entries;
        for (uint32_t row = 0; row < rows; ++row) {
            for (uint32_t col = 0; col < cols; ++col) {
                if (generator() % 3 != 0) {
                    entries.push_back(
                        Triplet{row, col, random_rational(generator, 2)});
                }
            }
        }
        SparseMatrix matrix(rows, cols, entries);
        std::vector<VectorEntry> rhs_entries;
        for (uint32_t row = 0; row < rows; ++row) {
            if (generator() % 4 != 0) {
                rhs_entries.push_back(
                    VectorEntry{row, random_rational(generator, 2)});
            }
        }
        SparseVector rhs(rows, rhs_entries);
        SolveResult result = symra::solve(matrix, rhs);
        SolveResult oracle = symra::detail::solve_dense_exact(matrix, rhs);
        expect(result.consistent() == oracle.consistent(),
               "random status matches dense oracle");
        expect(result.rank == oracle.rank, "random rank matches dense oracle");
        expect(result.kernel_basis.size() == oracle.kernel_basis.size(),
               "random nullity matches dense oracle");
        expect(symra::verify_result(matrix, rhs, result),
               "random result certificate");
        check_reduced(result);
    }
}

void test_dimension_errors() {
    SparseMatrix matrix(2, 2, {{0, 0, Rational(1)}});
    SparseVector rhs(3);
    expect_throwing<std::invalid_argument>(
        [&] { (void)symra::solve(matrix, rhs); },
        "rhs dimension mismatch must throw");
}

} // namespace

int main() {
    test_bigint();
    test_rational();
    test_sparse_validation();
    test_full_rank();
    test_rank_deficient_consistent();
    test_inconsistent_dual();
    test_all_zero_and_zero_rows();
    test_degenerate_edges();
    test_huge_denominators();
    test_high_deficiency();
    test_under_over_determined();
    test_random_against_dense_oracle();
    test_dimension_errors();
    if (failures != 0) {
        std::cerr << failures << " test failure(s)\n";
        return 1;
    }
    std::cout << "all tests passed\n";
    return 0;
}
