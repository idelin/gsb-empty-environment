#include "gsb/smith.hpp"

#include <algorithm>
#include <iostream>
#include <numeric>
#include <random>
#include <string>
#include <vector>

using namespace gsb;

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

void checkEqual(const BigInt& actual, const BigInt& expected,
                const std::string& message) {
    if (actual != expected) {
        ++failures;
        std::cerr << "FAIL: " << message << " got=" << actual.toString()
                  << " expected=" << expected.toString() << '\n';
    }
}

using DenseInt = std::vector<std::vector<BigInt>>;

TripletMatrix toTriplets(const DenseInt& matrix) {
    const int rows = static_cast<int>(matrix.size());
    const int columns = rows == 0 ? 0 : static_cast<int>(matrix[0].size());
    std::vector<Triplet> triplets;
    for (int i = 0; i < rows; ++i) {
        for (int j = 0; j < columns; ++j) {
            if (!matrix[i][j].isZero()) {
                triplets.emplace_back(i, j, matrix[i][j]);
            }
        }
    }
    return TripletMatrix(rows, columns, std::move(triplets));
}

BigInt determinantLeibniz(const DenseInt& matrix) {
    const int n = static_cast<int>(matrix.size());
    std::vector<int> permutation(n);
    std::iota(permutation.begin(), permutation.end(), 0);
    BigInt result{0};
    do {
        BigInt term{1};
        int inversions = 0;
        for (int i = 0; i < n; ++i) {
            term *= matrix[i][permutation[i]];
            for (int j = i + 1; j < n; ++j) {
                if (permutation[i] > permutation[j]) ++inversions;
            }
        }
        if ((inversions & 1) != 0) term = -term;
        result += term;
    } while (std::next_permutation(permutation.begin(), permutation.end()));
    return result;
}

BigInt determinantDenseMatrix(const BigDenseMatrix& matrix) {
    DenseInt copy(static_cast<std::size_t>(matrix.rows()),
                  std::vector<BigInt>(static_cast<std::size_t>(matrix.columns())));
    for (int i = 0; i < matrix.rows(); ++i) {
        for (int j = 0; j < matrix.columns(); ++j) copy[i][j] = matrix(i, j);
    }
    return determinantLeibniz(copy);
}

DenseInt selectMinor(const DenseInt& matrix, const std::vector<int>& rows,
                    const std::vector<int>& columns) {
    DenseInt result(rows.size(), std::vector<BigInt>(columns.size()));
    for (std::size_t i = 0; i < rows.size(); ++i) {
        for (std::size_t j = 0; j < columns.size(); ++j) {
            result[i][j] = matrix[rows[i]][columns[j]];
        }
    }
    return result;
}

std::vector<BigInt> referenceInvariantFactors(const DenseInt& matrix) {
    const int m = static_cast<int>(matrix.size());
    const int n = m == 0 ? 0 : static_cast<int>(matrix[0].size());
    const int limit = std::min(m, n);
    std::vector<BigInt> delta(limit + 1, BigInt{0});
    delta[0] = BigInt{1};

    for (int k = 1; k <= limit; ++k) {
        std::vector<int> rowMask(m, 0);
        std::fill(rowMask.end() - k, rowMask.end(), 1);
        do {
            std::vector<int> rows;
            for (int i = 0; i < m; ++i) if (rowMask[i]) rows.push_back(i);
            std::vector<int> columnMask(n, 0);
            std::fill(columnMask.end() - k, columnMask.end(), 1);
            do {
                std::vector<int> columns;
                for (int j = 0; j < n; ++j) {
                    if (columnMask[j]) columns.push_back(j);
                }
                BigInt determinant =
                    determinantLeibniz(selectMinor(matrix, rows, columns));
                delta[k] = gcdAbs(delta[k], determinant.abs());
            } while (std::next_permutation(columnMask.begin(), columnMask.end()));
        } while (std::next_permutation(rowMask.begin(), rowMask.end()));
    }

    std::vector<BigInt> factors;
    for (int k = 1; k <= limit; ++k) {
        if (delta[k].isZero()) break;
        factors.push_back(delta[k] / delta[k - 1]);
    }
    return factors;
}

