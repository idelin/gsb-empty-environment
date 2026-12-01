#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace tspec_test {

// Lanczos approximation of ln(Gamma(z)), Numerical Recipes constants.
inline double logGamma(double z) {
    static const double coef[6] = {76.18009172947146,
                                   -86.50532032941677,
                                   24.01409824083091,
                                   -1.231739572450155,
                                   0.1208650973866179e-2,
                                   -0.5395239384953e-5};
    double x = z;
    double y = z;
    double tmp = z + 5.5;
    tmp -= (z + 0.5) * std::log(tmp);
    double ser = 1.000000000190015;
    for (double c : coef) {
        ++y;
        ser += c / y;
    }
    return -tmp + std::log(2.5066282746310005 * ser / x);
}

// Regularized lower incomplete gamma P(a, x) via series / continued fraction.
inline double gammaP(double a, double x) {
    if (x < 0.0 || a <= 0.0) {
        throw std::invalid_argument("gammaP requires x >= 0 and a > 0");
    }
    if (x == 0.0) {
        return 0.0;
    }
    if (x < a + 1.0) {
        double term = 1.0 / a;
        double sum = term;
        for (int n = 1; n < 200; ++n) {
            term *= x / (a + static_cast<double>(n));
            sum += term;
            if (std::abs(term) < std::abs(sum) * 1e-15) {
                break;
            }
        }
        return sum * std::exp(-x + a * std::log(x) - logGamma(a));
    }
    // Lentz's continued fraction for Q(a, x), then P = 1 - Q.
    const double fpmin = 1e-300;
    double b = x + 1.0 - a;
    double c = 1.0 / fpmin;
    double d = 1.0 / b;
    double h = d;
    for (int i = 1; i < 200; ++i) {
        const double an =
            -static_cast<double>(i) *
            (static_cast<double>(i) - a);
        b += 2.0;
        d = an * d + b;
        if (std::abs(d) < fpmin) {
            d = fpmin;
        }
        c = b + an / c;
        if (std::abs(c) < fpmin) {
            c = fpmin;
        }
        d = 1.0 / d;
        const double delta = d * c;
        h *= delta;
        if (std::abs(delta - 1.0) < 1e-15) {
            break;
        }
    }
    const double q =
        std::exp(-x + a * std::log(x) - logGamma(a)) * h;
    return 1.0 - q;
}

// Chi-square survival function P(chi2_df > statistic).
inline double chiSquareSurvival(double df, double statistic) {
    return 1.0 - gammaP(df / 2.0, statistic / 2.0);
}

struct GofResult {
    double statistic;
    double p_value;
    std::size_t bins;
    std::size_t samples;
};

// Pearson chi-square goodness of fit against expected cell probabilities.
// Cells with zero expected mass are ignored; every retained cell must have
// a sufficiently large expected count for the asymptotic test.
inline GofResult chiSquareGof(const std::vector<std::uint64_t>& observed,
                              const std::vector<double>& expectedProb,
                              std::uint64_t totalSamples,
                              double minExpected = 5.0) {
    if (observed.size() != expectedProb.size()) {
        throw std::invalid_argument("chiSquareGof size mismatch");
    }
    GofResult result;
    result.samples = totalSamples;
    double statistic = 0.0;
    std::size_t retained = 0;
    for (std::size_t i = 0; i < observed.size(); ++i) {
        const double expected =
            expectedProb[i] * static_cast<double>(totalSamples);
        if (expectedProb[i] <= 0.0) {
            if (observed[i] != 0) {
                throw std::runtime_error(
                    "observed mass in a zero-probability cell");
            }
            continue;
        }
        if (expected < minExpected) {
            throw std::runtime_error(
                "expected count below threshold; redesign the experiment");
        }
        const double diff =
            static_cast<double>(observed[i]) - expected;
        statistic += diff * diff / expected;
        ++retained;
    }
    if (retained < 2) {
        throw std::runtime_error("chiSquareGof needs at least two cells");
    }
    result.bins = retained;
    result.statistic = statistic;
    result.p_value =
        chiSquareSurvival(static_cast<double>(retained - 1), statistic);
    return result;
}

}  // namespace tspec_test
