#include "nn_cp/nn_cp.hpp"

#include <sys/resource.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

struct Rng {
    std::uint64_t state;
    explicit Rng(std::uint64_t seed) : state(seed + 0x9e3779b97f4a7c15ULL) {}
    std::uint64_t next() {
        std::uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }
    double uniform() { return static_cast<double>(next() >> 11) / 9007199254740992.0; }
    double range(double low, double high) { return low + (high - low) * uniform(); }
};

struct Config {
    int d0 = 512, d1 = 512, d2 = 128, rank = 32;
    double tolerance = 0.05;
    int max_iterations = 3;
    int inner_passes = 4;
    std::uint64_t seed = 20261210ULL;
    std::string scenario = "random";
    double noise = 0.0;
    bool check_repro = false;
    bool strict_budget = false;
    bool balance = true;
    bool verbose = false;
};

double rss_mb() {
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    return static_cast<double>(usage.ru_maxrss) / 1.0e6;
}

nncp::Factors make_factors(const Config& config, Rng& rng) {
    nncp::Factors factors;
    factors.dim0 = config.d0;
    factors.dim1 = config.d1;
    factors.dim2 = config.d2;
    factors.rank = config.rank;
    factors.mode0.assign(static_cast<std::size_t>(config.d0) * config.rank, 0.0);
    factors.mode1.assign(static_cast<std::size_t>(config.d1) * config.rank, 0.0);
    factors.mode2.assign(static_cast<std::size_t>(config.d2) * config.rank, 0.0);

    std::vector<double> common0(config.d0), common1(config.d1), common2(config.d2);
    if (config.scenario == "collinear") {
        for (double& value : common0) value = 0.35 + 0.65 * rng.uniform();
        for (double& value : common1) value = 0.35 + 0.65 * rng.uniform();
        for (double& value : common2) value = 0.35 + 0.65 * rng.uniform();
    }

    for (int r = 0; r < config.rank; ++r) {
        double scale = 1.0;
        if (config.scenario == "scale") {
            scale = std::pow(10.0, -3.0 + 6.0 * r / std::max(1, config.rank - 1));
        } else if (config.scenario == "collinear") {
            scale = rng.range(0.2, 3.0);
        }
        const double root = std::cbrt(scale);

        if (config.scenario == "structured") {
            const double center0 = (r + 0.5) * config.d0 / config.rank;
            const double center1 = (r + 0.5) * config.d1 / config.rank;
            const double center2 = (r + 0.5) * config.d2 / config.rank;
            const double sigma0 = std::max(1.0, config.d0 / config.rank * 0.75);
            const double sigma1 = std::max(1.0, config.d1 / config.rank * 0.75);
            const double sigma2 = std::max(1.0, config.d2 / config.rank * 0.75);
            for (int i = 0; i < config.d0; ++i) {
                double z = (i - center0) / sigma0;
                factors.mode0[static_cast<std::size_t>(i) * config.rank + r] =
                    (std::exp(-0.5 * z * z) + 0.015) * root;
            }
            for (int j = 0; j < config.d1; ++j) {
                double z = (j - center1) / sigma1;
                factors.mode1[static_cast<std::size_t>(j) * config.rank + r] =
                    (std::exp(-0.5 * z * z) + 0.015) * root;
            }
            for (int k = 0; k < config.d2; ++k) {
                double z = (k - center2) / sigma2;
                factors.mode2[static_cast<std::size_t>(k) * config.rank + r] =
                    (std::exp(-0.5 * z * z) + 0.015) * root;
            }
            continue;
        }

        if (config.scenario == "endmember") {
            const double center2 = (r + 0.5) * config.d2 / config.rank;
            const double sigma2 = std::max(0.65, config.d2 / config.rank * 0.18);
            for (int k = 0; k < config.d2; ++k) {
                double z = (k - center2) / sigma2;
                factors.mode2[static_cast<std::size_t>(k) * config.rank + r] =
                    std::exp(-0.5 * z * z) + 0.004;
            }
            for (int i = 0; i < config.d0; ++i) {
                if (rng.uniform() < 0.12) {
                    factors.mode0[static_cast<std::size_t>(i) * config.rank + r] =
                        rng.range(0.25, 1.0);
                }
            }
            for (int j = 0; j < config.d1; ++j) {
                if (rng.uniform() < 0.12) {
                    factors.mode1[static_cast<std::size_t>(j) * config.rank + r] =
                        rng.range(0.25, 1.0);
                }
            }
            continue;
        }

        if (config.scenario == "blocks") {
            const int block = std::max(1, config.d2 / config.rank);
            const int start_k = r * block;
            const int end_k = std::min(config.d2, start_k + block);
            for (int k = 0; k < config.d2; ++k) {
                factors.mode2[static_cast<std::size_t>(k) * config.rank + r] =
                    (k >= start_k && k < end_k) ? rng.range(0.75, 1.25) : 0.0;
            }
            for (int i = 0; i < config.d0; ++i) {
                factors.mode0[static_cast<std::size_t>(i) * config.rank + r] =
                    rng.range(0.15, 1.0);
            }
            for (int j = 0; j < config.d1; ++j) {
                factors.mode1[static_cast<std::size_t>(j) * config.rank + r] =
                    rng.range(0.15, 1.0);
            }
            continue;
        }

        for (int i = 0; i < config.d0; ++i) {
            double value = rng.range(0.15, 1.0);
            if (config.scenario == "collinear") value = 0.82 * common0[i] + 0.18 * value;
            factors.mode0[static_cast<std::size_t>(i) * config.rank + r] = value * root;
        }
        for (int j = 0; j < config.d1; ++j) {
            double value = rng.range(0.15, 1.0);
            if (config.scenario == "collinear") value = 0.82 * common1[j] + 0.18 * value;
            factors.mode1[static_cast<std::size_t>(j) * config.rank + r] = value * root;
        }
        for (int k = 0; k < config.d2; ++k) {
            double value = rng.range(0.15, 1.0);
            if (config.scenario == "collinear") value = 0.82 * common2[k] + 0.18 * value;
            factors.mode2[static_cast<std::size_t>(k) * config.rank + r] = value * root;
        }
    }
    return factors;
}

