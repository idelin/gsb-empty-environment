#include "banded/banded.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

#if defined(__APPLE__)
#include <sys/resource.h>
#endif

namespace {

using Clock = std::chrono::steady_clock;

double seconds_since(Clock::time_point t0) {
    return std::chrono::duration<double>(Clock::now() - t0).count();
}

}  // namespace

int main(int argc, char** argv) {
    int n = 500000;
    int kl = 120;
    int ku = 120;
    int nrhs = 64;
    bool estimate_condition = true;
    int positional = 0;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--no-condition") == 0) {
            estimate_condition = false;
        } else {
            const int v = std::atoi(argv[i]);
            if (positional == 0) n = v;
            else if (positional == 1) kl = v;
            else if (positional == 2) ku = v;
            else if (positional == 3) nrhs = v;
            ++positional;
        }
    }
    if (n <= 0 || kl < 0 || ku < 0 || kl >= n || ku >= n || nrhs <= 0) {
        std::fprintf(stderr, "usage: %s [n kl ku nrhs] [--no-condition]\n", argv[0]);
        return 2;
    }

    const int ld = kl + ku + 1;
    std::vector<double> ab((size_t)n * ld, 0.0);
    std::vector<double> b((size_t)n * nrhs, 0.0);

    auto t0 = Clock::now();
    for (int j = 0; j < n; ++j) {
        const double scale = std::pow(10.0, ((j * 1000003) % 13) - 6.0);
        for (int i = std::max(0, j - ku); i <= std::min(n - 1, j + kl); ++i) {
            double v = 0.02 * std::sin(0.003 * i + 0.007 * j);
            if (i == j)
                v = ((i % 5) == 0) ? 0.0 : (3.0 + 0.1 * std::cos(0.01 * i));
            ab[(size_t)j * ld + (ku + i - j)] = v * scale;
        }
        if ((j % 5) == 0 && j + 1 < n)
            ab[(size_t)j * ld + (ku + 1)] =
                4.0 * std::pow(10.0, ((j * 1000003) % 13) - 6.0);
    }
    for (size_t i = 0; i < b.size(); ++i) b[i] = std::sin(0.0001 * (double)i);
    const double gen_time = std::chrono::duration<double>(Clock::now() - t0).count();

    banded::BandMatrix matrix{n, kl, ku, ld, ab.data()};
    banded::Options options;
    options.estimate_condition = estimate_condition;

    banded::Factorization factor;
    const auto tf0 = Clock::now();
    auto status = factor.factorize_in_place(matrix, options);
    const double factor_time = seconds_since(tf0);
    if (status != banded::Status::ok) {
        std::fprintf(stderr, "factorization failed: %s\n",
                     banded::status_message(status));
        return 1;
    }

    banded::Diagnostics diagnostics;
    const auto ts0 = Clock::now();
    status = factor.solve(b.data(), nrhs, nrhs, &diagnostics);
    const double solve_time = seconds_since(ts0);
    if (status != banded::Status::ok) {
        std::fprintf(stderr, "solve failed: %s\n", banded::status_message(status));
        return 1;
    }

    std::printf(
        "n=%d kl=%d ku=%d nrhs=%d generation=%.3fs factor=%.3fs solve+diagnostics=%.3fs total=%.3fs\n",
        n, kl, ku, nrhs, gen_time, factor_time, solve_time, factor_time + solve_time);
    std::printf("log|det|=%.12g det_sign=%d norm1(A)=%.6g cond1=%.6g\n",
                diagnostics.log_abs_det, diagnostics.det_sign, diagnostics.norm1_A,
                diagnostics.cond1_estimate);
    std::printf("workspace=%.1f MiB condition_solves=%d residual_checked=%d\n",
                (double)diagnostics.workspace_bytes / (1024.0 * 1024.0),
                diagnostics.condition_solves, diagnostics.residual_checked ? 1 : 0);
#if defined(__APPLE__)
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0)
        std::printf("peak_rss=%.1f MiB\n",
                    (double)usage.ru_maxrss / (1024.0 * 1024.0));
#endif
    return 0;
}
