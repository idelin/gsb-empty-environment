#include "sparse_direct/sparse_direct.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

double residual(const sparsedirect::SparseMatrix& matrix,
                const std::vector<double>& x,
                const std::vector<double>& b) {
    std::vector<long double> r(b.size());
    for (std::size_t i = 0; i < b.size(); ++i) {
        r[i] = b[i];
    }
    for (int row = 0; row < matrix.rows; ++row) {
        for (std::int64_t p = matrix.row_ptr[static_cast<std::size_t>(row)];
             p < matrix.row_ptr[static_cast<std::size_t>(row) + 1]; ++p) {
            const int col = matrix.col_ind[static_cast<std::size_t>(p)];
            const long double value =
                matrix.values[static_cast<std::size_t>(p)];
            if (row <= col) {
                r[static_cast<std::size_t>(row)] -=
                    value *
                    static_cast<long double>(x[static_cast<std::size_t>(col)]);
                if (row != col) {
                    r[static_cast<std::size_t>(col)] -=
                        value *
                        static_cast<long double>(x[static_cast<std::size_t>(row)]);
                }
            }
        }
    }
    long double sum = 0.0L;
    for (long double value : r) {
        sum += value * value;
    }
    return static_cast<double>(std::sqrt(sum));
}

sparsedirect::SparseMatrix makeTridiagonal(int n) {
    std::vector<int> rows;
    std::vector<int> cols;
    std::vector<double> values;
    for (int i = 0; i < n; ++i) {
        rows.push_back(i);
        cols.push_back(i);
        values.push_back(4.0);
        if (i + 1 < n) {
            rows.push_back(i);
            cols.push_back(i + 1);
            values.push_back(-1.0);
        }
    }
    return sparsedirect::SparseMatrix::fromTriplets(n, rows, cols, values);
}

sparsedirect::SparseMatrix makeLowerTridiagonal(int n) {
    std::vector<int> rows;
    std::vector<int> cols;
    std::vector<double> values;
    for (int i = 0; i < n; ++i) {
        rows.push_back(i);
        cols.push_back(i);
        values.push_back(4.0);
        if (i > 0) {
            rows.push_back(i);
            cols.push_back(i - 1);
            values.push_back(-1.0);
        }
    }
    return sparsedirect::SparseMatrix::fromTriplets(
        n, rows, cols, values, sparsedirect::StorageTriangle::Lower);
}

sparsedirect::SparseMatrix makeGrid2D(int nx, int ny, bool indefinite = false) {
    const int n = nx * ny;
    auto id = [nx](int x, int y) { return y * nx + x; };
    std::vector<int> rows;
    std::vector<int> cols;
    std::vector<double> values;
    for (int y = 0; y < ny; ++y) {
        for (int x = 0; x < nx; ++x) {
            const int node = id(x, y);
            double diagonal = 0.0;
            const int dx[4] = {1, -1, 0, 0};
            const int dy[4] = {0, 0, 1, -1};
            for (int k = 0; k < 4; ++k) {
                const int nxv = x + dx[k];
                const int nyv = y + dy[k];
                if (nxv >= 0 && nxv < nx && nyv >= 0 && nyv < ny) {
                    const int other = id(nxv, nyv);
                    if (node < other) {
                        rows.push_back(node);
                        cols.push_back(other);
                        values.push_back(-1.0);
                    }
                    diagonal += 1.0;
                }
            }
            rows.push_back(node);
            cols.push_back(node);
            values.push_back(indefinite ? -2.0 : diagonal + 2.0);
        }
    }
    return sparsedirect::SparseMatrix::fromTriplets(n, rows, cols, values);
}

void testTridiagonal() {
    const int n = 400;
    const sparsedirect::SparseMatrix matrix = makeTridiagonal(n);
    std::vector<double> expected(static_cast<std::size_t>(n), 1.0);
    std::vector<double> rhs(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        rhs[static_cast<std::size_t>(i)] =
            4.0 * expected[static_cast<std::size_t>(i)];
        if (i > 0) {
            rhs[static_cast<std::size_t>(i)] -=
                expected[static_cast<std::size_t>(i - 1)];
        }
        if (i + 1 < n) {
            rhs[static_cast<std::size_t>(i)] -=
                expected[static_cast<std::size_t>(i + 1)];
        }
    }

    sparsedirect::SparseCholeskySolver solver;
    std::string error;
    check(solver.analyze(matrix, &error) == sparsedirect::Status::Success,
          "tridiagonal analysis: " + error);
    check(solver.factorize(matrix, &error) == sparsedirect::Status::Success,
          "tridiagonal factorization: " + error);
    std::vector<double> actual(static_cast<std::size_t>(n));
    check(solver.solve(rhs, actual, 1, &error) ==
              sparsedirect::Status::Success,
          "tridiagonal solve: " + error);
    double maximum_error = 0.0;
    for (int i = 0; i < n; ++i) {
        maximum_error = std::max(
            maximum_error,
            std::abs(actual[static_cast<std::size_t>(i)] -
                     expected[static_cast<std::size_t>(i)]));
    }
    check(maximum_error < 1.0e-11, "tridiagonal solution accuracy");
    check(residual(matrix, actual, rhs) < 1.0e-11, "tridiagonal residual");
}