std::vector<double> make_tensor(const Config& config, const nncp::Factors& truth, Rng& rng) {
    const std::size_t count = static_cast<std::size_t>(config.d0) * config.d1 * config.d2;
    std::vector<double> tensor(count, 0.0);
    for (int r = 0; r < config.rank; ++r) {
        for (int i = 0; i < config.d0; ++i) {
            const double a = truth.mode0[static_cast<std::size_t>(i) * config.rank + r];
            for (int j = 0; j < config.d1; ++j) {
                const double b = truth.mode1[static_cast<std::size_t>(j) * config.rank + r];
                double* row = tensor.data() +
                              (static_cast<std::size_t>(i) * config.d1 + j) * config.d2;
                for (int k = 0; k < config.d2; ++k) {
                    const double c =
                        truth.mode2[static_cast<std::size_t>(k) * config.rank + r];
                    row[k] += a * b * c;
                }
            }
        }
    }

    if (config.scenario == "zero") {
        const int first = std::min(24, config.d2 / 4);
        for (int k = 0; k < first; ++k) {
            for (std::size_t index = 0; index < static_cast<std::size_t>(config.d0) * config.d1; ++index) {
                tensor[index * config.d2 + k] = 0.0;
            }
        }
        for (int k = config.d2 - 12; k < config.d2; ++k) {
            for (std::size_t index = 0; index < static_cast<std::size_t>(config.d0) * config.d1; ++index) {
                tensor[index * config.d2 + k] = 0.0;
            }
        }
    }

    if (config.noise > 0.0) {
        double norm2 = 0.0;
        for (double value : tensor) norm2 += value * value;
        const double norm = std::sqrt(norm2);
        const double scale = config.noise * norm / std::sqrt(static_cast<double>(count));
        for (double& value : tensor) {
            value += std::max(0.0, rng.range(-scale, scale));
            if (value < 0.0) value = 0.0;
        }
    }
    return tensor;
}

