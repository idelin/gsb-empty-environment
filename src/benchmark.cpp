#include "wd/weighted_disk.hpp"

#include <sys/resource.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace wd {
namespace {

using Clock = std::chrono::steady_clock;

constexpr double kPiForBench = 3.14159265358979323846;
constexpr double kTwoPiForBench = 2.0 * kPiForBench;

double elapsed_ms(Clock::time_point begin, Clock::time_point end) {
    return std::chrono::duration<double, std::milli>(end - begin).count();
}

double peak_rss_mb() {
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) != 0) return 0.0;
#if defined(__APPLE__)
    return static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);
#else
    return static_cast<double>(usage.ru_maxrss) / 1024.0;
#endif
}

std::uint64_t splitmix64(std::uint64_t& state) {
    std::uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

double random_double(std::uint64_t& state, double low, double high) {
    const double unit = static_cast<double>(splitmix64(state) >> 11) *
                        (1.0 / 9007199254740992.0);
    return low + (high - low) * unit;
}

double random_gaussian(std::uint64_t& state) {
    const double u = std::max(1e-300, random_double(state, 0.0, 1.0));
    const double v = random_double(state, 0.0, 1.0);
    return std::sqrt(-2.0 * std::log(u)) * std::cos(2.0 * kPiForBench * v);
}

struct GeneratedData {
    std::vector<Point> points;
    std::vector<double> radii;
};

GeneratedData generate_synthetic(int point_count, int radius_count,
                                 unsigned seed) {
    std::uint64_t state = static_cast<std::uint64_t>(seed) *
                           0x9e3779b97f4a7c15ULL + 0x123456789abcdef0ULL;
    GeneratedData data;
    data.radii.resize(radius_count);
    for (int i = 0; i < radius_count; ++i) {
        data.radii[i] = 0.05 * std::pow(1.06, static_cast<double>(i));
    }

    constexpr int kClusters = 12;
    constexpr int kDuplicateCoordsPerCluster = 900;
    constexpr int kRingPointsPerRing = 3000;
    const int ring_indices[] = {12, 30, 55, 82, 105};
    const double shift_x = 1'234'567'890.0;
    const double shift_y = 987'654'321.0;

    std::vector<double> center_x(kClusters);
    std::vector<double> center_y(kClusters);
    for (int c = 0; c < kClusters; ++c) {
        const double grid_x = static_cast<double>(c % 4 - 1.5) * 260.0;
        const double grid_y = static_cast<double>(c / 4 - 1) * 260.0;
        center_x[c] = shift_x + grid_x + random_double(state, -25.0, 25.0);
        center_y[c] = shift_y + grid_y + random_double(state, -25.0, 25.0);
    }

    data.points.reserve(point_count);
    auto add_point = [&](double x, double y, double weight) {
        data.points.push_back({x, y, weight});
    };

    for (int c = 0; c < kClusters; ++c) {
        add_point(center_x[c], center_y[c],
                  1000.0 + random_double(state, 0.0, 100.0));

        for (int k = 0; k < kDuplicateCoordsPerCluster; ++k) {
            const double x = center_x[c] + random_double(state, -7.0, 7.0);
            const double y = center_y[c] + random_double(state, -7.0, 7.0);
            const int repeats = 8 + static_cast<int>(splitmix64(state) % 19);
            for (int r = 0; r < repeats; ++r) {
                add_point(x, y, random_double(state, 0.25, 120.0));
            }
        }

        for (int ring_index : ring_indices) {
            if (ring_index >= radius_count) continue;
            const double radius = data.radii[ring_index];
            for (int k = 0; k < kRingPointsPerRing; ++k) {
                const double angle = kTwoPiForBench * static_cast<double>(k) /
                                     static_cast<double>(kRingPointsPerRing);
                const double x = center_x[c] + radius * std::cos(angle);
                const double y = center_y[c] + radius * std::sin(angle);
                add_point(x, y, random_double(state, 10.0, 100.0));
            }
        }
    }

    int cluster_cursor = 0;
    while (static_cast<int>(data.points.size()) < point_count) {
        const int c = cluster_cursor++ % kClusters;
        const double scale = 2.5 + static_cast<double>(c % 4);
        const double x = center_x[c] + random_gaussian(state) * scale;
        const double y = center_y[c] + random_gaussian(state) * scale;
        add_point(x, y, random_double(state, 0.1, 80.0));
    }
    data.points.resize(point_count);
    return data;
}

}  // namespace

