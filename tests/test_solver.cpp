#include "gsb/tridiagonal.hpp"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        ++g_failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

double maxAbsEigenvalueError(const std::vector<double>& expected,
                            const std::vector<double>& actual) {
    double result = 0.0;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        result = std::max(result, std::abs(expected[i] - actual[i]));
    }
    return result;
}

void validateMatrix(const std::vector<double>& d,
                    const std::vector<double>& e,
                    const gsb::EigenResult& result,
                    double residualTolerance = 2.0e-12,
                    double orthogonalityTolerance = 2.0e-12) {
    const std::size_t n = d.size();
    check(result.error == gsb::ErrorCode::Ok,
          std::string("solver returned ") + gsb::errorCodeName(result.error) + ": " + result.message);
    check(result.eigenvalues.size() == result.count, "eigenvalue count matches result count");
    check(result.eigenvectors.size() == n * result.count, "vector matrix has n*count doubles");

    for (std::size_t i = 1; i < result.eigenvalues.size(); ++i) {
        check(result.eigenvalues[i] >= result.eigenvalues[i - 1], "eigenvalues are ascending");
    }

    double maximumNormError = 0.0;
    double maximumGramError = 0.0;
    double maximumResidual = 0.0;
    double scale = 0.0;
    for (double value : d) scale = std::max(scale, std::abs(value));
    for (double value : e) scale = std::max(scale, std::abs(value));
    if (scale == 0.0) scale = 1.0;

    for (std::size_t j = 0; j < result.count; ++j) {
        const double* v = result.eigenvectors.data() + j * n;
        double normSquared = 0.0;
        for (std::size_t i = 0; i < n; ++i) normSquared += v[i] * v[i];
        maximumNormError = std::max(maximumNormError, std::abs(std::sqrt(normSquared) - 1.0));

        double residualSquared = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            double residual = (d[i] - result.eigenvalues[j]) * v[i];
            if (i > 0) residual += e[i - 1] * v[i - 1];
            if (i + 1 < n) residual += e[i] * v[i + 1];
            residualSquared += residual * residual;
        }
        maximumResidual = std::max(maximumResidual, std::sqrt(residualSquared) / scale);

        for (std::size_t k = 0; k < j; ++k) {
            const double* q = result.eigenvectors.data() + k * n;
            double dot = 0.0;
            for (std::size_t i = 0; i < n; ++i) dot += v[i] * q[i];
            maximumGramError = std::max(maximumGramError, std::abs(dot));
        }
    }

    std::cout << "  n=" << n << " k=" << result.count
              << " maxNormErr=" << maximumNormError
              << " maxGramErr=" << maximumGramError
              << " maxRelativeResidual=" << maximumResidual << '\n';
    check(maximumNormError <= orthogonalityTolerance, "unit norm error below tolerance");
    check(maximumGramError <= orthogonalityTolerance, "pairwise orthogonality below tolerance");
    check(maximumResidual <= residualTolerance, "relative eigen-equation residual below tolerance");
}

gsb::EigenResult solveOrDie(const std::vector<double>& d,
                            const std::vector<double>& e,
                            const gsb::ClosedRange* range = nullptr) {
    gsb::EigenResult result;
    gsb::ErrorCode code = gsb::solveTridiagonal(d.data(), e.data(), d.size(), range, result);
    if (code != gsb::ErrorCode::Ok) {
        std::cerr << "unexpected solver error: " << gsb::errorCodeName(code)
                  << " " << result.message << '\n';
    }
    check(code == gsb::ErrorCode::Ok, "solveTridiagonal success");
    return result;
}

