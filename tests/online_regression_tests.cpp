#include "online_regression.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <limits>
#include <numeric>
#include <random>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string& label) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << label << '\n';
    }
}

bool close_abs(double actual, double expected, double tolerance) {
    return std::isfinite(actual) &&
           std::abs(actual - expected) <= tolerance;
}

bool close_rel(double actual, double expected, double tolerance) {
    const double scale =
        std::max(1.0, std::max(std::abs(actual), std::abs(expected)));
    return std::isfinite(actual) &&
           std::abs(actual - expected) <= tolerance * scale;
}

struct Data {
    std::size_t rows = 0;
    std::size_t columns = 0;
    std::vector<double> x;
    std::vector<double> y;
    std::vector<double> w;
};

Data synthetic_data(std::size_t rows, std::size_t columns,
                    std::uint64_t seed = 17) {
    Data data;
    data.rows = rows;
    data.columns = columns;
    data.x.resize(rows * columns);
    data.y.resize(rows);
    data.w.assign(rows, 1.0);

    std::mt19937_64 generator(seed);
    std::uniform_real_distribution<double> noise(-0.08, 0.08);
    std::normal_distribution<double> feature(0.0, 1.0);
    std::vector<double> beta(columns);
    for (std::size_t j = 0; j < columns; ++j) {
        beta[j] = 0.8 + 0.37 * static_cast<double>(j);
    }
    for (std::size_t i = 0; i < rows; ++i) {
        double target = 1.7;
        for (std::size_t j = 0; j < columns; ++j) {
            const double value = feature(generator);
            data.x[i * columns + j] = value;
            target += beta[j] * value;
        }
        data.y[i] = target + noise(generator);
    }
    return data;
}

online_regression::FitResult fit_data(
    const Data& data,
    online_regression::SolverOptions options =
        online_regression::SolverOptions()) {
    online_regression::RegressionStats stats(data.columns, options);
    for (std::size_t i = 0; i < data.rows; ++i) {
        stats.update(data.x.data() + i * data.columns,
                     data.y[i], data.w[i]);
    }
    return stats.fit();
}

void check_standard_errors() {
    const std::size_t n = 24;
    std::vector<double> x(n);
    std::vector<double> y(n);
    for (std::size_t i = 0; i < n; ++i) {
        x[i] = 0.25 * static_cast<double>(i);
        y[i] = 2.0 + 3.0 * x[i] +
               0.1 * std::sin(static_cast<double>(i) * 1.7);
    }

    online_regression::RegressionStats stats(1);
    stats.update_batch(x.data(), y.data(), n);
    const auto result = stats.fit();

    double mean_x = 0.0;
    double mean_y = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        mean_x += x[i];
        mean_y += y[i];
    }
    mean_x /= static_cast<double>(n);
    mean_y /= static_cast<double>(n);
    double sxx = 0.0;
    double sxy = 0.0;
    double syy = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double dx = x[i] - mean_x;
        const double dy = y[i] - mean_y;
        sxx += dx * dx;
        sxy += dx * dy;
        syy += dy * dy;
    }
    const double expected_beta = sxy / sxx;
    const double expected_intercept = mean_y - expected_beta * mean_x;
    const double expected_rss = syy - expected_beta * sxy;
    const double sigma2 = expected_rss / static_cast<double>(n - 2);

    check(close_rel(result.coefficients[0], expected_beta, 1.0e-12),
          "ordinary slope");
    check(close_abs(result.intercept, expected_intercept, 1.0e-12),
          "ordinary intercept");
    check(close_rel(result.rss, expected_rss, 1.0e-11),
          "ordinary RSS");
    check(close_rel(result.residual_variance, sigma2, 1.0e-11),
          "ordinary residual variance");
    check(close_rel(result.coefficient_standard_errors[0],
                    std::sqrt(sigma2 / sxx), 1.0e-11),
          "ordinary slope standard error");
    check(close_rel(result.intercept_standard_error,
                    std::sqrt(sigma2 *
                              (1.0 / static_cast<double>(n) +
                               mean_x * mean_x / sxx)),
                    1.0e-11),
          "ordinary intercept standard error");
}