bool parse_int(const char* text, int& value) {
    char* end = nullptr;
    long parsed = std::strtol(text, &end, 10);
    if (end == text || *end != '\0') return false;
    value = static_cast<int>(parsed);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    Config config;
    for (int i = 1; i < argc; ++i) {
        std::string flag = argv[i];
        auto value_or = [&](const char* fallback) -> const char* {
            return i + 1 < argc ? argv[++i] : fallback;
        };
        if (flag == "--d0") parse_int(value_or("0"), config.d0);
        else if (flag == "--d1") parse_int(value_or("0"), config.d1);
        else if (flag == "--d2") parse_int(value_or("0"), config.d2);
        else if (flag == "--rank") parse_int(value_or("0"), config.rank);
        else if (flag == "--tol") config.tolerance = std::atof(value_or("0"));
        else if (flag == "--max-iter") parse_int(value_or("0"), config.max_iterations);
        else if (flag == "--inner-passes") parse_int(value_or("0"), config.inner_passes);
        else if (flag == "--seed") config.seed = static_cast<std::uint64_t>(
            std::strtoull(value_or("0"), nullptr, 10));
        else if (flag == "--scenario") config.scenario = value_or("random");
        else if (flag == "--noise") config.noise = std::atof(value_or("0"));
        else if (flag == "--check-repro") config.check_repro = true;
        else if (flag == "--strict-budget") config.strict_budget = true;
        else if (flag == "--no-balance") config.balance = false;
        else if (flag == "--verbose") config.verbose = true;
        else if (flag == "--help" || flag == "-h") {
            std::printf("usage: nn_cp_perf [--d0 N] [--d1 N] [--d2 N] [--rank R] "
                        "[--tol T] [--max-iter N] [--inner-passes N] [--seed N] "
                        "[--scenario random|structured|collinear|scale|zero|endmember|blocks] "
                        "[--noise T] [--check-repro] [--strict-budget]\n");
            return 0;
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", flag.c_str());
            return 2;
        }
    }

    Rng rng(config.seed ^ 0x517cc1b727220a95ULL);
    nncp::Factors truth = make_factors(config, rng);
    std::vector<double> tensor = make_tensor(config, truth, rng);
    const double tensor_mb = static_cast<double>(tensor.size() * sizeof(double)) / 1.0e6;
    std::printf("NN-CP perf: shape=%dx%dx%d rank=%d scenario=%s tol=%.3g max_iter=%d "
                "inner=%d seed=%llu tensor=%.1f MB rss_before=%.1f MB\n",
                config.d0, config.d1, config.d2, config.rank, config.scenario.c_str(),
                config.tolerance, config.max_iterations, config.inner_passes,
                static_cast<unsigned long long>(config.seed), tensor_mb, rss_mb());

    nncp::Options options;
    options.rank = config.rank;
    options.relative_tolerance = config.tolerance;
    options.max_iterations = config.max_iterations;
    options.inner_passes = config.inner_passes;
    options.seed = config.seed;
    options.balance_column_scales = config.balance;
    options.verbose = config.verbose;

    const auto begin = Clock::now();
    nncp::Result result = nncp::factorize_cp(
        tensor.data(), config.d0, config.d1, config.d2, options);
    const auto end = Clock::now();
    const double wall_ms =
        std::chrono::duration<double, std::milli>(end - begin).count();

    bool finite = true, nonnegative = true;
    for (const std::vector<double>* matrix : {&result.factors.mode0, &result.factors.mode1,
                                               &result.factors.mode2}) {
        for (double value : *matrix) {
            finite = finite && std::isfinite(value);
            nonnegative = nonnegative && value >= 0.0;
        }
    }
    const double verified_error = nncp::relative_reconstruction_error(
        tensor.data(), config.d0, config.d1, config.d2, result.factors);
    const double rss_after = rss_mb();
    std::printf("result: wall_ms=%.3f report_ms=%.3f iterations=%d converged=%d "
                "limit=%d stagnated=%d report_rel=%.12g verified_rel=%.12g "
                "finite=%d nonnegative=%d rss_MB=%.1f workspace_MB=%.2f backend=%s\n",
                wall_ms, result.report.elapsed_ms, result.report.iterations,
                static_cast<int>(result.report.converged),
                static_cast<int>(result.report.reached_iteration_limit),
                static_cast<int>(result.report.stagnated), result.report.relative_error,
                verified_error, static_cast<int>(finite), static_cast<int>(nonnegative),
                rss_after, result.report.workspace_bytes / 1.0e6,
                result.report.backend.c_str());
    std::printf("budget: wall_limit_ms=720 rss_limit_MB=450 wall_ratio=%.3f rss_ratio=%.3f\n",
                wall_ms / 720.0, rss_after / 450.0);

    int exit_code = (finite && nonnegative) ? 0 : 1;
    if (verified_error > std::max(config.tolerance * 1.05, 1.0e-12)) {
        std::fprintf(stderr, "accuracy check failed: verified_rel=%.12g > tol*1.05=%.12g\n",
                     verified_error, config.tolerance * 1.05);
        exit_code = 1;
    }
    if (config.strict_budget) {
        if (wall_ms > 720.0) {
            std::fprintf(stderr, "performance budget failed: wall=%.3f ms > 720 ms\n", wall_ms);
            exit_code = 1;
        }
        if (rss_after > 450.0) {
            std::fprintf(stderr, "memory budget failed: rss=%.1f MB > 450 MB\n", rss_after);
            exit_code = 1;
        }
    }

    if (config.check_repro) {
        nncp::Result second = nncp::factorize_cp(
            tensor.data(), config.d0, config.d1, config.d2, options);
        bool bitwise = true;
        double max_diff = 0.0;
        const std::vector<double>* first[3] = {&result.factors.mode0, &result.factors.mode1,
                                               &result.factors.mode2};
        const std::vector<double>* later[3] = {&second.factors.mode0, &second.factors.mode1,
                                               &second.factors.mode2};
        for (int mode = 0; mode < 3; ++mode) {
            for (std::size_t i = 0; i < first[mode]->size(); ++i) {
                max_diff = std::max(max_diff,
                                     std::fabs((*first[mode])[i] - (*later[mode])[i]));
                if (std::memcmp(&(*first[mode])[i], &(*later[mode])[i], sizeof(double)) != 0) {
                    bitwise = false;
                }
            }
        }
        std::printf("reproducibility: bitwise=%d max_abs_diff=%.3g second_rel=%.12g\n",
                    static_cast<int>(bitwise), max_diff, second.report.relative_error);
        if (!bitwise || max_diff != 0.0) exit_code = 1;
    }
    return exit_code;
}
