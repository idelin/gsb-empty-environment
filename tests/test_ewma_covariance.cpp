#include <ewma_covariance.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <iomanip>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(condition)                                                                       \
    do {                                                                                       \
        if (!(condition)) {                                                                    \
            std::cerr << "CHECK failed: " << #condition << " at " << __FILE__ << ':'            \
                      << __LINE__ << '\n';                                                     \
            ++g_failures;                                                                      \
        }                                                                                      \
    } while (false)

template <class T>
bool scalar_close(T actual, T expected, T relative_tolerance, T absolute_tolerance = T(1e-12)) {
    if (!std::isfinite(actual) || !std::isfinite(expected)) {
        std::cerr << "scalar mismatch non-finite: actual=" << std::setprecision(17) << actual
                  << " expected=" << expected << '\n';
        return false;
    }
    const T difference = std::fabs(actual - expected);
    const T scale = std::max(std::fabs(actual), std::fabs(expected));
    const bool close =
        difference <= absolute_tolerance + relative_tolerance * scale;
    if (!close) {
        std::cerr << "scalar mismatch actual=" << std::setprecision(17) << actual
                  << " expected=" << expected << " difference=" << difference << '\n';
    }
    return close;
}

template <class T>
bool matrix_close(const std::vector<T>& actual,
                  const std::vector<T>& expected,
                  T relative_tolerance,
                  T absolute_tolerance = T(1e-12)) {
    if (actual.size() != expected.size()) {
        std::cerr << "matrix size mismatch: " << actual.size() << " != " << expected.size()
                  << '\n';
        return false;
    }

    T maximum_difference = 0;
    for (std::size_t i = 0; i < actual.size(); ++i) {
        const T difference = std::fabs(actual[i] - expected[i]);
        maximum_difference = std::max(maximum_difference, difference);
        const T scale = std::max(std::fabs(actual[i]), std::fabs(expected[i]));
        if (difference > absolute_tolerance + relative_tolerance * scale) {
            std::cerr << "matrix mismatch at index " << i << ": actual=" << actual[i]
                      << " expected=" << expected[i] << " difference=" << difference << '\n';
            return false;
        }
    }
    std::cerr << "matrix max absolute difference: " << maximum_difference << '\n';
    return true;
}

template <class T>
void check_symmetric_finite(const std::vector<T>& matrix, std::size_t dimension) {
    CHECK(matrix.size() == dimension * dimension);
    for (T value : matrix) {
        CHECK(std::isfinite(value));
    }
    for (std::size_t i = 0; i < dimension; ++i) {
        for (std::size_t j = 0; j < dimension; ++j) {
            CHECK(scalar_close(matrix[i * dimension + j],
                               matrix[j * dimension + i],
                               T(0),
                               T(1e-18)));
        }
    }
}

template <class T>
struct Sample {
    T time = 0;
    std::vector<T> features;
    T weight = 1;
};

template <class T>
std::vector<Sample<T>> make_random_samples(std::size_t count,
                                            std::size_t dimension,
                                            std::uint64_t seed,
                                            T feature_bias = T(0),
                                            T feature_scale = T(1)) {
    std::mt19937_64 random(seed);
    std::uniform_real_distribution<T> coordinate_distribution(T(-1), T(1));
    std::uniform_real_distribution<T> gap_distribution(T(0.05), T(2.0));
    std::uniform_real_distribution<T> weight_distribution(T(0.2), T(2.0));

    std::vector<Sample<T>> samples;
    samples.reserve(count);
    T time = T(0);
    for (std::size_t i = 0; i < count; ++i) {
        if (i != 0) {
            time += gap_distribution(random);
        }
        Sample<T> sample;
        sample.time = time;
        sample.weight = weight_distribution(random);
        sample.features.resize(dimension);
        for (std::size_t j = 0; j < dimension; ++j) {
            sample.features[j] =
                feature_bias + feature_scale * coordinate_distribution(random);
        }
        samples.push_back(std::move(sample));
    }
    return samples;
}

template <class T>
std::vector<Sample<T>> shift_times(const std::vector<Sample<T>>& samples, T shift) {
    std::vector<Sample<T>> shifted = samples;
    for (Sample<T>& sample : shifted) {
        sample.time += shift;
    }
    return shifted;
}

