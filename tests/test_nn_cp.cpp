#include "nn_cp/nn_cp.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

int failures = 0;
int current_test_failures = 0;

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::fprintf(stderr, "CHECK failed %s:%d: %s\n", __FILE__,         \
                         __LINE__, #condition);                                \
            ++failures;                                                        \
            ++current_test_failures;                                           \
        }                                                                      \
    } while (0)

#define CHECK_THROWS(expression, exception_type)                               \
    do {                                                                       \
        bool threw = false;                                                    \
        try {                                                                  \
            (void)(expression);                                                \
        } catch (const exception_type&) {                                      \
            threw = true;                                                      \
        } catch (const std::exception& error) {                                \
            std::fprintf(stderr, "Wrong exception %s: %s\n", #exception_type,   \
                         error.what());                                        \
        }                                                                      \
        if (!threw) {                                                          \
            std::fprintf(stderr, "Expected %s at %s:%d\n", #exception_type,     \
                         __FILE__, __LINE__);                                  \
            ++failures;                                                        \
            ++current_test_failures;                                           \
        }                                                                      \
    } while (0)

struct Rng {
    std::uint64_t state;
    explicit Rng(std::uint64_t seed) : state(seed) {}
    std::uint64_t next() {
        std::uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }
    double uniform() { return static_cast<double>(next() >> 11) / 9007199254740992.0; }
    double range(double low, double high) { return low + (high - low) * uniform(); }
};

nncp::Factors make_random_factors(int d0, int d1, int d2, int rank, std::uint64_t seed) {
    Rng rng(seed);
    nncp::Factors factors;
    factors.dim0 = d0;
    factors.dim1 = d1;
    factors.dim2 = d2;
    factors.rank = rank;
    factors.mode0.assign(static_cast<std::size_t>(d0) * rank, 0.0);
    factors.mode1.assign(static_cast<std::size_t>(d1) * rank, 0.0);
    factors.mode2.assign(static_cast<std::size_t>(d2) * rank, 0.0);
    for (int r = 0; r < rank; ++r) {
        const double component_scale = std::pow(10.0, rng.range(-1.0, 1.0));
        const double root = std::cbrt(component_scale);
        for (int i = 0; i < d0; ++i)
            factors.mode0[static_cast<std::size_t>(i) * rank + r] = rng.range(0.15, 1.0) * root;
        for (int j = 0; j < d1; ++j)
            factors.mode1[static_cast<std::size_t>(j) * rank + r] = rng.range(0.15, 1.0) * root;
        for (int k = 0; k < d2; ++k)
            factors.mode2[static_cast<std::size_t>(k) * rank + r] = rng.range(0.15, 1.0) * root;
    }
    return factors;
}

std::vector<double> make_cp_tensor(const nncp::Factors& factors) {
    const int d0 = factors.dim0, d1 = factors.dim1, d2 = factors.dim2, r = factors.rank;
    std::vector<double> tensor(static_cast<std::size_t>(d0) * d1 * d2, 0.0);
    for (int component = 0; component < r; ++component) {
        for (int i = 0; i < d0; ++i) {
            const double a = factors.mode0[static_cast<std::size_t>(i) * r + component];
            for (int j = 0; j < d1; ++j) {
                const double b = factors.mode1[static_cast<std::size_t>(j) * r + component];
                double* row = tensor.data() +
                              (static_cast<std::size_t>(i) * d1 + j) * d2;
                for (int k = 0; k < d2; ++k) {
                    const double c = factors.mode2[static_cast<std::size_t>(k) * r + component];
                    row[k] += a * b * c;
                }
            }
        }
    }
    return tensor;
}

nncp::Factors make_structured_factors(int d0, int d1, int d2, int rank) {
    nncp::Factors factors;
    factors.dim0 = d0;
    factors.dim1 = d1;
    factors.dim2 = d2;
    factors.rank = rank;
    factors.mode0.assign(static_cast<std::size_t>(d0) * rank, 0.0);
    factors.mode1.assign(static_cast<std::size_t>(d1) * rank, 0.0);
    factors.mode2.assign(static_cast<std::size_t>(d2) * rank, 0.0);
    for (int r = 0; r < rank; ++r) {
        const double center0 = (r + 0.5) * d0 / rank;
        const double center1 = (r + 0.5) * d1 / rank;
        const double center2 = (r + 0.5) * d2 / rank;
        const double sigma0 = std::max(1.0, d0 / rank * 0.55);
        const double sigma1 = std::max(1.0, d1 / rank * 0.55);
        const double sigma2 = std::max(1.0, d2 / rank * 0.55);
        for (int i = 0; i < d0; ++i) {
            double z = (i - center0) / sigma0;
            factors.mode0[static_cast<std::size_t>(i) * rank + r] =
                std::exp(-0.5 * z * z) + 0.02;
        }
        for (int j = 0; j < d1; ++j) {
            double z = (j - center1) / sigma1;
            factors.mode1[static_cast<std::size_t>(j) * rank + r] =
                std::exp(-0.5 * z * z) + 0.02;
        }
        for (int k = 0; k < d2; ++k) {
            double z = (k - center2) / sigma2;
            factors.mode2[static_cast<std::size_t>(k) * rank + r] =
                std::exp(-0.5 * z * z) + 0.02;
        }
    }
    return factors;
}

