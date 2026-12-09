#include "gsb/generalized_eigensolver.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

using gsb::ErrorCode;
using gsb::SolverError;
using gsb::SparseMatrix;
using gsb::SolverOptions;
using gsb::solve_smallest_generalized;

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        std::fprintf(stderr, "CHECK FAILED: %s\n", message.c_str());
        ++failures;
    }
}

SparseMatrix make_csr(int n, const std::vector<std::vector<std::pair<int, double>>>& rows) {
    SparseMatrix matrix;
    matrix.rows = n;
    matrix.cols = n;
    matrix.row_offsets.assign(n + 1, 0);
    for (int row = 0; row < n; ++row) {
        matrix.row_offsets[row] = static_cast<int>(matrix.column_indices.size());
        for (auto [column, value] : rows[row]) {
            matrix.column_indices.push_back(column);
            matrix.values.push_back(value);
        }
    }
    matrix.row_offsets[n] = static_cast<int>(matrix.column_indices.size());
    return matrix;
}

SparseMatrix diagonal_matrix(const std::vector<double>& diagonal) {
    const int n = static_cast<int>(diagonal.size());
    std::vector<std::vector<std::pair<int, double>>> rows(n);
    for (int i = 0; i < n; ++i) rows[i].push_back({i, diagonal[i]});
    return make_csr(n, rows);
}

void add_symmetric(std::vector<std::vector<std::pair<int, double>>>& rows,
                  int row, int column, double value) {
    rows[row].push_back({column, value});
    if (row != column) rows[column].push_back({row, value});
}

bool expects_error(const std::string& name, ErrorCode expected,
                   const std::function<void()>& operation) {
    try {
        operation();
    } catch (const SolverError& error) {
        const bool matches = error.code() == expected;
        check(matches, name + " returned wrong error code");
        if (!matches) {
            std::fprintf(stderr, "  expected %d, got %d: %s\n",
                         static_cast<int>(expected), static_cast<int>(error.code()),
                         error.what());
        }
        return matches;
    } catch (const std::exception& error) {
        check(false, name + std::string(" threw wrong exception: ") + error.what());
        return false;
    }
    check(false, name + " did not throw");
    return false;
}

void test_diagonal_repeated_and_clusters() {
    const std::vector<double> k_diag = {0.0, 0.0, 1.0, 1.0, 2.0, 2.0 + 1.0e-8, 5.0, 10.0};
    const SparseMatrix k = diagonal_matrix(k_diag);
    const SparseMatrix m = diagonal_matrix({1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0});
    SolverOptions options;
    options.requested_eigenpairs = 6;
    const auto result = solve_smallest_generalized(k, m, options);
    const std::vector<double> expected = {0.0, 0.0, 1.0 / 4.0, 1.0 / 3.0,
                                           (2.0 + 1.0e-8) / 6.0, 2.0 / 5.0};
    check(static_cast<int>(result.eigenvalues.size()) == 6, "diagonal result count");
    check(static_cast<int>(result.eigenvectors.size()) == 8 * 6, "diagonal vector size");
    for (int j = 0; j < 6; ++j) {
        const double error = std::abs(result.eigenvalues[j] - expected[j]);
        check(error < 1.0e-10, "diagonal eigenvalue accuracy at " + std::to_string(j));
        if (error >= 1.0e-10) {
            std::fprintf(stderr, "  lambda[%d]=%.17g expected=%.17g err=%g\n",
                         j, result.eigenvalues[j], expected[j], error);
        }
    }
    check(result.max_normalized_residual < 1.0e-12, "diagonal residual");
    check(result.max_mass_orthogonality < 1.0e-12, "diagonal orthogonality");
    std::printf("diagonal/repeated/cluster: residual=%.3e orth=%.3e time=%.4fs\n",
                result.max_normalized_residual, result.max_mass_orthogonality,
                result.elapsed_seconds);
}

