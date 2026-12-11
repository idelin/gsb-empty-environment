#include "gsb/svd.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <vector>

namespace {

using Matrix = std::vector<double>;

struct Failure {
    std::string label;
    double value;
    double limit;
};

std::vector<Failure> failures;

void check(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void check_error_less(const std::string& label, double value, double limit) {
    if (!(value <= limit)) {
        failures.push_back({label, value, limit});
    }
}

double frobenius(const Matrix& values) {
    long double sum = 0.0L;
    for (double value : values) {
        sum += static_cast<long double>(value) * value;
    }
    return static_cast<double>(std::sqrt(sum));
}

Matrix multiply(const Matrix& a,
                std::size_t m,
                std::size_t inner,
                const Matrix& b,
                std::size_t n) {
    Matrix result(m * n, 0.0);
    for (std::size_t i = 0; i < m; ++i) {
        for (std::size_t k = 0; k < inner; ++k) {
            const double left = a[i * inner + k];
            if (left == 0.0) {
                continue;
            }
            for (std::size_t j = 0; j < n; ++j) {
                result[i * n + j] += left * b[k * n + j];
            }
        }
    }
    return result;
}

double reconstruction_error(const Matrix& a,
                            std::size_t m,
                            std::size_t n,
                            const gsb::SvdResult& result) {
    Matrix reconstructed(m * n, 0.0);
    for (std::size_t i = 0; i < m; ++i) {
        for (std::size_t k = 0; k < result.k; ++k) {
            const double left =
                result.u[i * result.k + k] * result.singular_values[k];
            if (left == 0.0) {
                continue;
            }
            for (std::size_t j = 0; j < n; ++j) {
                reconstructed[i * n + j] +=
                    left * result.vt[k * n + j];
            }
        }
    }
    Matrix difference(a.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        difference[i] = a[i] - reconstructed[i];
    }
    const double denominator = std::max(frobenius(a), 1.0);
    return frobenius(difference) / denominator;
}

double left_orthogonality_error(const gsb::SvdResult& result) {
    double maximum = 0.0;
    for (std::size_t i = 0; i < result.k; ++i) {
        for (std::size_t j = 0; j < result.k; ++j) {
            long double dot = 0.0L;
            for (std::size_t row = 0; row < result.m; ++row) {
                dot += static_cast<long double>(
                           result.u[row * result.k + i]) *
                       result.u[row * result.k + j];
            }
            const double target = i == j ? 1.0 : 0.0;
            maximum = std::max(
                maximum, std::abs(static_cast<double>(dot) - target));
        }
    }
    return maximum;
}

double right_orthogonality_error(const gsb::SvdResult& result) {
    double maximum = 0.0;
    for (std::size_t i = 0; i < result.k; ++i) {
        for (std::size_t j = 0; j < result.k; ++j) {
            long double dot = 0.0L;
            for (std::size_t col = 0; col < result.n; ++col) {
                dot += static_cast<long double>(
                           result.vt[i * result.n + col]) *
                       result.vt[j * result.n + col];
            }
            const double target = i == j ? 1.0 : 0.0;
            maximum = std::max(
                maximum, std::abs(static_cast<double>(dot) - target));
        }
    }
    return maximum;
}

double solve_residual(const Matrix& a,
                      std::size_t m,
                      std::size_t n,
                      const Matrix& b,
                      std::size_t rhs,
                      const Matrix& x) {
    const Matrix ax = multiply(a, m, n, x, rhs);
    Matrix difference(m * rhs, 0.0);
    for (std::size_t i = 0; i < difference.size(); ++i) {
        difference[i] = ax[i] - b[i];
    }
    return frobenius(difference) / std::max(frobenius(b), 1.0);
}

void verify_basic(const std::string& label,
                  const Matrix& a,
                  std::size_t m,
                  std::size_t n) {
    const gsb::SvdResult result = gsb::svd(a, m, n);
    check(result.ok(), label + ": status " + gsb::status_message(result.status));
    check(result.singular_values.size() == result.k, label + ": dimension");
    check(result.u.size() == m * result.k, label + ": U dimension");
    check(result.vt.size() == result.k * n, label + ": VT dimension");

    for (std::size_t i = 0; i < result.k; ++i) {
        check(std::isfinite(result.singular_values[i]),
              label + ": finite singular value");
        check(result.singular_values[i] >= 0.0,
              label + ": nonnegative singular value");
        if (i != 0) {
            check(result.singular_values[i - 1] >=
                      result.singular_values[i],
                  label + ": descending singular values");
        }
    }

    check_error_less(label + " reconstruction",
                     reconstruction_error(a, m, n, result),
                     1.0e-12);
    check_error_less(label + " left orthogonality",
                     left_orthogonality_error(result),
                     1.0e-12);
    check_error_less(label + " right orthogonality",
                     right_orthogonality_error(result),
                     1.0e-12);
}

Matrix random_matrix(std::size_t m,
                     std::size_t n,
                     std::uint64_t seed,
                     double low = -1.0,
                     double high = 1.0) {
    std::mt19937_64 generator(seed);
    std::uniform_real_distribution<double> distribution(low, high);
    Matrix matrix(m * n);
    for (double& value : matrix) {
        value = distribution(generator);
    }
    return matrix;
}

Matrix orthonormalize(Matrix matrix, std::size_t n) {
    for (std::size_t col = 0; col < n; ++col) {
        for (std::size_t previous = 0; previous < col; ++previous) {
            long double projection = 0.0L;
            for (std::size_t row = 0; row < n; ++row) {
                projection += static_cast<long double>(
                                  matrix[row * n + col]) *
                              matrix[row * n + previous];
            }
            for (std::size_t row = 0; row < n; ++row) {
                matrix[row * n + col] -=
                    static_cast<double>(projection) *
                    matrix[row * n + previous];
            }
        }
        long double norm = 0.0L;
        for (std::size_t row = 0; row < n; ++row) {
            norm += static_cast<long double>(matrix[row * n + col]) *
                    matrix[row * n + col];
        }
        const double inverse = 1.0 / std::sqrt(static_cast<double>(norm));
        for (std::size_t row = 0; row < n; ++row) {
            matrix[row * n + col] *= inverse;
        }
    }
    return matrix;
}

void test_errors() {
    gsb::SvdResult result = gsb::svd({}, 0, 3);
    check(result.status == gsb::SvdStatus::invalid_dimensions, "zero rows");

    result = gsb::svd({1.0, 2.0}, 2, 2);
    check(result.status == gsb::SvdStatus::invalid_dimensions,
          "size mismatch");

    result = gsb::svd({1.0, std::numeric_limits<double>::quiet_NaN()}, 1, 2);
    check(result.status == gsb::SvdStatus::non_finite_input, "nan input");

    result = gsb::svd({1.0, 2.0}, 1, 2, {.threshold = -1.0});
    check(result.status == gsb::SvdStatus::invalid_threshold,
          "negative threshold");

    result = gsb::svd_solve({1.0}, 1, 1, {1.0, 2.0}, 3, 0.0);
    check(result.status == gsb::SvdStatus::invalid_dimensions,
          "rhs size mismatch");
}

void test_zero() {
    for (const auto [m, n] : {std::pair<std::size_t, std::size_t>{4, 4},
                               {2, 7},
                               {7, 2}}) {
        Matrix zero(m * n, 0.0);
        const gsb::SvdResult result = gsb::svd(zero, m, n);
        check(result.ok(), "zero status");
        check(result.rank == 0, "zero rank");
        check(std::all_of(result.singular_values.begin(),
                          result.singular_values.end(),
                          [](double value) { return value == 0.0; }),
              "zero singular values");
        check_error_less("zero left orthogonality",
                         left_orthogonality_error(result),
                         1.0e-15);
        check_error_less("zero right orthogonality",
                         right_orthogonality_error(result),
                         1.0e-15);
    }
}

void test_shapes() {
    verify_basic("1x1", {3.5}, 1, 1);
    verify_basic("2x2", {1.0, 1.0, 0.0, 1.0}, 2, 2);
    verify_basic("3x2", {1.0, 0.0, 0.0, 1.0, 1.0, 0.0}, 3, 2);
    verify_basic("1x7", random_matrix(1, 7, 1), 1, 7);
    verify_basic("7x1", random_matrix(7, 1, 2), 7, 1);
    verify_basic("5x100", random_matrix(5, 100, 3), 5, 100);
    verify_basic("100x5", random_matrix(100, 5, 4), 100, 5);
    verify_basic("31x19", random_matrix(31, 19, 5), 31, 19);
    verify_basic("19x31", random_matrix(19, 31, 6), 19, 31);
    verify_basic("40x40", random_matrix(40, 40, 7), 40, 40);
}

void test_rank_deficient() {
    constexpr std::size_t m = 23;
    constexpr std::size_t n = 17;
    Matrix a(m * n, 0.0);
    for (std::size_t i = 0; i < m; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            a[i * n + j] =
                std::sin(0.3 * static_cast<double>(i + 1)) *
                    std::cos(0.7 * static_cast<double>(j + 2)) +
                0.5 * std::cos(0.11 * static_cast<double>(i + 3)) *
                    std::sin(0.2 * static_cast<double>(j + 1));
        }
    }

    const gsb::SvdResult result = gsb::svd(a, m, n);
    check(result.ok(), "rank deficient status");
    check(result.rank == 2, "rank deficient rank");
    check_error_less("rank deficient reconstruction",
                     reconstruction_error(a, m, n, result),
                     1.0e-12);
}

void test_ill_conditioned_and_clustered() {
    constexpr std::size_t n = 40;
    const Matrix left = orthonormalize(random_matrix(n, n, 91), n);
    const Matrix right = orthonormalize(random_matrix(n, n, 92), n);

    std::vector<double> expected(n);
    for (std::size_t i = 0; i < n; ++i) {
        expected[i] = std::pow(10.0, -14.0 * static_cast<double>(i) /
                                           static_cast<double>(n - 1));
    }
    expected[8] = 1.0;
    expected[9] = 1.0 - 1.0e-11;
    expected[10] = 1.0 - 2.0e-11;
    expected[11] = 1.0 - 3.0e-11;
    expected[12] = 1.0e-11;
    expected[13] = 1.0e-11 + 1.0e-12;
    std::sort(expected.begin(), expected.end(), std::greater<>());

    Matrix a(n * n, 0.0);
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            double value = 0.0;
            for (std::size_t k = 0; k < n; ++k) {
                value += left[i * n + k] * expected[k] *
                         right[j * n + k];
            }
            a[i * n + j] = value;
        }
    }
    verify_basic("ill conditioned", a, n, n);

    const gsb::SvdResult result = gsb::svd(a, n, n);
    check(result.ok(), "explicit spectrum status");
    check(result.rank == n, "explicit spectrum full rank");
    double singular_error = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        singular_error =
            std::max(singular_error,
                     std::abs(result.singular_values[i] - expected[i]));
    }
    check_error_less("explicit spectrum singular values",
                     singular_error,
                     1.0e-12);
}