void check_translation_invariance() {
    const Data data = synthetic_data(48, 3, 101);
    const auto base = fit_data(data);

    Data shifted = data;
    const double shift0 = 1.0e9;
    const double shift1 = -2.0e9;
    const double shift_y = 3.0e9;
    for (std::size_t i = 0; i < shifted.rows; ++i) {
        shifted.x[i * shifted.columns] += shift0;
        shifted.x[i * shifted.columns + 2] += shift1;
        shifted.y[i] += shift_y;
    }
    const auto translated = fit_data(shifted);

    check(close_abs(translated.coefficients[0],
                    base.coefficients[0], 1.0e-7),
          "translation leaves slope 0 unchanged");
    check(close_abs(translated.coefficients[1],
                    base.coefficients[1], 1.0e-7),
          "translation leaves slope 1 unchanged");
    check(close_abs(translated.coefficients[2],
                    base.coefficients[2], 1.0e-7),
          "translation leaves slope 2 unchanged");
    const double expected_intercept =
        base.intercept - base.coefficients[0] * shift0 -
        base.coefficients[2] * shift1 + shift_y;
    check(close_rel(translated.intercept, expected_intercept, 2.0e-8),
          "translation compensates intercept");
    check(close_rel(translated.rss, base.rss, 2.0e-6),
          "translation leaves RSS unchanged");
    check(close_rel(translated.residual_variance,
                    base.residual_variance, 2.0e-6),
          "translation leaves residual variance unchanged");
    check(translated.rss >= 0.0, "translated RSS is non-negative");
}

void check_scaling_invariance() {
    const Data data = synthetic_data(40, 3, 202);
    const auto base = fit_data(data);

    Data scaled_y = data;
    const double y_scale = 1.0e6;
    for (double& value : scaled_y.y) {
        value *= y_scale;
    }
    const auto response_scaled = fit_data(scaled_y);

    for (std::size_t j = 0; j < data.columns; ++j) {
        check(close_rel(response_scaled.coefficients[j],
                        base.coefficients[j] * y_scale, 1.0e-11),
              "response scale scales coefficients");
        check(close_rel(response_scaled.coefficient_standard_errors[j],
                        base.coefficient_standard_errors[j] * y_scale,
                        1.0e-11),
              "response scale scales standard errors");
    }
    check(close_rel(response_scaled.intercept,
                    base.intercept * y_scale, 1.0e-11),
          "response scale scales intercept");
    check(close_rel(response_scaled.rss,
                    base.rss * y_scale * y_scale, 1.0e-11),
          "response scale scales RSS quadratically");
    check(close_rel(response_scaled.residual_variance,
                    base.residual_variance * y_scale * y_scale,
                    1.0e-11),
          "response scale scales residual variance");

    Data scaled_x = data;
    const double x_scale = 3.75e5;
    for (std::size_t i = 0; i < scaled_x.rows; ++i) {
        scaled_x.x[i * scaled_x.columns] *= x_scale;
    }
    const auto feature_scaled = fit_data(scaled_x);
    check(close_rel(feature_scaled.coefficients[0],
                    base.coefficients[0] / x_scale, 1.0e-11),
          "feature scale inversely scales coefficient");
    check(close_rel(feature_scaled.coefficients[1],
                    base.coefficients[1], 1.0e-11),
          "feature scale leaves other coefficient unchanged");
    check(close_rel(feature_scaled.coefficient_standard_errors[0],
                    base.coefficient_standard_errors[0] / x_scale,
                    1.0e-11),
          "feature scale inversely scales standard error");
    check(close_abs(feature_scaled.intercept,
                    base.intercept, 1.0e-9),
          "feature scale leaves intercept unchanged");
    check(close_rel(feature_scaled.rss, base.rss, 1.0e-11),
          "feature scale leaves RSS unchanged");
    check(close_rel(feature_scaled.residual_variance,
                    base.residual_variance, 1.0e-11),
          "feature scale leaves residual variance unchanged");
}