void test_spectral_generalized_small() {
    const int n = 16;
    std::vector<double> householder(n);
    double norm_square = 0.0;
    for (int i = 0; i < n; ++i) {
        householder[i] = std::sin(1.7 * (i + 1) + 0.3) + 0.25 * (i + 1);
        norm_square += householder[i] * householder[i];
    }
    std::vector<double> q(static_cast<size_t>(n) * n);
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < n; ++j) {
            q[i + n * j] = (i == j ? 1.0 : 0.0) -
                           2.0 * householder[i] * householder[j] / norm_square;
        }
    }
    std::vector<double> d(n);
    std::vector<double> lambda(n);
    lambda[0] = lambda[1] = 0.0;
    lambda[2] = lambda[3] = 1.0;
    lambda[4] = 1.0 + 1.0e-8;
    lambda[5] = 2.0;
    lambda[6] = 3.0;
    lambda[7] = 4.0;
    for (int i = 0; i < n; ++i) {
        d[i] = 1.0 + 0.35 * i;
        if (i >= 8) lambda[i] = 5.0 + 0.7 * i;
    }
    std::vector<double> kd(static_cast<size_t>(n) * n, 0.0);
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < n; ++j) {
            double value = 0.0;
            for (int r = 0; r < n; ++r) {
                const double x_ir = q[i + n * r] / std::sqrt(d[i]);
                const double x_jr = q[j + n * r] / std::sqrt(d[j]);
                value += d[i] * x_ir * lambda[r] * x_jr * d[j];
            }
            kd[i + n * j] = value;
        }
    }
    for (int i = 0; i < n; ++i) {
        for (int j = i + 1; j < n; ++j) {
            const double average = 0.5 * (kd[i + n * j] + kd[j + n * i]);
            kd[i + n * j] = average;
            kd[j + n * i] = average;
        }
    }
    std::vector<std::vector<std::pair<int, double>>> k_rows(n);
    std::vector<std::vector<std::pair<int, double>>> m_rows(n);
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < n; ++j) k_rows[i].push_back({j, kd[i + n * j]});
        m_rows[i].push_back({i, d[i]});
    }
    const SparseMatrix k = make_csr(n, k_rows);
    const SparseMatrix m = make_csr(n, m_rows);
    SolverOptions options;
    options.requested_eigenpairs = 8;
    const auto result = solve_smallest_generalized(k, m, options);
    for (int j = 0; j < 8; ++j) {
        const double error = std::abs(result.eigenvalues[j] - lambda[j]);
        check(error < 1.0e-8, "spectral generalized eigenvalue " + std::to_string(j));
        if (error >= 1.0e-8) {
            std::fprintf(stderr, "  got %.17g expected %.17g\n",
                         result.eigenvalues[j], lambda[j]);
        }
    }
    check(result.max_normalized_residual < 1.0e-11, "spectral generalized residual");
    check(result.max_mass_orthogonality < 1.0e-11, "spectral generalized orthogonality");
    std::printf("spectral generalized: residual=%.3e orth=%.3e time=%.4fs\n",
                result.max_normalized_residual, result.max_mass_orthogonality,
                result.elapsed_seconds);
}

void test_tridiagonal_reference() {
    const int n = 1200;
    const int k = 32;
    std::vector<std::vector<std::pair<int, double>>> rows(n);
    for (int i = 0; i < n; ++i) {
        add_symmetric(rows, i, i, 2.0);
        if (i + 1 < n) add_symmetric(rows, i, i + 1, -1.0);
    }
    const SparseMatrix stiffness = make_csr(n, rows);
    const SparseMatrix m = diagonal_matrix(std::vector<double>(n, 1.0));
    SolverOptions options;
    options.requested_eigenpairs = k;
    options.block_size = 48;
    options.max_subspace_dimension = 256;
    const auto result = solve_smallest_generalized(stiffness, m, options);
    double maximum_error = 0.0;
    const double pi = std::acos(-1.0);
    for (int j = 1; j <= k; ++j) {
        const double expected = 2.0 - 2.0 * std::cos(j * pi / (n + 1.0));
        maximum_error = std::max(maximum_error, std::abs(result.eigenvalues[j - 1] - expected));
    }
    check(maximum_error < 1.0e-9, "tridiagonal reference eigenvalue error");
    check(result.max_normalized_residual < 1.0e-11, "tridiagonal residual");
    check(result.max_mass_orthogonality < 1.0e-11, "tridiagonal orthogonality");
    check(result.eigenvalues[0] <= result.eigenvalues[k - 1] + 1.0e-15,
          "eigenvalues sorted");
    std::printf("tridiagonal n=%d k=%d: max-lambda-err=%.3e residual=%.3e orth=%.3e "
                "iter=%d direct=%d time=%.4fs rss=%llu\n",
                n, k, maximum_error, result.max_normalized_residual,
                result.max_mass_orthogonality, result.iterations,
                static_cast<int>(result.used_direct_shift), result.elapsed_seconds,
                static_cast<unsigned long long>(result.peak_rss_bytes));
}