void check_factors_valid(const nncp::Factors& factors) {
    CHECK(factors.valid());
    for (const std::vector<double>* matrix : {&factors.mode0, &factors.mode1, &factors.mode2}) {
        for (double value : *matrix) {
            CHECK(std::isfinite(value));
            CHECK(value >= 0.0);
        }
    }
}

int test_validation() {
    std::vector<double> negative(8, 1.0);
    negative[3] = -0.25;
    nncp::Options options;
    options.rank = 2;
    CHECK_THROWS(nncp::factorize_cp(negative.data(), 2, 2, 2, options),
                 nncp::InputTensorError);

    std::vector<double> non_finite(8, 1.0);
    non_finite[5] = std::numeric_limits<double>::infinity();
    CHECK_THROWS(nncp::factorize_cp(non_finite.data(), 2, 2, 2, options),
                 nncp::InputTensorError);
    non_finite[5] = std::numeric_limits<double>::quiet_NaN();
    CHECK_THROWS(nncp::factorize_cp(non_finite.data(), 2, 2, 2, options),
                 nncp::InputTensorError);
    CHECK_THROWS(nncp::factorize_cp(nullptr, 2, 2, 2, options),
                 nncp::InvalidArgumentError);
    CHECK_THROWS(nncp::factorize_cp(negative.data(), 0, 2, 2, options),
                 nncp::InvalidArgumentError);
    CHECK_THROWS(nncp::factorize_cp(negative.data(), 2, -1, 2, options),
                 nncp::InvalidArgumentError);
    options.rank = 0;
    CHECK_THROWS(nncp::factorize_cp(negative.data(), 2, 2, 2, options),
                 nncp::InvalidArgumentError);
    options.rank = 2;
    options.threads = 2;
    CHECK_THROWS(nncp::factorize_cp(negative.data(), 2, 2, 2, options),
                 nncp::InvalidArgumentError);
    options.threads = 1;
    options.relative_tolerance = -1.0;
    CHECK_THROWS(nncp::factorize_cp(negative.data(), 2, 2, 2, options),
                 nncp::InvalidArgumentError);

    std::vector<double> wrong_size(7, 1.0);
    nncp::Options default_options;
    CHECK_THROWS(nncp::factorize_cp(wrong_size, 2, 2, 2, default_options),
                 nncp::InvalidArgumentError);
    return failures == 0 ? 0 : 1;
}

int test_all_zero() {
    const int d0 = 8, d1 = 8, d2 = 4, rank = 4;
    std::vector<double> tensor(static_cast<std::size_t>(d0) * d1 * d2, 0.0);
    nncp::Options options;
    options.rank = rank;
    options.max_iterations = 5;
    options.seed = 101;
    nncp::Result result = nncp::factorize_cp(tensor.data(), d0, d1, d2, options);
    CHECK(result.report.converged);
    CHECK(result.report.all_zero_tensor);
    CHECK(result.report.relative_error == 0.0);
    check_factors_valid(result.factors);
    for (double value : result.factors.mode0) CHECK(value == 0.0);
    for (double value : result.factors.mode1) CHECK(value == 0.0);
    for (double value : result.factors.mode2) CHECK(value == 0.0);
    CHECK(nncp::relative_reconstruction_error(tensor.data(), d0, d1, d2,
                                             result.factors) == 0.0);
    return 0;
}