void check_order_and_tree_merges() {
    Data data = synthetic_data(53, 4, 303);
    std::mt19937_64 weight_generator(707);
    std::uniform_real_distribution<double> weight_distribution(0.15, 6.0);
    for (double& weight : data.w) {
        weight = weight_distribution(weight_generator);
    }
    const auto full = fit_data(data);

    std::mt19937_64 generator(404);
    std::vector<std::size_t> order(data.rows);
    std::iota(order.begin(), order.end(), 0);
    std::shuffle(order.begin(), order.end(), generator);
    online_regression::RegressionStats shuffled(data.columns);
    for (const std::size_t row : order) {
        shuffled.update(data.x.data() + row * data.columns,
                        data.y[row], data.w[row]);
    }
    const auto shuffled_fit = shuffled.fit();
    for (std::size_t j = 0; j < data.columns; ++j) {
        check(close_rel(shuffled_fit.coefficients[j],
                        full.coefficients[j], 2.0e-10),
              "shuffle leaves coefficient unchanged");
    }
    check(close_rel(shuffled_fit.rss, full.rss, 2.0e-10),
          "shuffle leaves RSS unchanged");

    const std::size_t shard_count = 17;
    std::vector<online_regression::RegressionStats> shards;
    shards.reserve(shard_count);
    for (std::size_t s = 0; s < shard_count; ++s) {
        shards.emplace_back(data.columns);
    }
    for (std::size_t i = 0; i < data.rows; ++i) {
        const std::size_t shard =
            (i * 13 + 7) % shard_count;
        shards[shard].update(data.x.data() + i * data.columns,
                             data.y[i], data.w[i]);
    }

    while (shards.size() > 1) {
        std::vector<online_regression::RegressionStats> next;
        next.reserve((shards.size() + 1) / 2);
        for (std::size_t i = 0; i < shards.size(); i += 2) {
            if (i + 1 < shards.size()) {
                online_regression::RegressionStats merged(
                    data.columns);
                merged.merge(shards[i]);
                merged.merge(shards[i + 1]);
                next.push_back(std::move(merged));
            } else {
                next.push_back(std::move(shards[i]));
            }
        }
        shards.swap(next);
    }
    const auto tree_fit = shards.front().fit();
    for (std::size_t j = 0; j < data.columns; ++j) {
        check(close_rel(tree_fit.coefficients[j],
                        full.coefficients[j], 2.0e-10),
              "tree merge leaves coefficient unchanged");
    }
    check(close_rel(tree_fit.rss, full.rss, 2.0e-10),
          "tree merge leaves RSS unchanged");
    check(tree_fit.rss >= 0.0, "tree merge RSS is non-negative");

    online_regression::RegressionStats batch(data.columns);
    check(batch.update_batch(data.x.data(), data.y.data(), data.rows,
                             data.w.data()),
          "micro-batch update succeeds");
    check(close_rel(batch.fit().rss, full.rss, 2.0e-10),
          "micro-batch RSS matches single updates");
}

void check_weighted_reference() {
    Data data = synthetic_data(19, 2, 505);
    std::mt19937_64 generator(606);
    std::uniform_real_distribution<double> weight(0.2, 3.0);
    for (double& value : data.w) {
        value = weight(generator);
    }
    const auto result = fit_data(data);

    double total = 0.0;
    double mean_x0 = 0.0;
    double mean_x1 = 0.0;
    double mean_y = 0.0;
    for (std::size_t i = 0; i < data.rows; ++i) {
        total += data.w[i];
        mean_x0 += data.w[i] * data.x[i * 2];
        mean_x1 += data.w[i] * data.x[i * 2 + 1];
        mean_y += data.w[i] * data.y[i];
    }
    mean_x0 /= total;
    mean_x1 /= total;
    mean_y /= total;
    double a00 = 0.0;
    double a01 = 0.0;
    double a11 = 0.0;
    double b0 = 0.0;
    double b1 = 0.0;
    double syy = 0.0;
    for (std::size_t i = 0; i < data.rows; ++i) {
        const double dx0 = data.x[i * 2] - mean_x0;
        const double dx1 = data.x[i * 2 + 1] - mean_x1;
        const double dy = data.y[i] - mean_y;
        a00 += data.w[i] * dx0 * dx0;
        a01 += data.w[i] * dx0 * dx1;
        a11 += data.w[i] * dx1 * dx1;
        b0 += data.w[i] * dx0 * dy;
        b1 += data.w[i] * dx1 * dy;
        syy += data.w[i] * dy * dy;
    }
    const double determinant = a00 * a11 - a01 * a01;
    const double expected0 = (b0 * a11 - b1 * a01) / determinant;
    const double expected1 = (b1 * a00 - b0 * a01) / determinant;
    const double expected_intercept =
        mean_y - expected0 * mean_x0 - expected1 * mean_x1;
    const double expected_rss =
        syy - expected0 * b0 - expected1 * b1;
    const double expected_sigma2 =
        expected_rss / static_cast<double>(data.rows - 3);
    const double expected_var0 =
        expected_sigma2 * a11 / determinant;
    const double expected_var1 =
        expected_sigma2 * a00 / determinant;

    check(close_rel(result.coefficients[0], expected0, 1.0e-10),
          "weighted slope 0");
    check(close_rel(result.coefficients[1], expected1, 1.0e-10),
          "weighted slope 1");
    check(close_rel(result.intercept, expected_intercept, 1.0e-10),
          "weighted intercept");
    check(close_rel(result.rss, expected_rss, 1.0e-10),
          "weighted RSS");
    check(close_rel(result.residual_variance, expected_sigma2,
                    1.0e-10),
          "weighted residual variance");
    check(close_rel(result.coefficient_standard_errors[0],
                    std::sqrt(expected_var0), 2.0e-9),
          "weighted slope standard error 0");
    check(close_rel(result.coefficient_standard_errors[1],
                    std::sqrt(expected_var1), 2.0e-9),
          "weighted slope standard error 1");
}