template <class T>
std::vector<Sample<T>> shift_features(const std::vector<Sample<T>>& samples, T bias) {
    std::vector<Sample<T>> shifted = samples;
    for (Sample<T>& sample : shifted) {
        for (T& value : sample.features) {
            value += bias;
        }
    }
    return shifted;
}

template <class T>
std::vector<Sample<T>> scale_features(const std::vector<Sample<T>>& samples, T scale) {
    std::vector<Sample<T>> scaled = samples;
    for (Sample<T>& sample : scaled) {
        for (T& value : sample.features) {
            value *= scale;
        }
    }
    return scaled;
}

template <class T>
std::vector<T> naive_exponential_covariance(const std::vector<Sample<T>>& samples, T tau) {
    const std::size_t dimension = samples.front().features.size();
    const T terminal_time = samples.back().time;

    std::vector<T> decayed_weights(samples.size());
    T total_weight = 0;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const T elapsed = terminal_time - samples[i].time;
        decayed_weights[i] = samples[i].weight * std::exp(-elapsed / tau);
        total_weight += decayed_weights[i];
    }

    std::vector<T> mean(dimension, 0);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        for (std::size_t j = 0; j < dimension; ++j) {
            mean[j] += decayed_weights[i] * samples[i].features[j];
        }
    }
    for (T& value : mean) {
        value /= total_weight;
    }

    std::vector<T> covariance(dimension * dimension, 0);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        std::vector<T> deviation(dimension);
        for (std::size_t j = 0; j < dimension; ++j) {
            deviation[j] = samples[i].features[j] - mean[j];
        }
        for (std::size_t j = 0; j < dimension; ++j) {
            for (std::size_t k = 0; k < dimension; ++k) {
                covariance[j * dimension + k] +=
                    decayed_weights[i] * deviation[j] * deviation[k];
            }
        }
    }
    for (T& value : covariance) {
        value /= total_weight;
    }
    riskstats::detail::symmetrize(covariance, dimension);
    return covariance;
}

template <class T>
riskstats::EwmaConfig<T> make_config(T tau) {
    riskstats::EwmaConfig<T> config;
    config.decay_tau = tau;
    return config;
}

template <class T>
riskstats::Snapshot<T, T> run_stream(const std::vector<Sample<T>>& samples, T tau) {
    riskstats::EwmaCovariance<T, T> monitor(samples.front().features.size(), make_config(tau));
    for (const Sample<T>& sample : samples) {
        const auto result = monitor.add(sample.time, sample.features, sample.weight);
        CHECK(result);
    }
    return monitor.snapshot();
}

void test_known_weighted_covariance() {
    std::cout << "[test] known weighted covariance\n";
    using T = long double;
    riskstats::EwmaCovariance<T, T> one_d(1, make_config<T>(1000));
    const std::vector<T> x0{0};
    const std::vector<T> x1{1};
    const std::vector<T> x2{2};
    CHECK(one_d.add(0, x0, 1));
    CHECK(one_d.add(0, x1, 1));
    CHECK(one_d.add(0, x2, 1));
    const auto one = one_d.snapshot();
    CHECK(matrix_close(one.covariance, std::vector<T>{T(2) / T(3)}, T(1e-18), T(1e-18)));
    CHECK(one.diagnostics.status == riskstats::CovarianceStatus::Healthy);
    CHECK(scalar_close(one.diagnostics.condition_number, T(1), T(1e-18), T(1e-18)));
    CHECK(scalar_close(one.diagnostics.log_determinant, std::log(T(2) / T(3)),
                       T(1e-15), T(1e-15)));

    riskstats::EwmaCovariance<T, T> weighted(1, make_config<T>(1000));
    CHECK(weighted.add(0, x0, 1));
    CHECK(weighted.add(0, x1, 2));
    CHECK(weighted.add(0, x2, 3));
    const auto weighted_snapshot = weighted.snapshot();
    CHECK(matrix_close(weighted_snapshot.covariance, std::vector<T>{T(5) / T(9)},
                       T(1e-18), T(1e-18)));

    riskstats::EwmaCovariance<T, T> two_d(2, make_config<T>(1000));
    CHECK(two_d.add(0, std::vector<T>{0, 0}, 1));
    CHECK(two_d.add(0, std::vector<T>{1, 0}, 1));
    CHECK(two_d.add(0, std::vector<T>{0, 1}, 1));
    const auto two = two_d.snapshot();
    const std::vector<T> expected_two{T(2) / T(9), T(-1) / T(9),
                                     T(-1) / T(9), T(2) / T(9)};
    CHECK(matrix_close(two.covariance, expected_two, T(1e-18), T(1e-18)));
    check_symmetric_finite(two.covariance, 2);
}