BigDenseMatrix multiplyMatrices(const BigDenseMatrix& left,
                               const BigDenseMatrix& right) {
    check(left.columns() == right.rows(), "matrix multiplication dimensions");
    BigDenseMatrix result(left.rows(), right.columns());
    for (int i = 0; i < left.rows(); ++i) {
        for (int k = 0; k < left.columns(); ++k) {
            if (left(i, k).isZero()) continue;
            for (int j = 0; j < right.columns(); ++j) {
                result(i, j) += left(i, k) * right(k, j);
            }
        }
    }
    return result;
}

BigDenseMatrix denseFromTriplet(const TripletMatrix& matrix) {
    BigDenseMatrix result(matrix.rows(), matrix.columns());
    for (const Triplet& triplet : matrix.triplets()) {
        result(triplet.row, triplet.column) += triplet.value;
    }
    return result;
}

void verifySmithTransforms(const DenseInt& dense, const std::string& label) {
    TripletMatrix matrix = toTriplets(dense);
    AlgebraOptions options;
    options.computeLeftTransform = true;
    options.computeRightTransform = true;
    options.componentDecomposition = false;
    SmithForm form = computeSmithForm(matrix, options);
    std::vector<BigInt> expected = referenceInvariantFactors(dense);
    check(form.invariantFactors == expected, label + ": invariant factors match minors");

    BigDenseMatrix a = denseFromTriplet(matrix);
    BigDenseMatrix uA = multiplyMatrices(form.leftTransform, a);
    BigDenseMatrix s = multiplyMatrices(uA, form.rightTransform);
    check(s.rows() == matrix.rows() && s.columns() == matrix.columns(),
          label + ": S dimensions");
    for (int i = 0; i < s.rows(); ++i) {
        for (int j = 0; j < s.columns(); ++j) {
            if (i == j && i < form.rank) {
                checkEqual(s(i, j), form.invariantFactors[i],
                           label + ": diagonal invariant");
            } else {
                check(s(i, j).isZero(), label + ": Smith off-diagonal zero");
            }
        }
    }

    if (form.leftTransform.rows() <= 5) {
        BigInt detU = determinantDenseMatrix(form.leftTransform);
        check(detU == BigInt{1} || detU == BigInt{-1}, label + ": U unimodular");
    }
    if (form.rightTransform.columns() <= 5) {
        BigInt detV = determinantDenseMatrix(form.rightTransform);
        check(detV == BigInt{1} || detV == BigInt{-1}, label + ": V unimodular");
    }
}

void verifySolution(const DenseInt& dense, const std::vector<BigInt>& rhs,
                    const std::string& label, bool expectSolvable) {
    TripletMatrix matrix = toTriplets(dense);
    AlgebraOptions options;
    options.computeKernelBasis = true;
    Solution solution = solveLinearSystem(matrix, rhs, options);
    check(solution.solvable == expectSolvable, label + ": solvability flag");
    if (!expectSolvable) return;

    const int m = static_cast<int>(dense.size());
    const int n = m == 0 ? 0 : static_cast<int>(dense[0].size());
    std::vector<BigInt> residual(m, BigInt{0});
    for (int i = 0; i < m; ++i) {
        for (int j = 0; j < n; ++j) {
            residual[i] += dense[i][j] * solution.particular[j];
        }
        check(residual[i] == rhs[i], label + ": particular residual");
    }

    SmithForm form = computeSmithForm(matrix);
    const int expectedKernelDimension = n - form.rank;
    check(solution.kernelBasis.rows() == expectedKernelDimension,
          label + ": kernel dimension");
    check(solution.kernelBasis.columns() == n, label + ": kernel width");

    for (int k = 0; k < solution.kernelBasis.rows(); ++k) {
        for (int i = 0; i < m; ++i) {
            BigInt value{0};
            for (int j = 0; j < n; ++j) {
                value += dense[i][j] * solution.kernelBasis(k, j);
            }
            check(value.isZero(), label + ": kernel vector annihilated");
        }
    }

    if (expectedKernelDimension > 0 && expectedKernelDimension <= 5) {
        BigInt minorGcd{0};
        std::vector<int> mask(n, 0);
        std::fill(mask.end() - expectedKernelDimension, mask.end(), 1);
        do {
            std::vector<int> columns;
            for (int j = 0; j < n; ++j) if (mask[j]) columns.push_back(j);
            DenseInt minor(expectedKernelDimension,
                           std::vector<BigInt>(expectedKernelDimension));
            for (int i = 0; i < expectedKernelDimension; ++i) {
                for (int j = 0; j < expectedKernelDimension; ++j) {
                    minor[i][j] = solution.kernelBasis(i, columns[j]);
                }
            }
            minorGcd = gcdAbs(minorGcd, determinantLeibniz(minor).abs());
        } while (std::next_permutation(mask.begin(), mask.end()));
        check(minorGcd == BigInt{1}, label + ": kernel basis is saturated");
    }
}