void check_rank_deficient_minimum_norm() {
    const std::size_t rows = 12;
    const std::size_t columns = 3;
    std::vector<double> x(rows * columns);
    std::vector<double> y(rows);
    std::mt19937_64 generator(707);
    std::normal_distribution<double> normal(0.0, 1.0);
    for (std::size_t i = 0; i < rows; ++i) {
        const double value = normal(generator);
        x[i * columns] = value;
        x[i * columns + 1] = 2.0 * value;
        x[i * columns + 2] = normal(generator);
        y[i] = 6.0 * value +
               0.75 * x[i * columns + 2];
    }

    online_regression::RegressionStats stats(columns);
    stats.update_batch(x.data(), y.data(), rows);
    const auto result = stats.fit();
    check(result.status ==
              online_regression::FitStatus::RankDeficient,
          "rank deficiency status");
    check(result.minimum_norm, "rank deficiency uses minimum norm");
    check(result.rank_deficient, "rank deficiency flag");
    check(close_rel(result.coefficients[0], 1.2, 1.0e-11),
          "minimum-norm duplicate coefficient 0");
    check(close_rel(result.coefficients[1], 2.4, 1.0e-11),
          "minimum-norm duplicate coefficient 1");
    check(close_rel(result.coefficients[2], 0.75, 1.0e-11),
          "minimum-norm independent coefficient");
    check(result.rss >= 0.0 &&
              result.rss <= 1.0e-12,
          "rank deficient exact-fit RSS");
}

void check_underdetermined() {
    const std::size_t rows = 3;
    const std::size_t columns = 6;
    std::vector<double> x(rows * columns);
    std::vector<double> y(rows);
    for (std::size_t i = 0; i < rows; ++i) {
        y[i] = static_cast<double>(i);
        for (std::size_t j = 0; j < columns; ++j) {
            x[i * columns + j] =
                static_cast<double>((i + 1) * (j + 2)) * 0.1;
        }
    }
    online_regression::RegressionStats stats(columns);
    stats.update_batch(x.data(), y.data(), rows);
    const auto result = stats.fit();
    check(result.status ==
              online_regression::FitStatus::InsufficientSamples,
          "underdetermined status");
    check(result.solved, "underdetermined system still solves");
    check(result.minimum_norm, "underdetermined uses minimum norm");
    check(result.underdetermined, "underdetermined flag");
    check(result.rss >= 0.0, "underdetermined RSS non-negative");
    for (double value : result.coefficients) {
        check(std::isfinite(value), "underdetermined coefficient finite");
    }
}

void check_near_collinear() {
    const std::size_t rows = 64;
    const std::size_t columns = 2;
    const double delta = 5.0e-4;
    std::vector<double> x(rows * columns);
    std::vector<double> y(rows);
    const double pi = 3.14159265358979323846;
    for (std::size_t i = 0; i < rows; ++i) {
        const double u =
            std::sqrt(2.0 / static_cast<double>(rows)) *
            std::cos(2.0 * pi * static_cast<double>(i) /
                     static_cast<double>(rows));
        const double v =
            std::sqrt(2.0 / static_cast<double>(rows)) *
            std::sin(2.0 * pi * static_cast<double>(i) /
                     static_cast<double>(rows));
        x[i * columns] = u;
        x[i * columns + 1] = u + delta * v;
        y[i] = 5.0 * u + 3.0 * delta * v;
    }

    online_regression::RegressionStats stats(columns);
    stats.update_batch(x.data(), y.data(), rows);
    const auto result = stats.fit();
    check(result.status ==
              online_regression::FitStatus::IllConditioned,
          "near-collinear status");
    check(result.ill_conditioned, "near-collinear flag");
    check(result.condition_number > 5.0e6,
          "near-collinear condition number");
    check(close_rel(result.coefficients[0], 2.0, 2.0e-7),
          "near-collinear coefficient 0");
    check(close_rel(result.coefficients[1], 3.0, 2.0e-7),
          "near-collinear coefficient 1");
    check(close_abs(result.intercept, 0.0, 1.0e-9),
          "near-collinear intercept");
    check(result.rss >= 0.0 &&
              result.rss <= 1.0e-12,
          "near-collinear RSS");
}