std::vector<double> denseJacobiEigenvalues(const std::vector<double>& d,
                                          const std::vector<double>& e) {
    const std::size_t n = d.size();
    std::vector<double> a(n * n, 0.0);
    for (std::size_t i = 0; i < n; ++i) a[i * n + i] = d[i];
    for (std::size_t i = 0; i + 1 < n; ++i) {
        a[i * n + (i + 1)] = e[i];
        a[(i + 1) * n + i] = e[i];
    }

    double frobeniusSquared = 0.0;
    for (double value : d) frobeniusSquared += value * value;
    for (double value : e) frobeniusSquared += 2.0 * value * value;

    for (int sweep = 0; sweep < 120; ++sweep) {
        double offDiagonalSquared = 0.0;
        for (std::size_t p = 0; p < n; ++p) {
            for (std::size_t q = p + 1; q < n; ++q) {
                const double apq = a[p * n + q];
                offDiagonalSquared += apq * apq;
                if (std::abs(apq) <= 1.0e-15) continue;
                const double tau = (a[q * n + q] - a[p * n + p]) / (2.0 * apq);
                double t;
                if (tau >= 0.0) t = 1.0 / (tau + std::sqrt(1.0 + tau * tau));
                else t = -1.0 / (-tau + std::sqrt(1.0 + tau * tau));
                const double c = 1.0 / std::sqrt(1.0 + t * t);
                const double s = t * c;
                const double app = a[p * n + p];
                const double aqq = a[q * n + q];
                a[p * n + p] = c * c * app - 2.0 * c * s * apq + s * s * aqq;
                a[q * n + q] = s * s * app + 2.0 * c * s * apq + c * c * aqq;
                a[p * n + q] = a[q * n + p] = 0.0;
                for (std::size_t k = 0; k < n; ++k) {
                    if (k == p || k == q) continue;
                    const double akp = a[k * n + p];
                    const double akq = a[k * n + q];
                    const double newP = c * akp - s * akq;
                    const double newQ = s * akp + c * akq;
                    a[k * n + p] = a[p * n + k] = newP;
                    a[k * n + q] = a[q * n + k] = newQ;
                }
            }
        }
        if (std::sqrt(offDiagonalSquared) <= 1.0e-13 * std::sqrt(frobeniusSquared)) break;
    }

    std::vector<double> eigenvalues(n);
    for (std::size_t i = 0; i < n; ++i) eigenvalues[i] = a[i * n + i];
    std::sort(eigenvalues.begin(), eigenvalues.end());
    return eigenvalues;
}

void testJacobiDifferentialReference() {
    std::cout << "test against independent dense Jacobi reference\n";
    std::mt19937_64 rng(0xABCDEF0123456789ULL);
    std::uniform_real_distribution<double> diagonalDistribution(-8.0, 8.0);
    std::uniform_real_distribution<double> couplingDistribution(-2.0, 2.0);
    for (std::size_t trial = 0; trial < 8; ++trial) {
        const std::size_t n = 12 + trial * 5;
        std::vector<double> d(n), e(n - 1);
        for (double& value : d) value = diagonalDistribution(rng);
        for (double& value : e) value = couplingDistribution(rng);
        auto result = solveOrDie(d, e);
        validateMatrix(d, e, result, 2.0e-11, 2.0e-11);
        const std::vector<double> reference = denseJacobiEigenvalues(d, e);
        const double error = maxAbsEigenvalueError(reference, result.eigenvalues);
        std::cout << "  trial=" << trial << " n=" << n << " eigenvalueError=" << error << '\n';
        check(error < 1.0e-9, "eigenvalues agree with dense Jacobi reference");
    }
}

void testSingletonAndZeroMatrix() {
    std::cout << "test singleton and all-zero split matrix\n";
    std::vector<double> d{3.5};
    std::vector<double> e;
    auto result = solveOrDie(d, e);
    validateMatrix(d, e, result, 1e-14, 1e-14);
    check(std::abs(result.eigenvalues[0] - 3.5) < 1e-14, "singleton eigenvalue");
    check(std::abs(result.eigenvectors[0] - 1.0) < 1e-15, "singleton vector");

    const std::size_t n = 5;
    d.assign(n, 0.0);
    e.assign(n - 1, 0.0);
    result = solveOrDie(d, e);
    validateMatrix(d, e, result, 1e-14, 1e-14);
    for (std::size_t j = 0; j < n; ++j) {
        check(result.eigenvalues[j] == 0.0, "zero eigenvalue");
        for (std::size_t i = 0; i < n; ++i) {
            double expected = (i == j) ? 1.0 : 0.0;
            check(std::abs(result.eigenvectors[j * n + i] - expected) < 1e-15,
                  "all-zero matrix gives canonical orthonormal basis");
        }
    }
}

void testExactZeroSplits() {
    std::cout << "test exact zero off-diagonal splitting\n";
    std::vector<double> d{0.0, 0.0, 5.0, 2.0, 2.0, 2.0};
    std::vector<double> e{1.0, 0.0, 0.0, 3.0, 0.0};
    // Blocks: [0,1] with coupling 1 => {-1,1}; [2] => 5; [3,4] coupling 3,
    // diagonal 2 => {-1,5}; [5] => 2.  Sorted: -1,-1,1,2,5,5.
    auto result = solveOrDie(d, e);
    validateMatrix(d, e, result);
    std::vector<double> expected{-1.0, -1.0, 1.0, 2.0, 5.0, 5.0};
    double error = maxAbsEigenvalueError(expected, result.eigenvalues);
    std::cout << "  eigenvalue max error=" << error << '\n';
    check(error < 1e-12, "split block eigenvalues match analytic blocks");
}