void test_scaled() {
    Matrix a = random_matrix(21, 13, 17);
    for (double& value : a) {
        value *= 1.0e220;
    }
    gsb::SvdResult result = gsb::svd(a, 21, 13);
    check(result.ok(), "large scale status");
    Matrix normalized(a.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        normalized[i] = a[i] * 1.0e-220;
    }
    for (double& value : result.singular_values) {
        value *= 1.0e-220;
    }
    check_error_less("large scale reconstruction",
                     reconstruction_error(normalized, 21, 13, result),
                     1.0e-12);

    a = random_matrix(21, 13, 18);
    for (double& value : a) {
        value *= 1.0e-220;
    }
    result = gsb::svd(a, 21, 13);
    check(result.ok(), "small scale status");
    for (std::size_t i = 0; i < a.size(); ++i) {
        normalized[i] = a[i] * 1.0e220;
    }
    for (double& value : result.singular_values) {
        value *= 1.0e220;
    }
    check_error_less("small scale reconstruction",
                     reconstruction_error(normalized, 21, 13, result),
                     1.0e-12);
}

void test_solve() {
    constexpr std::size_t m = 14;
    constexpr std::size_t n = 9;
    constexpr std::size_t rhs = 3;
    Matrix a = random_matrix(m, n, 123);
    Matrix x_true = random_matrix(n, rhs, 124);
    const Matrix b = multiply(a, m, n, x_true, rhs);

    const gsb::SvdResult result =
        gsb::svd_solve(a, m, n, b, rhs, 0.0);
    check(result.ok(), "solve status");
    check(result.solution.size() == n * rhs, "solve dimension");
    check_error_less("solve residual",
                     solve_residual(a, m, n, b, rhs, result.solution),
                     1.0e-12);

    const Matrix diagonal = {
        2.0, 0.0, 0.0,
        0.0, 3.0, 0.0,
        0.0, 0.0, 0.0,
    };
    const Matrix b2 = {4.0, 9.0, 5.0};
    const gsb::SvdResult min_norm =
        gsb::svd_solve(diagonal, 3, 3, b2, 1, 0.0);
    check(min_norm.ok(), "minimum norm status");
    check(min_norm.rank == 2, "minimum norm rank");
    check(std::abs(min_norm.solution[0] - 2.0) < 1.0e-13,
          "minimum norm x0");
    check(std::abs(min_norm.solution[1] - 3.0) < 1.0e-13,
          "minimum norm x1");
    check(std::abs(min_norm.solution[2]) < 1.0e-13,
          "minimum norm null component");

    const Matrix underdetermined = {
        1.0, 0.0, 1.0,
        0.0, 1.0, 0.0,
    };
    const Matrix b3 = {2.0, 3.0};
    const gsb::SvdResult under =
        gsb::svd_solve(underdetermined, 2, 3, b3, 1, 0.0);
    check(under.ok(), "underdetermined status");
    check_error_less("underdetermined residual",
                     solve_residual(underdetermined, 2, 3, b3, 1,
                                    under.solution),
                     1.0e-12);
    check(std::abs(under.solution[0] - 1.0) < 1.0e-13 &&
              std::abs(under.solution[1] - 3.0) < 1.0e-13 &&
              std::abs(under.solution[2] - 1.0) < 1.0e-13,
          "underdetermined minimum norm");

    const Matrix truncated = {
        5.0, 0.0, 0.0,
        0.0, 1.0, 0.0,
        0.0, 0.0, 0.01,
    };
    const Matrix b4 = {5.0, 2.0, 1.0};
    const gsb::SvdResult cut =
        gsb::svd_solve(truncated, 3, 3, b4, 1, 0.1);
    check(cut.ok(), "threshold status");
    check(cut.rank == 2, "threshold rank");
    check(std::abs(cut.solution[0] - 1.0) < 1.0e-13 &&
              std::abs(cut.solution[1] - 2.0) < 1.0e-13 &&
              std::abs(cut.solution[2]) < 1.0e-13,
          "threshold minimum norm");

    const gsb::SvdResult zero =
        gsb::svd_solve(Matrix(6, 0.0), 2, 3,
                       Matrix{1.0, 2.0, 3.0, 4.0}, 2, 0.0);
    check(zero.ok(), "zero solve status");
    check(std::all_of(zero.solution.begin(),
                      zero.solution.end(),
                      [](double value) { return value == 0.0; }),
          "zero solve");
}

} // namespace

int main() {
    test_errors();
    test_zero();
    test_shapes();
    test_rank_deficient();
    test_ill_conditioned_and_clustered();
    test_scaled();
    test_solve();

    if (!failures.empty()) {
        for (const Failure& failure : failures) {
            std::cerr << "FAIL: " << failure.label
                      << " = " << failure.value
                      << " > " << failure.limit << '\n';
        }
        return 1;
    }
    std::cout << "all tests passed\n";
    return 0;
}