void check_empty_and_invalid() {
    online_regression::RegressionStats empty(3);
    const auto empty_fit = empty.fit();
    check(empty_fit.status == online_regression::FitStatus::NoData,
          "empty state status");
    check(!empty_fit.solved, "empty state not solved");
    check(empty_fit.rss == 0.0, "empty state RSS");

    online_regression::RegressionStats invalid(2);
    check(!invalid.update(std::vector<double>{1.0},
                          2.0, 1.0),
          "dimension mismatch rejected");
    check(invalid.last_update_error() ==
              online_regression::UpdateError::DimensionMismatch,
          "dimension mismatch error");
    check(!invalid.update(std::vector<double>{1.0, 2.0},
                          std::numeric_limits<double>::infinity(), 1.0),
          "non-finite target rejected");
    check(!invalid.update(std::vector<double>{1.0, 2.0}, 2.0, -1.0),
          "negative weight rejected");
    check(invalid.total_weight() == 0.0,
          "rejected updates leave state unchanged");
}

void check_intercept_only_and_dof_modes() {
    std::vector<double> y = {1.0, 2.0, 3.0, 4.0, 5.0};
    online_regression::RegressionStats only_intercept(0);
    only_intercept.update_batch(nullptr, y.data(), y.size());
    const auto fit = only_intercept.fit();
    check(fit.status == online_regression::FitStatus::Ok,
          "intercept-only status");
    check(close_abs(fit.intercept, 3.0, 1.0e-12),
          "intercept-only mean");
    check(close_abs(fit.rss, 10.0, 1.0e-12),
          "intercept-only RSS");
    check(close_abs(fit.residual_variance, 2.5, 1.0e-12),
          "intercept-only residual variance");
    check(close_abs(fit.intercept_standard_error,
                    std::sqrt(0.5), 1.0e-12),
          "intercept-only standard error");

    online_regression::RegressionStats weighted(0);
    std::vector<double> weights = {1.0, 2.0, 3.0};
    std::vector<double> weighted_y = {1.0, 2.0, 6.0};
    weighted.update_batch(nullptr, weighted_y.data(),
                          weighted_y.size(), weights.data());
    const auto weighted_fit = weighted.fit();
    const double expected_mean = (1.0 + 4.0 + 18.0) / 6.0;
    double expected_rss = 0.0;
    for (std::size_t i = 0; i < weighted_y.size(); ++i) {
        const double residual = weighted_y[i] - expected_mean;
        expected_rss += weights[i] * residual * residual;
    }
    online_regression::SolverOptions options;
    options.degrees_of_freedom =
        online_regression::DegreesOfFreedomMode::EffectiveWeight;
    online_regression::RegressionStats effective(0, options);
    effective.update_batch(nullptr, weighted_y.data(),
                           weighted_y.size(), weights.data());
    const auto effective_fit = effective.fit();
    check(close_abs(effective_fit.intercept, expected_mean, 1.0e-13),
          "effective-weight weighted mean");
    check(close_rel(effective_fit.rss, expected_rss, 1.0e-13),
          "effective-weight RSS");
    check(close_abs(effective_fit.degrees_of_freedom, 5.0, 1.0e-13),
          "effective-weight degrees of freedom");

    online_regression::RegressionStats self(2);
    for (int i = 0; i < 8; ++i) {
        const double x[2] = {static_cast<double>(i),
                             static_cast<double>(i % 3)};
        self.update(x, 1.0 + 2.0 * x[0] + 0.5 * x[1], 1.0);
    }
    const auto before = self.fit();
    check(self.merge(self), "self merge succeeds");
    const auto after = self.fit();
    check(close_abs(self.total_weight(), 16.0, 1.0e-12),
          "self merge doubles weight");
    check(close_rel(after.coefficients[0], before.coefficients[0],
                    1.0e-12),
          "self merge preserves slope");
    check(close_rel(after.rss, before.rss, 1.0e-12),
          "self merge preserves RSS");
}