void testConstantPathSpectrum() {
    std::cout << "test analytic constant-coupling path\n";
    const std::size_t n = 37;
    const double diagonalValue = -2.25;
    const double coupling = 1.75;
    std::vector<double> d(n, diagonalValue);
    std::vector<double> e(n - 1, coupling);
    auto result = solveOrDie(d, e);
    validateMatrix(d, e, result);

    std::vector<double> expected;
    expected.reserve(n);
    for (std::size_t j = 0; j < n; ++j) {
        const std::size_t k = n - j;  // ascending order starts at k=n
        expected.push_back(diagonalValue + 2.0 * coupling *
                           std::cos(static_cast<double>(k) * M_PI / (n + 1)));
    }
    double error = maxAbsEigenvalueError(expected, result.eigenvalues);
    std::cout << "  analytic eigenvalue max error=" << error << '\n';
    check(error < 1.0e-11, "constant path eigenvalues match closed form");
}

void testRandomMatrices() {
    std::cout << "test deterministic random tridiagonal matrices\n";
    std::mt19937_64 rng(0x123456789abcdef0ULL);
    std::uniform_real_distribution<double> diagonalDistribution(-20.0, 20.0);
    std::uniform_real_distribution<double> couplingDistribution(-3.0, 3.0);
    for (std::size_t trial = 0; trial < 20; ++trial) {
        const std::size_t n = 2 + trial * 7;
        std::vector<double> d(n), e(n - 1);
        for (double& value : d) value = diagonalDistribution(rng);
        for (double& value : e) value = couplingDistribution(rng);
        auto result = solveOrDie(d, e);
        validateMatrix(d, e, result, 2.0e-11, 2.0e-11);
    }
}

void testClusteredSpectrum() {
    std::cout << "test extremely clustered Wilkinson-like spectrum\n";
    const std::size_t n = 41;
    std::vector<double> d(n);
    std::vector<double> e(n - 1, 1.0);
    for (std::size_t i = 0; i < n; ++i) {
        d[i] = static_cast<double>(static_cast<int>(i) - static_cast<int>(n / 2));
    }
    auto result = solveOrDie(d, e);
    validateMatrix(d, e, result, 5.0e-12, 5.0e-12);
    std::cout << "  smallest gaps: ";
    double minimumGap = std::numeric_limits<double>::infinity();
    for (std::size_t i = 1; i < n; ++i) {
        minimumGap = std::min(minimumGap, result.eigenvalues[i] - result.eigenvalues[i - 1]);
    }
    std::cout << minimumGap << '\n';
    check(std::isfinite(minimumGap), "clustered solver returns finite sorted spectrum");
}

void testExtremeCouplingScale() {
    std::cout << "test 15-order coupling range and large scale\n";
    const std::size_t n = 30;
    std::vector<double> d(n);
    std::vector<double> e(n - 1);
    for (std::size_t i = 0; i < n; ++i) d[i] = 1.0e8 * std::sin(0.7 * static_cast<double>(i));
    for (std::size_t i = 0; i + 1 < n; ++i) {
        const double exponent = -12.0 + 15.0 * static_cast<double>(i) / (n - 2);
        e[i] = (i % 2 == 0 ? 1.0 : -1.0) * std::pow(10.0, exponent);
    }
    auto result = solveOrDie(d, e);
    validateMatrix(d, e, result, 5.0e-11, 5.0e-11);
}

void testSymmetricSpectrum() {
    std::cout << "test sign-symmetric path spectrum\n";
    const std::size_t n = 40;
    std::vector<double> d(n, 0.0);
    std::vector<double> e(n - 1, 1.0);
    auto result = solveOrDie(d, e);
    validateMatrix(d, e, result, 2.0e-12, 2.0e-12);
    for (std::size_t i = 0; i < n / 2; ++i) {
        const double pairedSum = result.eigenvalues[i] + result.eigenvalues[n - 1 - i];
        check(std::abs(pairedSum) < 1.0e-12, "symmetric eigenvalues occur in +/- pairs");
    }
}

void testHugeScaleAndCouplingRange() {
    std::cout << "test 1e120-scale matrix with 15-order coupling span\n";
    const std::size_t n = 24;
    std::vector<double> d(n);
    std::vector<double> e(n - 1);
    for (std::size_t i = 0; i < n; ++i) {
        d[i] = 1.0e120 * (0.75 + 0.1 * std::sin(0.31 * static_cast<double>(i)));
    }
    for (std::size_t i = 0; i + 1 < n; ++i) {
        const double exponent = 110.0 + 15.0 * static_cast<double>(i) / (n - 2);
        e[i] = (i % 2 == 0 ? 1.0 : -1.0) * std::pow(10.0, exponent);
    }
    auto result = solveOrDie(d, e);
    validateMatrix(d, e, result, 1.0e-10, 1.0e-10);
    check(std::isfinite(result.eigenvalues.front()) &&
          std::isfinite(result.eigenvalues.back()), "huge-scale eigenvalues remain finite");
}

