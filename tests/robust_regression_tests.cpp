#include "robust_regression/robust_regression.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* expression, const char* file, int line,
           const std::string& note = {}) {
    if (condition) return;
    ++failures;
    std::fprintf(stderr, "FAIL %s:%d: %s", file, line, expression);
    if (!note.empty()) std::fprintf(stderr, " (%s)", note.c_str());
    std::fprintf(stderr, "\n");
}

#define CHECK(expr) check((expr), #expr, __FILE__, __LINE__)

double relative_error(double actual, double expected) {
    const double denominator =
        std::max({std::abs(expected), std::abs(actual), 1.0e-15});
    return std::abs(actual - expected) / denominator;
}

struct Rng {
    std::uint64_t state;

    explicit Rng(std::uint64_t seed = 0x123456789abcdefULL) : state(seed) {}

    std::uint64_t next_u64() {
        std::uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30U)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27U)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31U);
    }

    double uniform() {
        return static_cast<double>(next_u64() >> 11U) *
               0x1.0p-53;
    }

    double symmetric() { return 2.0 * uniform() - 1.0; }
};

struct Dataset {
    std::size_t d = 0;
    std::vector<std::vector<double>> x;
    std::vector<double> y;
    std::vector<double> weights;
};

Dataset make_dataset(std::size_t n, std::size_t d, Rng& rng,
                     const std::vector<double>& beta, double intercept,
                     double noise, double weight_jitter = 1.0) {
    Dataset data;
    data.d = d;
    data.x.resize(n, std::vector<double>(d));
    data.y.resize(n);
    data.weights.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < d; ++j) {
            data.x[i][j] = rng.symmetric();
        }
        double y = intercept;
        for (std::size_t j = 0; j < d; ++j) y += beta[j] * data.x[i][j];
        y += noise * rng.symmetric();
        data.y[i] = y;
        data.weights[i] = weight_jitter > 0.0
                              ? 1.0 + weight_jitter * rng.uniform()
                              : 1.0;
    }
    return data;
}

void add_dataset(robust_regression::RobustLinearRegression& model,
                 const Dataset& data) {
    for (std::size_t i = 0; i < data.y.size(); ++i) {
        model.add_sample(data.x[i], data.y[i], data.weights[i]);
    }
}

void test_affine_covariance() {
    Rng rng(11);
    const std::size_t d = 3;
    const std::size_t n = 5000;
    const std::vector<double> beta{2.25, -1.4, 0.62};
    Dataset data = make_dataset(n, d, rng, beta, 0.37, 0.01, 1.0);

    robust_regression::RobustLinearRegression base(d);
    add_dataset(base, data);
    const auto base_result = base.fit();
    CHECK(base_result.valid);
    CHECK(std::isfinite(base_result.residual_scale));
    CHECK(base_result.residual_scale > 0.0);

    const std::array<double, 3> factor{3.5, 0.25, 7.0};
    const std::array<double, 3> shift{220.0, -180.0, 330.0};
    const double y_factor = 5.5;
    const double y_shift = -440.0;

    Dataset transformed = data;
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < d; ++j) {
            transformed.x[i][j] = factor[j] * data.x[i][j] + shift[j];
        }
        transformed.y[i] = y_factor * data.y[i] + y_shift;
    }

    robust_regression::RobustLinearRegression scaled(d);
    add_dataset(scaled, transformed);
    const auto result = scaled.fit();
    CHECK(result.valid);
    CHECK(std::isfinite(result.residual_scale));

    for (std::size_t j = 0; j < d; ++j) {
        const double expected = y_factor * base_result.coefficients[j] / factor[j];
        const double err = relative_error(result.coefficients[j], expected);
        CHECK(err <= 1.0e-10);
    }
    double expected_intercept = y_factor * base_result.intercept + y_shift;
    for (std::size_t j = 0; j < d; ++j) {
        expected_intercept -= result.coefficients[j] * shift[j];
    }
    CHECK(relative_error(result.intercept, expected_intercept) <= 1.0e-10);
    CHECK(relative_error(result.residual_scale,
                         y_factor * base_result.residual_scale) <= 1.0e-10);
}

void test_translation_covariance() {
    Rng rng(12);
    const std::size_t d = 2;
    const std::size_t n = 3000;
    Dataset data = make_dataset(n, d, rng, {3.0, -0.5}, 1.25, 0.02, 1.0);

    robust_regression::RobustLinearRegression base(d);
    add_dataset(base, data);
    const auto base_result = base.fit();

    Dataset shifted = data;
    const std::array<double, 2> dx{1000000.0, -250000.0};
    const double dy = 999999.0;
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < d; ++j) shifted.x[i][j] += dx[j];
        shifted.y[i] += dy;
    }
    robust_regression::RobustLinearRegression moved(d);
    add_dataset(moved, shifted);
    const auto result = moved.fit();

    for (std::size_t j = 0; j < d; ++j) {
        CHECK(relative_error(result.coefficients[j],
                             base_result.coefficients[j]) <= 1.0e-10);
    }
    CHECK(relative_error(result.intercept, base_result.intercept + dy -
                                             result.coefficients[0] * dx[0] -
                                             result.coefficients[1] * dx[1]) <=
          1.0e-10);
    CHECK(relative_error(result.residual_scale,
                         base_result.residual_scale) <= 1.0e-10);
}