void check_large_stream_update_time() {
    const std::size_t rows = 100000;
    const std::size_t columns = 16;
    const auto data = synthetic_data(rows, columns, 808);

    online_regression::RegressionStats stats(columns);
    const auto started = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < rows; ++i) {
        stats.update(data.x.data() + i * columns,
                     data.y[i], 1.0);
    }
    const auto finished = std::chrono::steady_clock::now();
    const double elapsed_ms =
        std::chrono::duration<double, std::milli>(
            finished - started)
            .count();
    std::cout << "100k x " << columns
              << " updates: " << std::fixed
              << std::setprecision(2) << elapsed_ms << " ms\n";
    check(elapsed_ms < 500.0,
          "100k high-dimensional updates complete in bounded time");
    check(stats.total_weight() == static_cast<double>(rows),
          "large stream total weight");
}

void check_long_stream_offset_equivalence() {
    const std::size_t rows = 50000;
    const std::size_t columns = 2;
    online_regression::RegressionStats plain(columns);
    online_regression::RegressionStats shifted(columns);
    for (std::size_t i = 0; i < rows; ++i) {
        const double x0 = 0.25 * static_cast<double>(i) - 6000.0;
        const double x1 = 0.125 * static_cast<double>(i) + 3000.0;
        const double y = 4.0 + 2.0 * x0 - 0.75 * x1 +
                         static_cast<double>(
                             static_cast<std::ptrdiff_t>(i % 2) * 2 - 1);
        const double row_plain[2] = {x0, x1};
        const double row_shifted[2] = {x0 + 1.0e9, x1 - 2.0e9};
        plain.update(row_plain, y, 1.0);
        shifted.update(row_shifted, y + 3.0e9, 1.0);
    }
    const auto plain_fit = plain.fit();
    const auto shifted_fit = shifted.fit();
    check(close_abs(shifted_fit.coefficients[0],
                    plain_fit.coefficients[0], 1.0e-11),
          "long stream offset slope 0 invariant");
    check(close_abs(shifted_fit.coefficients[1],
                    plain_fit.coefficients[1], 1.0e-11),
          "long stream offset slope 1 invariant");
    check(close_rel(shifted_fit.rss, plain_fit.rss, 1.0e-11),
          "long stream offset RSS invariant");
}

void check_compensated_offset_nonnegative_rss() {
    std::vector<double> x = {1.0e9, 1.0e9 + 1.0, 1.0e9 + 2.0,
                             1.0e9 + 3.0, 1.0e9 + 4.0};
    std::vector<double> y = {1.0e9, 1.0e9 + 1.0, 1.0e9 + 2.0,
                             1.0e9 + 3.0, 1.0e9 + 4.0};
    online_regression::RegressionStats stats(1);
    stats.update_batch(x.data(), y.data(), x.size());
    const auto result = stats.fit();
    check(result.rss >= 0.0, "offset exact-fit RSS non-negative");
    check(result.rss <= 1.0e-6, "offset exact-fit RSS nearly zero");
    check(close_rel(result.coefficients[0], 1.0, 1.0e-12),
          "offset exact-fit slope");
    check(close_rel(result.intercept, 0.0, 1.0e-6),
          "offset exact-fit intercept");

    online_regression::RegressionStats exact(1);
    for (int i = 0; i < 100; ++i) {
        const double x_unshifted = static_cast<double>(i);
        const double y_unshifted = 2.0 + 3.0 * x_unshifted;
        const double x_shifted = x_unshifted + 1.0e9;
        const double y_shifted = y_unshifted + 3.0e9;
        exact.update(&x_shifted, y_shifted, 1.0);
    }
    const auto exact_fit = exact.fit();
    check(close_abs(exact_fit.coefficients[0], 3.0, 1.0e-12),
          "exact-offset slope invariant");
    check(close_abs(exact_fit.intercept, 2.0, 1.0e-9),
          "exact-offset intercept compensation");
    check(exact_fit.rss <= 1.0e-12,
          "exact-offset RSS non-negative and near zero");
}

} // namespace

int main() {
    check_standard_errors();
    check_translation_invariance();
    check_scaling_invariance();
    check_order_and_tree_merges();
    check_weighted_reference();
    check_rank_deficient_minimum_norm();
    check_underdetermined();
    check_near_collinear();
    check_empty_and_invalid();
    check_intercept_only_and_dof_modes();
    check_compensated_offset_nonnegative_rss();
    check_long_stream_offset_equivalence();
    check_large_stream_update_time();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "all online regression tests passed\n";
    return 0;
}