void testLowerInputAndReuse() {
    const int n = 300;
    sparsedirect::SparseMatrix matrix = makeLowerTridiagonal(n);
    sparsedirect::SparseCholeskySolver solver;
    std::string error;
    check(solver.analyze(matrix, &error) == sparsedirect::Status::Success,
          "lower-triangular analysis: " + error);

    std::vector<double> rhs(static_cast<std::size_t>(n), 2.0);
    std::vector<double> first;
    check(solver.factorize(matrix, &error) == sparsedirect::Status::Success,
          "lower-triangular factorization: " + error);
    check(solver.solve(rhs, first, 1, &error) == sparsedirect::Status::Success,
          "lower-triangular solve: " + error);

    std::vector<double> values = solver.upperValues();
    for (double& value : values) {
        value *= 2.0;
    }
    check(solver.factorize(values, &error) == sparsedirect::Status::Success,
          "structure-reuse factorization: " + error);
    std::vector<double> second;
    check(solver.solve(rhs, second, 1, &error) == sparsedirect::Status::Success,
          "structure-reuse solve: " + error);
    for (int i = 0; i < n; ++i) {
        check(std::abs(second[static_cast<std::size_t>(i)] * 2.0 -
                       first[static_cast<std::size_t>(i)]) <
                  1.0e-10,
              "structure reuse preserves the linear scaling");
    }
}

void testMultipleRightHandSides() {
    const int nx = 24;
    const int ny = 21;
    const sparsedirect::SparseMatrix matrix = makeGrid2D(nx, ny);
    const int n = nx * ny;
    const int rhs_count = 5;
    std::vector<double> rhs(static_cast<std::size_t>(n) *
                                static_cast<std::size_t>(rhs_count),
                            0.0);
    std::mt19937 generator(12345);
    std::uniform_real_distribution<double> distribution(-1.0, 1.0);
    for (double& value : rhs) {
        value = distribution(generator);
    }

    sparsedirect::SparseCholeskySolver solver;
    std::string error;
    check(solver.analyze(matrix, &error) == sparsedirect::Status::Success,
          "grid analysis: " + error);
    check(solver.factorize(matrix, &error) == sparsedirect::Status::Success,
          "grid factorization: " + error);
    std::vector<double> solution;
    check(solver.solve(rhs, solution, rhs_count, &error) ==
              sparsedirect::Status::Success,
          "multi-rhs solve: " + error);
    for (int k = 0; k < rhs_count; ++k) {
        std::vector<double> block_rhs(static_cast<std::size_t>(n));
        std::vector<double> block_solution(static_cast<std::size_t>(n));
        for (int i = 0; i < n; ++i) {
            block_rhs[static_cast<std::size_t>(i)] =
                rhs[static_cast<std::size_t>(k * n + i)];
            block_solution[static_cast<std::size_t>(i)] =
                solution[static_cast<std::size_t>(k * n + i)];
        }
        const double r = residual(matrix, block_solution, block_rhs);
        double bnorm = 0.0;
        for (double value : block_rhs) {
            bnorm += value * value;
        }
        bnorm = std::sqrt(bnorm);
        check(r / bnorm < 1.0e-11, "multi-rhs relative residual");
    }
}