void test_response_outliers() {
    Rng rng(13);
    const std::size_t d = 3;
    const std::size_t n = 30000;
    const std::vector<double> beta{1.75, -0.9, 2.2};
    Dataset data = make_dataset(n, d, rng, beta, 0.42, 0.02, 1.0);
    for (std::size_t i = 0; i < n; ++i) {
        if (i % 5 < 2) {
            data.y[i] = (i % 2 ? 1.0 : -1.0) * (1.0e6 + 1.0e6 * rng.uniform());
        }
    }
    robust_regression::RobustLinearRegression model(d);
    add_dataset(model, data);
    const auto result = model.fit();
    CHECK(result.valid);
    CHECK(result.robust);
    CHECK(std::isfinite(result.residual_scale));
    for (std::size_t j = 0; j < d; ++j) {
        CHECK(std::abs(result.coefficients[j] - beta[j]) < 0.03);
    }
    CHECK(std::abs(result.intercept - 0.42) < 0.03);
}

void test_leverage_outliers() {
    Rng rng(14);
    const std::size_t d = 3;
    const std::size_t n = 30000;
    const std::vector<double> beta{1.1, 0.7, -1.35};
    Dataset data = make_dataset(n, d, rng, beta, -0.25, 0.02, 1.0);
    for (std::size_t i = 0; i < n; ++i) {
        if (i % 4 == 0) {
            const double magnitude =
                (i % 8 == 0 ? 1.0 : -1.0) *
                (1.0e4 + 1.0e4 * rng.uniform());
            data.x[i][0] = magnitude;
            data.x[i][1] = magnitude * rng.symmetric();
            data.y[i] = 1.0e6 * rng.symmetric();
        }
    }
    robust_regression::RobustLinearRegression model(d);
    add_dataset(model, data);
    const auto result = model.fit();
    CHECK(result.valid);
    CHECK(result.robust);
    CHECK(std::isfinite(result.residual_scale));
    for (std::size_t j = 0; j < d; ++j) {
        CHECK(std::abs(result.coefficients[j] - beta[j]) < 0.06);
    }
    CHECK(std::abs(result.intercept + 0.25) < 0.08);
}

void test_mixed_outliers() {
    Rng rng(15);
    const std::size_t d = 4;
    const std::size_t n = 40000;
    const std::vector<double> beta{0.8, -2.0, 1.3, 0.45};
    Dataset data = make_dataset(n, d, rng, beta, 0.6, 0.015, 1.0);
    for (std::size_t i = 0; i < n; ++i) {
        if (i % 5 == 0) {
            data.y[i] = (i % 2 ? 1.0 : -1.0) * 1.0e7;
        }
        if (i % 7 == 0) {
            data.x[i][0] = 1.0e5 * (i % 2 ? 1.0 : -1.0);
            data.x[i][1] = 1.0e5 * rng.symmetric();
            data.y[i] = 1.0e6 * rng.symmetric();
        }
    }
    robust_regression::RobustLinearRegression model(d);
    add_dataset(model, data);
    const auto result = model.fit();
    CHECK(result.valid);
    CHECK(result.robust);
    CHECK(std::isfinite(result.residual_scale));
    for (std::size_t j = 0; j < d; ++j) {
        CHECK(std::abs(result.coefficients[j] - beta[j]) < 0.08);
    }
    CHECK(std::abs(result.intercept - 0.6) < 0.1);
}

void test_zero_residual() {
    const std::size_t d = 2;
    const std::vector<double> beta{-3.25, 0.75};
    const double intercept = 4.0;
    robust_regression::RobustLinearRegression model(d);
    for (std::size_t i = 0; i < 1000; ++i) {
        const double x0 = static_cast<double>(i) / 1000.0 - 0.5;
        const double x1 = std::sin(static_cast<double>(i));
        const std::vector<double> x{x0, x1};
        const double y = intercept + beta[0] * x0 + beta[1] * x1;
        const double weight = (i % 4 == 0) ? 1.0e-9 : 1.0 + static_cast<double>(i % 7);
        model.add_sample(x, y, weight);
    }
    const auto result = model.fit();
    CHECK(result.valid);
    CHECK(std::isfinite(result.residual_scale));
    CHECK(result.residual_scale <= 1.0e-13);
    CHECK(result.perfect_fit);
    CHECK(std::abs(result.coefficients[0] - beta[0]) <= 1.0e-12);
    CHECK(std::abs(result.coefficients[1] - beta[1]) <= 1.0e-12);
    CHECK(std::abs(result.intercept - intercept) <= 1.0e-12);
    CHECK(std::isfinite(model.predict(std::vector<double>{0.2, -0.3})));
}