int run_benchmark(int point_count, int radius_count, unsigned seed, bool check) {
    const auto generation_begin = Clock::now();
    GeneratedData data = generate_synthetic(point_count, radius_count, seed);
    const double generation_ms = elapsed_ms(generation_begin, Clock::now());

    if (const char* dump_path = std::getenv("WD_BENCH_DUMP_INPUT")) {
        std::ofstream dump(dump_path);
        if (dump) {
            dump << data.points.size() << ' ' << data.radii.size() << '\n';
            dump << std::setprecision(17);
            for (const Point& point : data.points) {
                dump << point.x << ' ' << point.y << ' ' << point.weight << '\n';
            }
            for (double radius : data.radii) dump << radius << '\n';
        }
    }

    SolveOptions options;
    options.relative_tolerance = 1e-13L;
    options.keep_indices = false;

    const auto index_begin = Clock::now();
    BatchSolver solver(data.points, options);
    const double index_ms = elapsed_ms(index_begin, Clock::now());

    const auto solve_begin = Clock::now();
    std::vector<DiskResult> results;
    results.reserve(data.radii.size());
    std::vector<double> per_radius_ms;
    per_radius_ms.reserve(data.radii.size());
    const bool verbose = std::getenv("WD_BENCH_VERBOSE") != nullptr;
    for (std::size_t i = 0; i < data.radii.size(); ++i) {
        const auto begin = Clock::now();
        results.push_back(solver.solve(data.radii[i]));
        const double ms = elapsed_ms(begin, Clock::now());
        per_radius_ms.push_back(ms);
        if (verbose) {
            std::cerr << "WD_RADIUS " << i << " R=" << data.radii[i]
                      << " ms=" << ms << " weight="
                      << static_cast<double>(results[i].weight)
                      << " count=" << results[i].point_count << '\n';
        }
    }
    const double solve_ms = elapsed_ms(solve_begin, Clock::now());

    double verify_ms = 0.0;
    double worst_excess = 0.0;
    int invalid = 0;
    double max_weight_error = 0.0;
    if (check) {
        const auto verify_begin = Clock::now();
        for (std::size_t i = 0; i < results.size(); ++i) {
            const DiskResult& result = results[i];
            VerificationReport report = verify_disk(
                data.points, data.radii[i], result.center_x, result.center_y,
                result.weight, result.point_count);
            worst_excess = std::max(worst_excess, std::abs(report.max_excess));
            if (!report.valid || report.recomputed_count != result.point_count) {
                ++invalid;
            }
            const double reported = static_cast<double>(result.weight);
            const double recomputed = report.recomputed_weight;
            const double denominator = std::max(1.0, std::max(std::abs(reported),
                                                             std::abs(recomputed)));
            max_weight_error = std::max(max_weight_error,
                                        std::abs(reported - recomputed) / denominator);
        }
        verify_ms = elapsed_ms(verify_begin, Clock::now());
    }

    std::cout << std::setprecision(17) << "WD_BENCH_JSON {\n";
    std::cout << "  \"point_count\": " << point_count << ",\n";
    std::cout << "  \"radius_count\": " << radius_count << ",\n";
    std::cout << "  \"seed\": " << seed << ",\n";
    std::cout << "  \"generated_points\": " << data.points.size() << ",\n";
    std::cout << "  \"generation_ms\": " << generation_ms << ",\n";
    std::cout << "  \"index_ms\": " << index_ms << ",\n";
    std::cout << "  \"solve_ms\": " << solve_ms << ",\n";
    std::cout << "  \"per_radius_ms\": [";
    for (std::size_t i = 0; i < per_radius_ms.size(); ++i) {
        std::cout << per_radius_ms[i] << (i + 1 == per_radius_ms.size() ? "" : ", ");
    }
    std::cout << "],\n";
    std::cout << "  \"verify_ms\": " << verify_ms << ",\n";
    std::cout << "  \"peak_rss_mb\": " << peak_rss_mb() << ",\n";
    std::cout << "  \"invalid_results\": " << invalid << ",\n";
    std::cout << "  \"worst_abs_distance_excess\": " << worst_excess << ",\n";
    std::cout << "  \"max_weight_recompute_rel_error\": " << max_weight_error << ",\n";
    std::cout << "  \"results\": [\n";
    for (std::size_t i = 0; i < results.size(); ++i) {
        const DiskResult& result = results[i];
        std::cout << "    {\"radius\": " << data.radii[i]
                  << ", \"cx\": " << result.center_x
                  << ", \"cy\": " << result.center_y
                  << ", \"weight\": " << static_cast<double>(result.weight)
                  << ", \"count\": " << result.point_count << "}"
                  << (i + 1 == results.size() ? "\n" : ",\n");
    }
    std::cout << "  ]\n}\n";
    std::cerr << "WD_BENCH summary n=" << point_count << " q=" << radius_count
              << " solve_ms=" << solve_ms << " verify_ms=" << verify_ms
              << " rss_mb=" << peak_rss_mb() << " invalid=" << invalid
              << " worst_excess=" << worst_excess << '\n';
    return invalid == 0 ? 0 : 2;
}

}  // namespace wd