void test_repeated_zero_blocks_sparse() {
    const int blocks = 600;
    const int n = 2 * blocks;
    const int k = 32;
    std::vector<std::vector<std::pair<int, double>>> rows(n);
    for (int b = 0; b < blocks; ++b) {
        const int a = 2 * b;
        const int c = a + 1;
        add_symmetric(rows, a, a, 1.0);
        add_symmetric(rows, c, c, 1.0);
        add_symmetric(rows, a, c, -1.0);
    }
    const SparseMatrix stiffness = make_csr(n, rows);
    const SparseMatrix m = diagonal_matrix(std::vector<double>(n, 1.0));
    SolverOptions options;
    options.requested_eigenpairs = k;
    options.block_size = 64;
    options.max_subspace_dimension = 256;
    const auto result = solve_smallest_generalized(stiffness, m, options);
    double maximum_lambda = 0.0;
    for (double lambda : result.eigenvalues) maximum_lambda = std::max(maximum_lambda, std::abs(lambda));
    check(maximum_lambda < 1.0e-8, "repeated zero block eigenvalues");
    check(result.max_normalized_residual < 1.0e-11, "repeated zero block residual");
    check(result.max_mass_orthogonality < 1.0e-11, "repeated zero block orthogonality");
    std::printf("repeated zero blocks n=%d: max|lambda|=%.3e residual=%.3e orth=%.3e "
                "iter=%d time=%.4fs\n", n, maximum_lambda,
                result.max_normalized_residual, result.max_mass_orthogonality,
                result.iterations, result.elapsed_seconds);
}

void test_error_handling() {
    const SparseMatrix valid_k = diagonal_matrix({1.0, 2.0, 3.0, 4.0});
    const SparseMatrix valid_m = diagonal_matrix({1.0, 1.0, 1.0, 1.0});

    expects_error("requested zero", ErrorCode::RequestedCountOutOfRange, [&] {
        solve_smallest_generalized(valid_k, valid_m, 0);
    });
    expects_error("requested too large", ErrorCode::RequestedCountOutOfRange, [&] {
        solve_smallest_generalized(valid_k, valid_m, 5);
    });

    const SparseMatrix mismatch_m = diagonal_matrix({1.0, 1.0, 1.0});
    expects_error("dimension mismatch", ErrorCode::DimensionMismatch, [&] {
        solve_smallest_generalized(valid_k, mismatch_m, 2);
    });

    SparseMatrix nan_k = diagonal_matrix({1.0, std::nan(""), 3.0, 4.0});
    expects_error("non-finite input", ErrorCode::NonFiniteInput, [&] {
        solve_smallest_generalized(nan_k, valid_m, 2);
    });

    const SparseMatrix asymmetric_k = make_csr(2, {
        {{0, 1.0}, {1, 1.0}},
        {{0, 2.0}, {1, 3.0}}
    });
    const SparseMatrix identity_m = diagonal_matrix({1.0, 1.0});
    expects_error("asymmetric stiffness", ErrorCode::NonSymmetricMatrix, [&] {
        solve_smallest_generalized(asymmetric_k, identity_m, 1);
    });

    const SparseMatrix singular_m = make_csr(2, {
        {{0, 1.0}, {1, 1.0}},
        {{0, 1.0}, {1, 1.0}}
    });
    const SparseMatrix small_k = diagonal_matrix({1.0, 2.0});
    expects_error("singular mass", ErrorCode::NonPositiveDefiniteMass, [&] {
        solve_smallest_generalized(small_k, singular_m, 1);
    });

    const SparseMatrix indefinite_m = make_csr(2, {
        {{0, 1.0}},
        {{1, -1.0}}
    });
    expects_error("indefinite mass", ErrorCode::NonPositiveDefiniteMass, [&] {
        solve_smallest_generalized(small_k, indefinite_m, 1);
    });
}

}  // namespace

int main() {
    auto run = [](const char* name, void (*test)()) {
        try {
            test();
        } catch (const std::exception& error) {
            std::fprintf(stderr, "TEST %s THREW: %s\n", name, error.what());
            ++failures;
        }
    };
    run("diagonal", test_diagonal_repeated_and_clusters);
    run("spectral", test_spectral_generalized_small);
    run("tridiagonal", test_tridiagonal_reference);
    run("zero_blocks", test_repeated_zero_blocks_sparse);
    run("errors", test_error_handling);
    if (failures == 0) {
        std::printf("ALL TESTS PASSED\n");
        return 0;
    }
    std::fprintf(stderr, "%d TEST CHECK(S) FAILED\n", failures);
    return 1;
}