void test_weight_scaling() {
    Rng rng(16);
    const std::size_t d = 3;
    const std::size_t n = 12000;
    Dataset data = make_dataset(n, d, rng, {1.5, -0.4, 2.0}, 0.9, 0.02, 5.0);
    for (std::size_t i = 0; i < n; ++i) {
        if (i % 6 == 0) data.y[i] = (i % 2 ? 1.0 : -1.0) * 1.0e5;
    }

    const std::array<double, 3> factors{1.0e-9, 1.0, 1.0e9};
    std::array<robust_regression::RegressionResult, 3> results;
    for (std::size_t k = 0; k < factors.size(); ++k) {
        robust_regression::RobustLinearRegression model(d);
        for (std::size_t i = 0; i < n; ++i) {
            model.add_sample(data.x[i], data.y[i],
                             data.weights[i] * factors[k]);
        }
        results[k] = model.fit();
        CHECK(results[k].valid);
        CHECK(std::isfinite(results[k].residual_scale));
    }
    for (std::size_t k = 1; k < factors.size(); ++k) {
        for (std::size_t j = 0; j < d; ++j) {
            CHECK(relative_error(results[k].coefficients[j],
                                 results[0].coefficients[j]) <= 1.0e-10);
        }
        CHECK(relative_error(results[k].intercept, results[0].intercept) <=
              1.0e-10);
        CHECK(relative_error(results[k].residual_scale,
                             results[0].residual_scale) <= 1.0e-10);
    }
}

void test_zero_weight_stream() {
    robust_regression::RobustLinearRegression model(2);
    for (std::size_t i = 0; i < 100; ++i) {
        const std::vector<double> x{static_cast<double>(i), 1.0};
        model.add_sample(x, 3.0, 0.0);
    }
    const auto result = model.fit();
    CHECK(!result.valid);
    CHECK(std::isfinite(result.intercept));
    CHECK(std::isfinite(result.residual_scale));
    CHECK(std::isfinite(result.coefficients[0]));
    CHECK(std::isfinite(result.coefficients[1]));
}

void compare_results(const robust_regression::RegressionResult& a,
                     const robust_regression::RegressionResult& b,
                     double tolerance) {
    CHECK(a.valid == b.valid);
    CHECK(std::isfinite(a.residual_scale));
    CHECK(std::isfinite(b.residual_scale));
    CHECK(a.coefficients.size() == b.coefficients.size());
    for (std::size_t j = 0; j < a.coefficients.size(); ++j) {
        CHECK(relative_error(a.coefficients[j], b.coefficients[j]) <= tolerance);
    }
    CHECK(relative_error(a.intercept, b.intercept) <= tolerance);
    CHECK(relative_error(a.residual_scale, b.residual_scale) <= tolerance);
}

void test_merge() {
    Rng rng(17);
    const std::size_t d = 3;
    const std::size_t n = 80000;
    Dataset data = make_dataset(n, d, rng, {2.0, -1.0, 0.5}, 0.2, 0.02, 1.0);
    for (std::size_t i = 0; i < n; ++i) {
        if (i % 6 == 0) data.y[i] = 1.0e6 * (i % 2 ? 1.0 : -1.0);
        if (i % 9 == 0) {
            data.x[i][0] = 1.0e4 * (i % 2 ? 1.0 : -1.0);
            data.x[i][1] = 1.0e4;
            data.y[i] = 1.0e5 * (i % 3);
        }
    }

    robust_regression::RobustLinearRegression single(d);
    add_dataset(single, data);
    const auto whole = single.fit();

    const std::size_t split = n / 2;
    robust_regression::RobustLinearRegression left(d);
    robust_regression::RobustLinearRegression right(d);
    for (std::size_t i = 0; i < split; ++i) {
        left.add_sample(data.x[i], data.y[i], data.weights[i]);
    }
    for (std::size_t i = split; i < n; ++i) {
        right.add_sample(data.x[i], data.y[i], data.weights[i]);
    }
    CHECK(left.merge(right));
    const auto merged = left.fit();
    compare_results(whole, merged, 1.0e-9);
}

