#include "nearest_pair.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <random>
#include <string>
#include <sys/resource.h>
#include <vector>

using namespace nearest_pair;

static double seconds() {
    return std::chrono::duration<double>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

static double rss_mib() {
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
#if defined(__APPLE__)
    return static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);
#else
    return static_cast<double>(usage.ru_maxrss) / 1024.0;
#endif
}

int main(int argc, char** argv) {
    constexpr std::size_t n = 1'000'000;
    int q = 10'000;
    double fixed_target = -1.0;
    if (argc > 1) fixed_target = std::stod(argv[1]);
    if (argc > 2) q = std::stoi(argv[2]);
    std::mt19937_64 rng(42);
    std::uniform_real_distribution<double> coord(0.0, 1000.0);
    std::uniform_real_distribution<double> target(20.0, 2000.0);

    std::vector<Point> points(n);
    for (auto& p : points) p = {coord(rng), coord(rng)};

    std::vector<Rectangle> rects(q);
    for (auto& r : rects) {
        const double cx = coord(rng);
        const double cy = coord(rng);
        double expected = fixed_target;
        if (expected <= 0.0) {
            expected = std::pow(10.0, std::uniform_real_distribution<double>(
                                                      std::log10(20.0), std::log10(2000.0))(rng));
        }
        const double half = std::sqrt(expected / 4.0);
        r = {cx - half, cy - half, cx + half, cy + half};
    }

    const double build_start = seconds();
    Engine engine(points);
    const double build = seconds() - build_start;

    QueryContext ctx;
    std::uint64_t checksum = 0;
    int answered = 0;
    const double start = seconds();
    for (const auto& r : rects) {
        auto result = engine.nearest_in_rectangle(r, ctx);
        if (result) {
            ++answered;
            checksum += static_cast<std::uint64_t>(result->first) * 1000003ULL +
                        static_cast<std::uint64_t>(result->second);
        }
    }
    const double query_time = seconds() - start;

    double baseline_time = 0.0;
    double max_error = 0.0;
    for (int i = 0; i < 32; ++i) {
        const double t = seconds();
        auto ref = brute_nearest_in_rectangle(points, rects[i]);
        baseline_time += seconds() - t;
        auto got = engine.nearest_in_rectangle(rects[i]);
        if (ref && got) {
            max_error = std::max(max_error,
                                 static_cast<double>(std::fabsl(got->distance_sq_precise -
                                                                 ref->distance_sq_precise)));
        }
    }

    QueryContext sample_ctx;
    const double sample_start = seconds();
    for (int i = 0; i < 128; ++i) {
        (void)engine.nearest_in_rectangle(rects[i], sample_ctx);
    }
    const double engine_sample = seconds() - sample_start;

    std::cout << std::fixed << std::setprecision(6);
    std::cout << "build=" << build << " query_total=" << query_time
              << " ns/query=" << query_time * 1e9 / q << " answered=" << answered
              << " rss_mib=" << rss_mib() << " engine_mem_mib="
              << engine.memory_bytes() / 1048576.0 << '\n';
    std::cout << "checksum=" << checksum << " max_error=" << std::scientific << max_error
              << std::fixed << '\n';
    std::cout << "baseline32=" << baseline_time << " engine128=" << engine_sample
              << " sample_speedup=" << (baseline_time / 32.0) / (engine_sample / 128.0)
              << " projected_baseline_q=" << baseline_time * q / 32.0
              << " e2e_speedup=" << (baseline_time * q / 32.0) / (build + query_time)
              << '\n';
    return 0;
}