int test_zero_slices() {
    const int d0 = 32, d1 = 32, d2 = 16, rank = 4;
    nncp::Factors truth = make_structured_factors(d0, d1, d2, rank);
    std::vector<double> tensor = make_cp_tensor(truth);
    const int zero_k[] = {0, 1, 2, d2 - 2, d2 - 1};
    for (int k : zero_k) {
        for (int i = 0; i < d0; ++i) {
            for (int j = 0; j < d1; ++j) {
                tensor[(static_cast<std::size_t>(i) * d1 + j) * d2 + k] = 0.0;
            }
        }
    }
    nncp::Options options;
    options.rank = rank;
    options.relative_tolerance = 1.0e-7;
    options.max_iterations = 300;
    options.inner_passes = 16;
    options.seed = 303;
    nncp::Result result = nncp::factorize_cp(tensor.data(), d0, d1, d2, options);
    check_factors_valid(result.factors);
    const double error = nncp::relative_reconstruction_error(
        tensor.data(), d0, d1, d2, result.factors);
    std::printf("[test_zero_slices] iterations=%d rel=%.3e verified=%.3e\n",
                result.report.iterations, result.report.relative_error, error);
    CHECK(error < 1.0e-4);
    for (int k : zero_k) {
        for (int r = 0; r < rank; ++r) {
            CHECK(result.factors.mode2[static_cast<std::size_t>(k) * rank + r] == 0.0);
        }
    }
    return 0;
}

int test_reproducibility() {
    const int d0 = 32, d1 = 32, d2 = 16, rank = 4;
    nncp::Factors truth = make_random_factors(d0, d1, d2, rank, 404);
    std::vector<double> tensor = make_cp_tensor(truth);
    nncp::Options options;
    options.rank = rank;
    options.relative_tolerance = 1.0e-7;
    options.max_iterations = 60;
    options.inner_passes = 8;
    options.seed = 505;
    nncp::Result first = nncp::factorize_cp(tensor.data(), d0, d1, d2, options);
    nncp::Result second = nncp::factorize_cp(tensor.data(), d0, d1, d2, options);
    check_factors_valid(first.factors);
    CHECK(first.factors.mode0.size() == second.factors.mode0.size());
    bool bitwise = true;
    const std::vector<double>* a1[3] = {&first.factors.mode0, &first.factors.mode1,
                                       &first.factors.mode2};
    const std::vector<double>* a2[3] = {&second.factors.mode0, &second.factors.mode1,
                                       &second.factors.mode2};
    double max_diff = 0.0;
    for (int mode = 0; mode < 3; ++mode) {
        for (std::size_t i = 0; i < a1[mode]->size(); ++i) {
            max_diff = std::max(max_diff, std::fabs((*a1[mode])[i] - (*a2[mode])[i]));
            if (std::memcmp(&(*a1[mode])[i], &(*a2[mode])[i], sizeof(double)) != 0) {
                bitwise = false;
            }
        }
    }
    std::printf("[test_reproducibility] bitwise=%d max_diff=%.3g rel=%.3e iterations=%d\n",
                static_cast<int>(bitwise), max_diff, first.report.relative_error,
                first.report.iterations);
    CHECK(bitwise);
    CHECK(max_diff == 0.0);
    return 0;
}

int test_structured_quality_and_reference_gap() {
    const int d0 = 48, d1 = 48, d2 = 24, rank = 4;
    nncp::Factors truth = make_structured_factors(d0, d1, d2, rank);
    std::vector<double> tensor = make_cp_tensor(truth);

    nncp::Options fast;
    fast.rank = rank;
    fast.relative_tolerance = 2.0e-4;
    fast.max_iterations = 80;
    fast.inner_passes = 12;
    fast.seed = 606;
    nncp::Result fast_result = nncp::factorize_cp(tensor.data(), d0, d1, d2, fast);
    const double fast_error = nncp::relative_reconstruction_error(
        tensor.data(), d0, d1, d2, fast_result.factors);

    nncp::Options reference = fast;
    reference.relative_tolerance = 1.0e-10;
    reference.max_iterations = 400;
    reference.inner_passes = 16;
    reference.seed = 606;
    nncp::Result reference_result =
        nncp::factorize_cp(tensor.data(), d0, d1, d2, reference);
    const double reference_error = nncp::relative_reconstruction_error(
        tensor.data(), d0, d1, d2, reference_result.factors);
    const double fit_gap = std::fabs((1.0 - fast_error) - (1.0 - reference_error));
    std::printf("[test_quality] fast iter=%d rel=%.3e verified=%.3e | reference iter=%d "
                "rel=%.3e verified=%.3e | fit_gap=%.3e\n",
                fast_result.report.iterations, fast_result.report.relative_error, fast_error,
                reference_result.report.iterations, reference_result.report.relative_error,
                reference_error, fit_gap);
    check_factors_valid(fast_result.factors);
    CHECK(fast_error < 5.0e-4);
    CHECK(fit_gap <= 1.0e-3);
    return 0;
}