void testErrors() {
    {
        std::vector<int> rows = {0, 0, 1, 1};
        std::vector<int> cols = {0, 1, 0, 1};
        std::vector<double> values = {2.0, 0.5, 0.7, 2.0};
        sparsedirect::SparseMatrix matrix =
            sparsedirect::SparseMatrix::fromTriplets(
                2, rows, cols, values, sparsedirect::StorageTriangle::Full);
        sparsedirect::SparseCholeskySolver solver;
        check(solver.analyze(matrix) == sparsedirect::Status::NotSymmetric,
              "asymmetric matrix is rejected");
    }
    {
        const sparsedirect::SparseMatrix matrix = makeGrid2D(20, 19, true);
        sparsedirect::SparseCholeskySolver solver;
        check(solver.analyze(matrix) == sparsedirect::Status::Success,
              "indefinite matrix analyzes structurally");
        check(solver.factorize(matrix) ==
                  sparsedirect::Status::NotPositiveDefinite,
              "indefinite matrix is rejected");
    }
    {
        std::vector<int> rows;
        std::vector<int> cols;
        std::vector<double> values;
        for (int i = 0; i < 8; ++i) {
            rows.push_back(i);
            cols.push_back(i);
            values.push_back(2.0);
            if (i + 1 < 8) {
                rows.push_back(i);
                cols.push_back(i + 1);
                values.push_back(-1.0);
            }
        }
        std::vector<double> singular_values = values;
        for (int i = 0; i < 8; ++i) {
            singular_values[static_cast<std::size_t>(i)] = 1.0;
        }
        sparsedirect::SparseMatrix matrix =
            sparsedirect::SparseMatrix::fromTriplets(8, rows, cols,
                                                     singular_values);
        sparsedirect::SparseCholeskySolver solver;
        check(solver.analyze(matrix) == sparsedirect::Status::Success,
              "singular matrix analyzes structurally");
        check(solver.factorize(matrix) == sparsedirect::Status::Singular,
              "singular matrix is rejected");
    }
}

void testRandomSymmetric() {
    const int n = 350;
    std::mt19937 generator(777);
    std::uniform_real_distribution<double> distribution(-1.0, 1.0);
    std::vector<std::vector<double>> dense(
        static_cast<std::size_t>(n),
        std::vector<double>(static_cast<std::size_t>(n), 0.0));
    std::vector<int> rows;
    std::vector<int> cols;
    std::vector<double> values;
    for (int i = 0; i < n; ++i) {
        dense[static_cast<std::size_t>(i)][static_cast<std::size_t>(i)] =
            10.0 + std::abs(distribution(generator));
        rows.push_back(i);
        cols.push_back(i);
        values.push_back(
            dense[static_cast<std::size_t>(i)][static_cast<std::size_t>(i)]);
    }
    for (int i = 0; i < n; ++i) {
        for (int j = i + 1; j < n; ++j) {
            if (std::abs(i - j) <= 7 || (i * 37 + j * 17) % 113 == 0) {
                const double value = 0.2 * distribution(generator);
                dense[static_cast<std::size_t>(i)][static_cast<std::size_t>(j)] =
                    value;
                dense[static_cast<std::size_t>(j)][static_cast<std::size_t>(i)] =
                    value;
                rows.push_back(i);
                cols.push_back(j);
                values.push_back(value);
            }
        }
    }
    sparsedirect::SparseMatrix matrix =
        sparsedirect::SparseMatrix::fromTriplets(n, rows, cols, values);
    std::vector<double> expected(static_cast<std::size_t>(n));
    for (double& value : expected) {
        value = distribution(generator);
    }
    std::vector<double> rhs(static_cast<std::size_t>(n), 0.0);
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < n; ++j) {
            rhs[static_cast<std::size_t>(i)] +=
                dense[static_cast<std::size_t>(i)]
                     [static_cast<std::size_t>(j)] *
                expected[static_cast<std::size_t>(j)];
        }
    }

    sparsedirect::SparseCholeskySolver solver;
    std::string error;
    check(solver.analyze(matrix, &error) == sparsedirect::Status::Success,
          "random analysis: " + error);
    check(solver.factorize(matrix, &error) == sparsedirect::Status::Success,
          "random factorization: " + error);
    std::vector<double> actual;
    check(solver.solve(rhs, actual, 1, &error) == sparsedirect::Status::Success,
          "random solve: " + error);
    for (int i = 0; i < n; ++i) {
        check(std::abs(actual[static_cast<std::size_t>(i)] -
                       expected[static_cast<std::size_t>(i)]) <
                  1.0e-10,
              "random symmetric solution");
    }
    check(residual(matrix, actual, rhs) < 1.0e-11, "random residual");
}

}  // namespace

int main() {
    testTridiagonal();
    testLowerInputAndReuse();
    testMultipleRightHandSides();
    testErrors();
    testRandomSymmetric();
    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "all sparse direct solver tests passed\n";
    return EXIT_SUCCESS;
}