DenseInt makeRandomMatrix(std::mt19937_64& rng, int m, int n, int range,
                          double zeroProbability) {
    DenseInt matrix(m, std::vector<BigInt>(n));
    std::bernoulli_distribution zero(zeroProbability);
    std::uniform_int_distribution<int> value(-range, range);
    for (int i = 0; i < m; ++i) {
        for (int j = 0; j < n; ++j) {
            if (!zero(rng)) matrix[i][j] = BigInt{value(rng)};
        }
    }
    return matrix;
}

} // namespace

int main() {
    const DenseInt fixedCases[] = {
        {{BigInt{2}, BigInt{0}}, {BigInt{0}, BigInt{3}}},
        {{BigInt{6}, BigInt{10}}, {BigInt{10}, BigInt{6}}},
        {{BigInt{2}, BigInt{4}}, {BigInt{0}, BigInt{3}}},
        {{BigInt{2}, BigInt{4}}, {BigInt{1}, BigInt{2}}},
        {{BigInt{0}, BigInt{0}, BigInt{0}},
         {BigInt{0}, BigInt{2}, BigInt{4}},
         {BigInt{0}, BigInt{6}, BigInt{12}}},
        {{BigInt{-12}, BigInt{18}, BigInt{0}},
         {BigInt{30}, BigInt{-42}, BigInt{7}},
         {BigInt{0}, BigInt{0}, BigInt{0}}},
        {{BigInt{6}, BigInt{0}, BigInt{0}, BigInt{0}},
         {BigInt{0}, BigInt{10}, BigInt{0}, BigInt{0}},
         {BigInt{0}, BigInt{0}, BigInt{15}, BigInt{0}},
         {BigInt{0}, BigInt{0}, BigInt{0}, BigInt{21}}},
    };

    for (std::size_t i = 0; i < std::size(fixedCases); ++i) {
        const std::string label = "fixed-" + std::to_string(i);
        std::vector<BigInt> expected = referenceInvariantFactors(fixedCases[i]);
        TripletMatrix matrix = toTriplets(fixedCases[i]);
        SmithForm form = computeSmithForm(matrix);
        check(form.invariantFactors == expected, label + " factors");
        for (std::size_t k = 1; k < form.invariantFactors.size(); ++k) {
            check(form.invariantFactors[k - 1].divides(form.invariantFactors[k]),
                  label + " divisibility chain");
        }
        verifySmithTransforms(fixedCases[i], label);
    }

    {
        TripletMatrix matrix = toTriplets(DenseInt{});
        SmithForm form = computeSmithForm(matrix);
        check(form.rank == 0 && form.invariantFactors.empty(), "empty matrix");
        Solution solution = solveLinearSystem(matrix, {}, {});
        check(solution.solvable && solution.kernelBasis.rows() == 0,
              "empty system");
    }

    {
        DenseInt matrix{{BigInt{2}}};
        verifySolution(matrix, {BigInt{2}}, "single-divisible", true);
        verifySolution(matrix, {BigInt{3}}, "single-nondivisible", false);
        DenseInt rankOne{{BigInt{1}, BigInt{1}}, {BigInt{1}, BigInt{1}}};
        verifySolution(rankOne, {BigInt{2}, BigInt{2}}, "rank-one-consistent", true);
        verifySolution(rankOne, {BigInt{1}, BigInt{2}}, "rank-one-inconsistent",
                       false);
    }

    {
        const BigInt hugeCoefficient =
            BigInt::parseDecimal("1234567890123456789012345678901234567890");
        DenseInt matrix{{hugeCoefficient}};
        std::vector<BigInt> rhs{hugeCoefficient * BigInt{7}};
        verifySolution(matrix, rhs, "huge-coefficient", true);
        SmithForm form = computeSmithForm(toTriplets(matrix));
        checkEqual(form.invariantFactors[0], hugeCoefficient, "huge SNF factor");
    }

    std::mt19937_64 rng(20261212);
    for (int caseIndex = 0; caseIndex < 120; ++caseIndex) {
        const int m = 1 + static_cast<int>(rng() % 5);
        const int n = 1 + static_cast<int>(rng() % 5);
        const int range = 1 + static_cast<int>(rng() % 12);
        const double zeroProbability = (caseIndex % 3 == 0) ? 0.45 : 0.12;
        DenseInt matrix = makeRandomMatrix(rng, m, n, range, zeroProbability);
        const std::string label = "random-" + std::to_string(caseIndex);

        SmithForm form = computeSmithForm(toTriplets(matrix));
        std::vector<BigInt> expected = referenceInvariantFactors(matrix);
        check(form.invariantFactors == expected, label + " minor reference");
        for (std::size_t k = 1; k < form.invariantFactors.size(); ++k) {
            check(form.invariantFactors[k - 1].divides(form.invariantFactors[k]),
                  label + " chain");
        }

        if (caseIndex % 4 == 0) verifySmithTransforms(matrix, label);

        DenseInt particularSource = makeRandomMatrix(rng, 1, n, 4, 0.0);
        std::vector<BigInt> x = particularSource[0];
        std::vector<BigInt> rhs(m, BigInt{0});
        for (int i = 0; i < m; ++i) {
            for (int j = 0; j < n; ++j) rhs[i] += matrix[i][j] * x[j];
        }
        verifySolution(matrix, rhs, label + "-generated", true);

        if (caseIndex % 5 == 0) {
            std::vector<BigInt> randomRhs(m);
            for (int i = 0; i < m; ++i) {
                randomRhs[i] = BigInt{static_cast<std::int64_t>(
                    static_cast<int>(rng() % 21) - 10)};
            }
            Solution solution = solveLinearSystem(toTriplets(matrix), randomRhs);
            if (solution.solvable) {
                std::vector<BigInt> residual(m);
                for (int i = 0; i < m; ++i) {
                    for (int j = 0; j < n; ++j) {
                        residual[i] += matrix[i][j] * solution.particular[j];
                    }
                    check(residual[i] == randomRhs[i],
                          label + " random rhs residual");
                }
            }
        }
    }

    // Explicit disconnected block matrix with duplicated component chains.
    {
        DenseInt block = {
            {BigInt{2}, BigInt{0}, BigInt{0}, BigInt{0}},
            {BigInt{0}, BigInt{3}, BigInt{0}, BigInt{0}},
            {BigInt{0}, BigInt{0}, BigInt{4}, BigInt{0}},
            {BigInt{0}, BigInt{0}, BigInt{0}, BigInt{5}},
        };
        SmithForm form = computeSmithForm(toTriplets(block));
        std::vector<BigInt> expected{BigInt{1}, BigInt{1}, BigInt{2}, BigInt{60}};
        check(form.invariantFactors == expected, "diagonal-block canonical merge");
    }

    if (failures == 0) {
        std::cout << "test_smith: all checks passed\n";
        return 0;
    }
    std::cerr << "test_smith: " << failures << " failures\n";
    return 1;
}