int test_rank_larger_than_modes() {
    const int d0 = 6, d1 = 6, d2 = 4, rank = 10;
    nncp::Factors truth = make_random_factors(d0, d1, d2, 2, 707);
    std::vector<double> tensor = make_cp_tensor(truth);
    nncp::Options options;
    options.rank = rank;
    options.relative_tolerance = 1.0e-4;
    options.max_iterations = 160;
    options.inner_passes = 8;
    options.seed = 808;
    nncp::Result result = nncp::factorize_cp(tensor.data(), d0, d1, d2, options);
    check_factors_valid(result.factors);
    const double error = nncp::relative_reconstruction_error(
        tensor.data(), d0, d1, d2, result.factors);
    std::printf("[test_rank_gt_modes] rank=%d iter=%d rel=%.3e verified=%.3e\n", rank,
                result.report.iterations, result.report.relative_error, error);
    CHECK(std::isfinite(error));
    CHECK(error < 2.0e-2);
    return 0;
}

int test_noisy_lowrank_reference_gap() {
    const int d0 = 64, d1 = 64, d2 = 32, rank = 8;
    nncp::Factors truth = make_structured_factors(d0, d1, d2, rank);
    std::vector<double> tensor = make_cp_tensor(truth);
    const std::size_t count = tensor.size();
    double norm_squared = 0.0;
    for (double value : tensor) norm_squared += value * value;
    const double norm = std::sqrt(norm_squared);

    Rng noise_rng(90909ULL);
    const double noise_relative_level = 1.0e-3;
    const double noise_scale =
        noise_relative_level * norm / std::sqrt(static_cast<double>(count));
    for (double& value : tensor) {
        const double noise = noise_rng.range(-noise_scale, noise_scale);
        value = std::max(0.0, value + noise);
    }

    nncp::Options fast;
    fast.rank = rank;
    fast.relative_tolerance = 8.0e-4;
    fast.max_iterations = 160;
    fast.inner_passes = 12;
    fast.seed = 707;
    nncp::Result fast_result =
        nncp::factorize_cp(tensor.data(), d0, d1, d2, fast);
    const double fast_error = nncp::relative_reconstruction_error(
        tensor.data(), d0, d1, d2, fast_result.factors);

    nncp::Options reference = fast;
    reference.relative_tolerance = 1.0e-10;
    reference.max_iterations = 600;
    reference.inner_passes = 16;
    nncp::Result reference_result =
        nncp::factorize_cp(tensor.data(), d0, d1, d2, reference);
    const double reference_error = nncp::relative_reconstruction_error(
        tensor.data(), d0, d1, d2, reference_result.factors);
    const double fit_gap =
        std::fabs((1.0 - fast_error) - (1.0 - reference_error));
    std::printf("[test_noisy] fast iter=%d conv=%d rel=%.3e verified=%.3e | reference "
                "iter=%d rel=%.3e verified=%.3e | fit_gap=%.3e\n",
                fast_result.report.iterations,
                static_cast<int>(fast_result.report.converged),
                fast_result.report.relative_error, fast_error,
                reference_result.report.iterations, reference_result.report.relative_error,
                reference_error, fit_gap);
    check_factors_valid(fast_result.factors);
    CHECK(fast_error < 1.2e-3);
    CHECK(fit_gap <= 1.0e-3);
    return 0;
}

}  // namespace

int main() {
    struct TestCase { const char* name; int (*function)(); };
    const TestCase tests[] = {
        {"validation", test_validation},
        {"all_zero", test_all_zero},
        {"zero_slices", test_zero_slices},
        {"reproducibility", test_reproducibility},
        {"structured_quality", test_structured_quality_and_reference_gap},
        {"noisy_reference_gap", test_noisy_lowrank_reference_gap},
        {"rank_larger_than_modes", test_rank_larger_than_modes},
    };
    for (const TestCase& test : tests) {
        std::printf("Running %s...\n", test.name);
        current_test_failures = 0;
        const int before = failures;
        test.function();
        const bool passed = failures == before && current_test_failures == 0;
        std::printf("%s: %s\n", test.name, passed ? "PASS" : "FAIL");
    }
    if (failures == 0) {
        std::printf("All nn_cp tests passed\n");
        return 0;
    }
    std::fprintf(stderr, "%d test check groups failed\n", failures);
    return 1;
}