void test_merge_clean_large() {
    Rng rng(18);
    const std::size_t d = 3;
    const std::size_t n = 300000;
    Dataset data = make_dataset(n, d, rng, {2.0, -1.0, 0.5}, 0.2, 0.02, 1.0);
    robust_regression::RobustLinearRegression single(d);
    add_dataset(single, data);
    const auto whole = single.fit();

    robust_regression::RobustLinearRegression left(d);
    robust_regression::RobustLinearRegression right(d);
    for (std::size_t i = 0; i < n / 2; ++i) {
        left.add_sample(data.x[i], data.y[i], data.weights[i]);
    }
    for (std::size_t i = n / 2; i < n; ++i) {
        right.add_sample(data.x[i], data.y[i], data.weights[i]);
    }
    CHECK(left.merge(right));
    compare_results(whole, left.fit(), 1.0e-9);
}

void test_dimension_16_and_memory() {
    Rng rng(19);
    const std::size_t d = 16;
    const std::size_t n = 20000;
    std::vector<double> beta(d);
    for (std::size_t j = 0; j < d; ++j) {
        beta[j] = 0.5 + 0.03 * static_cast<double>(j);
    }
    Dataset data = make_dataset(n, d, rng, beta, -0.7, 0.01, 1.0);
    robust_regression::RobustLinearRegression model(d);
    CHECK(model.memory_bytes() < 12ULL * 1024ULL * 1024ULL);
    add_dataset(model, data);
    CHECK(model.memory_bytes() < 12ULL * 1024ULL * 1024ULL);
    const auto result = model.fit();
    CHECK(result.valid);
    CHECK(result.coefficients.size() == d);
    for (double v : result.coefficients) CHECK(std::isfinite(v));
    CHECK(std::isfinite(result.intercept));
    CHECK(std::isfinite(result.residual_scale));
}

void test_nonfinite_and_extreme_stress() {
    Rng rng(20);
    const std::size_t d = 16;
    robust_regression::RobustLinearRegression model(d);
    for (std::size_t i = 0; i < 50000; ++i) {
        std::vector<double> x(d);
        for (std::size_t j = 0; j < d; ++j) x[j] = rng.symmetric();
        double y = 0.0;
        for (std::size_t j = 0; j < d; ++j) {
            y += (0.1 + 0.01 * static_cast<double>(j)) * x[j];
        }
        double w = 1.0;
        if (i % 1000 == 0) x[0] = std::numeric_limits<double>::quiet_NaN();
        if (i % 1001 == 0) y = std::numeric_limits<double>::infinity();
        if (i % 1002 == 0) w = -1.0;
        if (i % 5000 == 0) {
            x[1] = std::numeric_limits<double>::max() / 4.0;
            y = std::numeric_limits<double>::max() / 8.0;
        }
        model.add_sample(x, y, w);
        CHECK(std::isfinite(model.predict(x)));
    }
    const auto result = model.fit();
    CHECK(result.valid);
    for (double v : result.coefficients) CHECK(std::isfinite(v));
    CHECK(std::isfinite(result.intercept));
    CHECK(std::isfinite(result.residual_scale));
    CHECK(model.memory_bytes() < 12ULL * 1024ULL * 1024ULL);
}

void test_query_aliases() {
    robust_regression::StreamingRobustRegression model(1);
    double x = 2.0;
    model.add_sample(&x, 1, 4.0, 2.0);
    const auto result = model.result();
    CHECK(result.get_slope() == result.slopes[0]);
    CHECK(result.get_intercept() == result.intercept);
    CHECK(result.get_residual_scale() == result.residual_scale);
}

}  // namespace

int main(int argc, char** argv) {
    const bool stress = argc > 1 && std::string(argv[1]) == "--stress";
    test_affine_covariance();
    test_translation_covariance();
    test_zero_residual();
    test_zero_weight_stream();
    test_weight_scaling();
    test_dimension_16_and_memory();
    test_query_aliases();
    test_response_outliers();
    test_leverage_outliers();
    test_mixed_outliers();
    test_merge();
    test_merge_clean_large();
    test_nonfinite_and_extreme_stress();
    if (stress) {
        Rng rng(21);
        const std::size_t d = 16;
        robust_regression::RobustLinearRegression model(d);
        for (std::size_t i = 0; i < 1000000; ++i) {
            std::vector<double> x(d);
            for (std::size_t j = 0; j < d; ++j) x[j] = rng.symmetric();
            double y = 0.0;
            for (std::size_t j = 0; j < d; ++j) {
                y += (0.05 + 0.005 * static_cast<double>(j)) * x[j];
            }
            model.add_sample(x, y);
        }
        const auto result = model.fit();
        CHECK(result.valid);
        CHECK(model.memory_bytes() < 12ULL * 1024ULL * 1024ULL);
        for (double v : result.coefficients) CHECK(std::isfinite(v));
    }
    if (failures != 0) {
        std::fprintf(stderr, "%d test assertion(s) failed\n", failures);
        return 1;
    }
    std::printf("all tests passed\n");
    return 0;
}