void testSubOnePicometerSpacing() {
    std::cout << "test irreducible spectrum with 1e-12-scale spacing\n";
    const std::size_t n = 120;
    std::vector<double> d(n);
    std::vector<double> e(n - 1, 1.0e-14);
    for (std::size_t i = 0; i < n; ++i) {
        d[i] = 1.0 + static_cast<double>(i) * 1.0e-12;
    }
    auto result = solveOrDie(d, e);
    validateMatrix(d, e, result, 2.0e-12, 2.0e-12);

    double worstGap = std::numeric_limits<double>::infinity();
    for (std::size_t i = 1; i < n; ++i) {
        worstGap = std::min(worstGap, result.eigenvalues[i] - result.eigenvalues[i - 1]);
    }
    std::cout << "  minimum returned gap=" << worstGap << '\n';
    check(worstGap > 0.0, "close eigenvalues remain distinct and ascending");
}

void testRangeSemantics() {
    std::cout << "test closed interval selection and error codes\n";
    const std::size_t n = 25;
    std::vector<double> d(n);
    std::vector<double> e(n - 1, 0.75);
    for (std::size_t i = 0; i < n; ++i) d[i] = static_cast<double>(i) * 0.375;
    auto full = solveOrDie(d, e);

    const gsb::ClosedRange range{7, 12};
    gsb::EigenResult selected;
    gsb::ErrorCode code = gsb::solveTridiagonal(d.data(), e.data(), n, &range, selected);
    check(code == gsb::ErrorCode::Ok, "valid range succeeds");
    check(selected.count == 6, "range count is inclusive");
    validateMatrix(d, e, selected, 2.0e-12, 2.0e-12);
    for (std::size_t j = 0; j < 6; ++j) {
        const std::size_t fullColumn = 6 + j;  // one-based rank 7 -> zero index 6
        check(std::abs(selected.eigenvalues[j] - full.eigenvalues[fullColumn]) < 1e-14,
              "selected eigenvalue matches full spectrum rank");
        double dot = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            dot += selected.eigenvectors[j * n + i] * full.eigenvectors[fullColumn * n + i];
        }
        check(std::abs(std::abs(dot) - 1.0) < 1e-10, "selected vector matches full solver vector up to sign");
    }

    const gsb::ClosedRange invalidZero{0, 3};
    gsb::EigenResult bad;
    code = gsb::solveTridiagonal(d.data(), e.data(), n, &invalidZero, bad);
    check(code == gsb::ErrorCode::InvalidRange, "zero-based-looking interval rejected");

    const gsb::ClosedRange reversed{10, 4};
    code = gsb::solveTridiagonal(d.data(), e.data(), n, &reversed, bad);
    check(code == gsb::ErrorCode::InvalidRange, "reversed interval rejected");

    const gsb::ClosedRange outOfBounds{1, n + 1};
    code = gsb::solveTridiagonal(d.data(), e.data(), n, &outOfBounds, bad);
    check(code == gsb::ErrorCode::InvalidRange, "out-of-bounds interval rejected");

    code = gsb::solveTridiagonal(nullptr, e.data(), n, nullptr, bad);
    check(code == gsb::ErrorCode::InvalidArgument, "null diagonal rejected");

    std::vector<double> nonFinite = d;
    nonFinite[3] = std::numeric_limits<double>::infinity();
    code = gsb::solveTridiagonal(nonFinite.data(), e.data(), n, nullptr, bad);
    check(code == gsb::ErrorCode::NonFiniteInput, "infinite input rejected");
}

}  // namespace

int main() {
    testSingletonAndZeroMatrix();
    testExactZeroSplits();
    testConstantPathSpectrum();
    testRandomMatrices();
    testClusteredSpectrum();
    testExtremeCouplingScale();
    testSubOnePicometerSpacing();
    testSymmetricSpectrum();
    testHugeScaleAndCouplingRange();
    testJacobiDifferentialReference();
    testRangeSemantics();

    if (g_failures == 0) {
        std::cout << "ALL TESTS PASSED\n";
        return 0;
    }
    std::cerr << g_failures << " TEST CHECK(S) FAILED\n";
    return 1;
}