void test_naive_reference_and_shifts() {
    std::cout << "[test] naive reference, time and feature translation\n";
    using T = long double;
    constexpr std::size_t dimension = 4;
    constexpr T tau = T(3);
    const auto samples = make_random_samples<T>(80, dimension, 1729, T(0), T(1));
    const auto expected = naive_exponential_covariance(samples, tau);
    const auto baseline = run_stream(samples, tau);
    CHECK(matrix_close(baseline.covariance, expected, T(1e-12), T(1e-14)));
    check_symmetric_finite(baseline.covariance, dimension);
    CHECK(baseline.diagnostics.status == riskstats::CovarianceStatus::Healthy);
    CHECK(baseline.diagnostics.rank == dimension);
    CHECK(std::isfinite(baseline.diagnostics.condition_number));
    CHECK(std::isfinite(baseline.diagnostics.log_determinant));
    CHECK(!baseline.inverse.empty());

    const auto shifted_time = shift_times(samples, T(1'000'000'000));
    const auto time_shifted = run_stream(shifted_time, tau);
    CHECK(matrix_close(time_shifted.covariance, baseline.covariance, T(1e-7), T(1e-10)));
    CHECK(scalar_close(time_shifted.diagnostics.condition_number,
                       baseline.diagnostics.condition_number, T(1e-8), T(1e-12)));
    CHECK(scalar_close(time_shifted.diagnostics.log_determinant,
                       baseline.diagnostics.log_determinant, T(1e-7), T(1e-10)));

    const auto shifted_features = shift_features(samples, T(1'000'000'000));
    const auto feature_shifted = run_stream(shifted_features, tau);
    CHECK(matrix_close(feature_shifted.covariance, baseline.covariance, T(1e-7), T(1e-8)));
    check_symmetric_finite(feature_shifted.covariance, dimension);
    CHECK(feature_shifted.diagnostics.status == riskstats::CovarianceStatus::Healthy);
    CHECK(feature_shifted.diagnostics.rank == dimension);
    CHECK(scalar_close(feature_shifted.diagnostics.condition_number,
                       baseline.diagnostics.condition_number, T(1e-7), T(1e-8)));

    // Same billion-bias scenario in ordinary double precision.
    using D = double;
    const auto double_samples = make_random_samples<D>(80, dimension, 1729, D(0), D(1));
    const auto double_baseline = run_stream(double_samples, D(3));
    const auto double_shifted = run_stream(shift_features(double_samples, D(1e9)), D(3));
    CHECK(matrix_close(double_shifted.covariance, double_baseline.covariance,
                       D(1e-5), D(1e-6)));
    check_symmetric_finite(double_shifted.covariance, dimension);
    CHECK(double_shifted.diagnostics.status == riskstats::CovarianceStatus::Healthy);
}

void test_scale_homogeneity_and_logdet() {
    std::cout << "[test] quadratic scale homogeneity and stable log determinant\n";
    using T = long double;
    constexpr std::size_t dimension = 3;
    constexpr T tau = T(2.5);
    const auto samples = make_random_samples<T>(48, dimension, 90210, T(0), T(1));
    const auto baseline = run_stream(samples, tau);

    const std::vector<T> scales = {T(2), T(0.5), T(1000), T(1e-8), T(1e100)};
    for (T scale : scales) {
        const auto scaled = run_stream(scale_features(samples, scale), tau);
        std::vector<T> expected_covariance(dimension * dimension);
        for (std::size_t i = 0; i < expected_covariance.size(); ++i) {
            expected_covariance[i] = baseline.covariance[i] * scale * scale;
        }
        const T tolerance = scale == T(1e100) ? T(1e-9) : T(1e-12);
        CHECK(matrix_close(scaled.covariance, expected_covariance, tolerance, T(1e-18)));
        CHECK(scalar_close(scaled.diagnostics.condition_number,
                           baseline.diagnostics.condition_number, tolerance, T(1e-12)));

        const T expected_logdet =
            baseline.diagnostics.log_determinant +
            static_cast<T>(dimension) * (T(2) * std::log(scale));
        CHECK(scalar_close(scaled.diagnostics.log_determinant, expected_logdet,
                           T(1e-8), T(1e-8)));

        if (scale == T(2) || scale == T(1000) || scale == T(1e-8)) {
            std::vector<T> expected_inverse(dimension * dimension);
            for (std::size_t i = 0; i < expected_inverse.size(); ++i) {
                expected_inverse[i] = baseline.inverse[i] / (scale * scale);
            }
            CHECK(matrix_close(scaled.inverse, expected_inverse, T(1e-10), T(1e-18)));
        }
    }

    for (T extreme_scale : {T(1e200), T(1e300), T(1e-300)}) {
        const auto extreme = run_stream(scale_features(samples, extreme_scale), tau);
        CHECK(std::isfinite(extreme.diagnostics.log_determinant));
        CHECK(extreme.diagnostics.status == riskstats::CovarianceStatus::Healthy);
        CHECK(extreme.diagnostics.rank == dimension);
        CHECK(std::isfinite(extreme.diagnostics.condition_number));
        CHECK(!extreme.normalized_covariance.empty());
        CHECK(!extreme.diagnostics.eigenvalues.empty());
        const T expected_logdet =
            baseline.diagnostics.log_determinant +
            static_cast<T>(dimension) * (T(2) * std::log(extreme_scale));
        CHECK(scalar_close(extreme.diagnostics.log_determinant, expected_logdet,
                           T(1e-6), T(1e-6)));
    }
}

void test_slice_merge_equivalence() {
    std::cout << "[test] time-slice merge equivalence\n";
    using T = long double;
    constexpr std::size_t dimension = 5;
    constexpr T tau = T(2.5);
    const auto samples = make_random_samples<T>(120, dimension, 314159, T(0), T(1));
    const auto global = run_stream(samples, tau);

    const std::array<std::size_t, 4> cuts = {0, 37, 83, 120};
    std::vector<riskstats::EwmaCovariance<T, T>> slices;
    for (std::size_t part = 0; part + 1 < cuts.size(); ++part) {
        riskstats::EwmaCovariance<T, T> slice(dimension, make_config(tau));
        for (std::size_t i = cuts[part]; i < cuts[part + 1]; ++i) {
            CHECK(slice.add(samples[i].time, samples[i].features, samples[i].weight));
        }
        slices.push_back(std::move(slice));
    }

    std::span<const riskstats::EwmaCovariance<T, T>> slice_span(slices);
    const auto merged = riskstats::EwmaCovariance<T, T>::merge(slice_span);
    const auto merged_snapshot = merged.snapshot();
    CHECK(matrix_close(merged_snapshot.covariance, global.covariance, T(1e-10), T(1e-12)));
    CHECK(matrix_close(merged_snapshot.mean, global.mean, T(1e-10), T(1e-12)));
    CHECK(scalar_close(merged_snapshot.diagnostics.condition_number,
                       global.diagnostics.condition_number, T(1e-9), T(1e-12)));
    CHECK(scalar_close(merged_snapshot.diagnostics.log_determinant,
                       global.diagnostics.log_determinant, T(1e-8), T(1e-8)));
    CHECK(matrix_close(merged_snapshot.inverse, global.inverse, T(1e-8), T(1e-12)));

    riskstats::EwmaCovariance<T, T> first_half(dimension, make_config(tau));
    riskstats::EwmaCovariance<T, T> second_half(dimension, make_config(tau));
    for (std::size_t i = 0; i < 60; ++i) {
        CHECK(first_half.add(samples[i].time, samples[i].features, samples[i].weight));
    }
    for (std::size_t i = 60; i < samples.size(); ++i) {
        CHECK(second_half.add(samples[i].time, samples[i].features, samples[i].weight));
    }
    const auto two_slice = first_half.merged_with(second_half).snapshot();
    CHECK(matrix_close(two_slice.covariance, global.covariance, T(1e-12), T(1e-14)));

    std::vector<riskstats::EwmaCovariance<T, T>> reversed = slices;
    std::reverse(reversed.begin(), reversed.end());
    std::span<const riskstats::EwmaCovariance<T, T>> reversed_span(reversed);
    const auto reversed_merge =
        riskstats::EwmaCovariance<T, T>::merge(reversed_span).snapshot();
    CHECK(matrix_close(reversed_merge.covariance, global.covariance, T(1e-10), T(1e-12)));

    // The three historical failure modes composed together: shifted clock,
    // billion-level feature bias, and slice merge.
    const auto transformed = shift_features(shift_times(samples, T(1e9)), T(1e9));
    std::vector<riskstats::EwmaCovariance<T, T>> transformed_slices;
    for (std::size_t part = 0; part + 1 < cuts.size(); ++part) {
        riskstats::EwmaCovariance<T, T> slice(dimension, make_config(tau));
        for (std::size_t i = cuts[part]; i < cuts[part + 1]; ++i) {
            CHECK(slice.add(transformed[i].time, transformed[i].features,
                            transformed[i].weight));
        }
        transformed_slices.push_back(std::move(slice));
    }
    const auto transformed_global = run_stream(transformed, tau);
    std::span<const riskstats::EwmaCovariance<T, T>> transformed_span(transformed_slices);
    const auto transformed_merged =
        riskstats::EwmaCovariance<T, T>::merge(transformed_span).snapshot();
    CHECK(matrix_close(transformed_merged.covariance, transformed_global.covariance,
                       T(1e-8), T(1e-8)));
    CHECK(transformed_merged.diagnostics.status ==
          riskstats::CovarianceStatus::Healthy);
}

void test_singular_diagnostics() {
    std::cout << "[test] deterministic singular subspace diagnostics\n";
    using T = long double;

    riskstats::EwmaCovariance<T, T> constant_one(1, make_config<T>(1));
    for (std::size_t i = 0; i < 12; ++i) {
        CHECK(constant_one.add(static_cast<T>(i) * T(0.3), std::vector<T>{T(7.25)}, 1));
    }
    const auto constant = constant_one.snapshot();
    CHECK(constant.diagnostics.status == riskstats::CovarianceStatus::RankDeficient);
    CHECK(constant.diagnostics.rank == 0);
    CHECK(std::isinf(constant.diagnostics.condition_number));
    CHECK(constant.diagnostics.condition_number > 0);
    CHECK(std::isinf(constant.diagnostics.log_determinant));
    CHECK(constant.diagnostics.log_determinant < 0);
    CHECK(constant.inverse.empty());
    CHECK(matrix_close(constant.covariance, std::vector<T>{0}, T(0), T(1e-18)));

    constexpr std::size_t dimension = 4;
    riskstats::EwmaCovariance<T, T> collinear(dimension, make_config<T>(1.5));
    std::mt19937_64 random(271828);
    std::uniform_real_distribution<T> distribution(-1, 1);
    for (std::size_t i = 0; i < 40; ++i) {
        const T a = distribution(random);
        const T b = distribution(random);
        const T c = distribution(random);
        const std::vector<T> features{a, b, c, a + T(2) * b - c};
        CHECK(collinear.add(static_cast<T>(i) * T(0.7), features, T(1)));
    }
    const auto singular = collinear.snapshot();
    CHECK(singular.diagnostics.status == riskstats::CovarianceStatus::RankDeficient);
    CHECK(singular.diagnostics.rank == dimension - 1);
    CHECK(std::isinf(singular.diagnostics.condition_number));
    CHECK(std::isinf(singular.diagnostics.log_determinant));
    CHECK(singular.diagnostics.log_determinant < 0);
    CHECK(singular.inverse.empty());
    check_symmetric_finite(singular.covariance, dimension);

    const auto repeated = collinear.snapshot();
    CHECK(repeated.diagnostics.rank == singular.diagnostics.rank);
    CHECK(repeated.diagnostics.status == singular.diagnostics.status);
    CHECK(matrix_close(repeated.diagnostics.eigenvalues,
                       singular.diagnostics.eigenvalues, T(0), T(0)));

    riskstats::EwmaCovariance<T, T> exact_pair(2, make_config<T>(1));
    for (std::size_t i = 0; i < 20; ++i) {
        const T value = static_cast<T>(i) - T(10);
        CHECK(exact_pair.add(static_cast<T>(i), std::vector<T>{value, T(3) * value}, 1));
    }
    const auto pair = exact_pair.snapshot();
    CHECK(pair.diagnostics.status == riskstats::CovarianceStatus::RankDeficient);
    CHECK(pair.diagnostics.rank == 1);
}

void test_exact_translation_invariance() {
    std::cout << "[test] exact integer time and feature translation\n";
    using Real = long double;
    constexpr std::size_t dimension = 3;

    riskstats::EwmaConfig<Real> config;
    config.decay_tau = Real(2);

    std::mt19937_64 random(20261211);
    std::uniform_int_distribution<int> gap_distribution(1, 18);
    std::uniform_int_distribution<int> factor_distribution(-6, 6);

    std::vector<std::int64_t> times;
    std::vector<std::vector<Real>> features;
    std::vector<Real> weights;
    std::int64_t time = 0;
    for (std::size_t i = 0; i < 48; ++i) {
        if (i != 0) {
            time += gap_distribution(random);
        }
        times.push_back(time);

        std::vector<Real> row(dimension);
        for (Real& value : row) {
            value = static_cast<Real>(factor_distribution(random));
        }
        features.push_back(std::move(row));
        weights.push_back(static_cast<Real>((i % 5) + 1));
    }

    auto build_integer_time = [&](std::int64_t shift) {
        riskstats::EwmaCovariance<Real, std::int64_t> monitor(dimension, config);
        for (std::size_t i = 0; i < times.size(); ++i) {
            CHECK(monitor.add(times[i] + shift, features[i], weights[i]));
        }
        return monitor.snapshot();
    };

    const auto time_base = build_integer_time(0);
    const auto time_shifted = build_integer_time(1'000'000'000'000LL);
    CHECK(time_shifted.covariance == time_base.covariance);
    CHECK(time_shifted.inverse == time_base.inverse);
    CHECK(time_shifted.normalized_covariance == time_base.normalized_covariance);
    CHECK(time_shifted.diagnostics.log_determinant ==
          time_base.diagnostics.log_determinant);
    CHECK(time_shifted.diagnostics.condition_number ==
          time_base.diagnostics.condition_number);

    auto build_feature_shift = [&](Real bias) {
        riskstats::EwmaCovariance<Real, Real> monitor(dimension, config);
        for (std::size_t i = 0; i < times.size(); ++i) {
            std::vector<Real> shifted = features[i];
            for (Real& value : shifted) {
                value += bias;
            }
            CHECK(monitor.add(static_cast<Real>(times[i]), shifted, weights[i]));
        }
        return monitor.snapshot();
    };

    const auto feature_base = build_feature_shift(Real(0));
    const auto feature_shifted = build_feature_shift(Real(1'000'000'000));
    CHECK(feature_shifted.covariance == feature_base.covariance);
    CHECK(feature_shifted.inverse == feature_base.inverse);
    CHECK(feature_shifted.normalized_covariance == feature_base.normalized_covariance);
    CHECK(feature_shifted.diagnostics.status == riskstats::CovarianceStatus::Healthy);
    CHECK(feature_shifted.diagnostics.log_determinant ==
          feature_base.diagnostics.log_determinant);
}

void test_validation_and_merges() {
    std::cout << "[test] validation and merge guards\n";
    using T = long double;
    riskstats::EwmaCovariance<T, T> monitor(2, make_config<T>(1));

    auto wrong_size = monitor.add(0, std::vector<T>{1});
    CHECK(!wrong_size);
    CHECK(wrong_size.error == riskstats::AddError::DimensionMismatch);

    auto negative_weight = monitor.add(0, std::vector<T>{1, 2}, T(-0.1));
    CHECK(!negative_weight);
    CHECK(negative_weight.error == riskstats::AddError::InvalidWeight);

    auto nan_feature =
        monitor.add(0, std::vector<T>{1, std::numeric_limits<T>::quiet_NaN()});
    CHECK(!nan_feature);
    CHECK(nan_feature.error == riskstats::AddError::InvalidFeature);

    auto infinite_time =
        monitor.add(std::numeric_limits<T>::infinity(), std::vector<T>{1, 2});
    CHECK(!infinite_time);
    CHECK(infinite_time.error == riskstats::AddError::InvalidTimestamp);

    CHECK(monitor.add(1, std::vector<T>{1, 2}, 1));
    const auto regression = monitor.add(0, std::vector<T>{3, 4}, 1);
    CHECK(!regression);
    CHECK(regression.error == riskstats::AddError::TimeRegression);
    CHECK(monitor.last_time() == 1);
    CHECK(monitor.sample_count() == 1);

    CHECK(monitor.add(2, std::vector<T>{5, 6}, 0));
    CHECK(monitor.sample_count() == 1);

    bool threw_dimension = false;
    try {
        riskstats::EwmaCovariance<T, T> invalid_dimension(0);
    } catch (const std::invalid_argument&) {
        threw_dimension = true;
    }
    CHECK(threw_dimension);

    bool threw_tau = false;
    try {
        riskstats::EwmaConfig<T> bad_config;
        bad_config.decay_tau = 0;
        riskstats::EwmaCovariance<T, T> bad_tau(1, bad_config);
    } catch (const std::invalid_argument&) {
        threw_tau = true;
    }
    CHECK(threw_tau);

    riskstats::EwmaCovariance<T, T> other_dimension(3, make_config<T>(1));
    bool threw_merge_dimension = false;
    try {
        monitor.merge(other_dimension);
    } catch (const std::invalid_argument&) {
        threw_merge_dimension = true;
    }
    CHECK(threw_merge_dimension);

    riskstats::EwmaCovariance<T, T> different_tau(2, make_config<T>(2));
    bool threw_merge_tau = false;
    try {
        monitor.merge(different_tau);
    } catch (const std::invalid_argument&) {
        threw_merge_tau = true;
    }
    CHECK(threw_merge_tau);
}

void test_randomized_merge_stress() {
    std::cout << "[test] randomized multi-seed slice merge stress\n";
    using T = long double;

    for (std::uint64_t seed = 1; seed <= 24; ++seed) {
        const std::size_t dimension = 1 + static_cast<std::size_t>(seed % 8);
        const T tau = T(0.5) + static_cast<T>(seed % 50) / T(10);
        constexpr std::size_t count = 140;
        const auto samples = make_random_samples<T>(count, dimension, seed * 7919 + 17,
                                                   T(0), T(1));
        const auto global = run_stream(samples, tau);

        std::mt19937_64 boundary_rng(seed * 104729 + 3);
        std::vector<std::size_t> cuts{0};
        const std::size_t part_count = 2 + static_cast<std::size_t>(seed % 5);
        for (std::size_t part = 1; part < part_count; ++part) {
            cuts.push_back(1 + boundary_rng() % (count - 1));
        }
        cuts.push_back(count);
        std::sort(cuts.begin(), cuts.end());
        cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());

        std::vector<riskstats::EwmaCovariance<T, T>> slices;
        for (std::size_t part = 0; part + 1 < cuts.size(); ++part) {
            riskstats::EwmaCovariance<T, T> slice(dimension, make_config(tau));
            for (std::size_t i = cuts[part]; i < cuts[part + 1]; ++i) {
                CHECK(slice.add(samples[i].time, samples[i].features, samples[i].weight));
            }
            slices.push_back(std::move(slice));
        }

        std::span<const riskstats::EwmaCovariance<T, T>> slice_span(slices);
        const auto merged =
            riskstats::EwmaCovariance<T, T>::merge(slice_span).snapshot();
        CHECK(matrix_close(merged.covariance, global.covariance, T(1e-9), T(1e-12)));
        if (global.diagnostics.status == riskstats::CovarianceStatus::Healthy) {
            CHECK(merged.diagnostics.status == riskstats::CovarianceStatus::Healthy);
            CHECK(scalar_close(merged.diagnostics.condition_number,
                               global.diagnostics.condition_number, T(1e-7), T(1e-10)));
            CHECK(scalar_close(merged.diagnostics.log_determinant,
                               global.diagnostics.log_determinant, T(1e-7), T(1e-9)));
        }
    }
}

} // namespace

int main() {
    test_known_weighted_covariance();
    test_naive_reference_and_shifts();
    test_exact_translation_invariance();
    test_scale_homogeneity_and_logdet();
    test_slice_merge_equivalence();
    test_randomized_merge_stress();
    test_singular_diagnostics();
    test_validation_and_merges();

    if (g_failures == 0) {
        std::cout << "\nAll ewma_covariance tests passed.\n";
        return 0;
    }
    std::cerr << "\n" << g_failures << " test check(s) failed.\n";
    return 1;
}
