#include "gsm/geometric_median.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <sys/resource.h>
#include <sys/types.h>
#endif

namespace {

using Clock = std::chrono::steady_clock;

double elapsed_ms(Clock::time_point start, Clock::time_point finish) {
    return std::chrono::duration<double, std::milli>(finish - start).count();
}

long double max_rss_bytes() {
#if defined(__APPLE__)
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        return static_cast<long double>(usage.ru_maxrss);
    }
#elif defined(__linux__)
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        return static_cast<long double>(usage.ru_maxrss) * 1024.0L;
    }
#endif
    return -1.0L;
}

std::vector<gsm::Point> make_cluster(std::uint64_t seed, std::size_t n,
                                    int mode, int group_index) {
    std::mt19937_64 rng(seed);
    std::normal_distribution<double> normal(0.0, 1.0);
    std::uniform_real_distribution<double> uniform(-1.0, 1.0);
    std::uniform_real_distribution<double> positive(0.1, 2.0);

    std::vector<gsm::Point> points(n);
    constexpr double shift_x = 1.0e9;
    constexpr double shift_y = -2.0e9;

    for (std::size_t i = 0; i < n; ++i) {
        double x = 0.0;
        double y = 0.0;
        double weight = 1.0;

    const int effective_mode = (mode == 5) ? group_index % 5 : mode;
    switch (effective_mode) {
            case 1: {
                const double t = static_cast<double>(i);
                x = shift_x + t;
                y = shift_y + 3.0 * t;
                weight = positive(rng);
                break;
            }
            case 2: {
                x = uniform(rng) * 10.0;
                y = uniform(rng) * 10.0;
                weight = std::max(0.0, normal(rng) + 1.0);
                if (i == n / 2) {
                    x = 0.0;
                    y = 0.0;
                    weight = 1.0e6;
                }
                break;
            }
            case 3: {
                x = uniform(rng) * 1.0e5 + shift_x;
                y = uniform(rng) * 1.0e5 + shift_y;
                weight = std::pow(10.0, uniform(rng) * 4.0);
                break;
            }
            case 4: {
                const double t = static_cast<double>(i % 2000 - 1000);
                x = t;
                y = 0.0;
                weight = 1.0;
                if (i == n / 2) {
                    x = 0.0;
                    y = 0.0;
                    weight = 1000.0;
                }
                break;
            }
            case 0:
            default: {
                x = uniform(rng) * 10.0;
                y = uniform(rng) * 10.0;
                weight = std::max(0.0, normal(rng) + 1.0);
                break;
            }
        }

        points[i] = {x, y, weight};
    }
    return points;
}

gsm::Result naive_weiszfeld(const std::vector<gsm::Point>& points,
                            int max_iterations, double tolerance) {
    double x = points[0].x;
    double y = points[0].y;
    int iterations = 0;

    for (; iterations < max_iterations; ++iterations) {
        double numerator_x = 0.0;
        double numerator_y = 0.0;
        double denominator = 0.0;

        for (const gsm::Point& point : points) {
            const double dx = point.x - x;
            const double dy = point.y - y;
            const double distance = std::sqrt(dx * dx + dy * dy);
            if (distance == 0.0) {
                continue;
            }
            const double inverse_weight = point.weight / distance;
            numerator_x += inverse_weight * point.x;
            numerator_y += inverse_weight * point.y;
            denominator += inverse_weight;
        }

        if (denominator == 0.0) {
            break;
        }
        const double next_x = numerator_x / denominator;
        const double next_y = numerator_y / denominator;
        const double move = std::hypot(next_x - x, next_y - y);
        x = next_x;
        y = next_y;
        if (move < tolerance) {
            ++iterations;
            break;
        }
    }

    return {x, y,
            gsm::GeometricMedianSolver::weighted_objective(
                    std::span<const gsm::Point>{points.data(), points.size()},
                    x, y),
            0.0, iterations, gsm::Status::Ok, false, false};
}

}  // namespace

int main(int argc, char** argv) {
    int groups = argc > 1 ? std::atoi(argv[1]) : 16;
    std::size_t points_per_group =
            argc > 2 ? static_cast<std::size_t>(std::atoll(argv[2]))
                     : 100000;
    int mode = argc > 3 ? std::atoi(argv[3]) : 0;
    int baseline_groups = argc > 4 ? std::atoi(argv[4]) : 4;
    int baseline_iterations = argc > 5 ? std::atoi(argv[5]) : 300;

    if (groups <= 0 || points_per_group == 0) {
        std::cerr << "usage: bench_gsm [groups] [points-per-group] [mode 0-5] "
                     "[baseline-groups, -1=all] [baseline-iterations]\n"
                     "mode 5 rotates all stress scenarios by group\n";
        return 2;
    }

    std::vector<std::vector<gsm::Point>> workload;
    workload.reserve(static_cast<std::size_t>(groups));
    for (int group = 0; group < groups; ++group) {
        workload.push_back(make_cluster(
                0x51A7EULL + static_cast<std::uint64_t>(group) * 0x9E3779B97F4A7C15ULL,
                points_per_group, mode, group));
    }

    gsm::GeometricMedianSolver solver(points_per_group);
    gsm::Options options;
    options.max_newton_iterations = 20;

    volatile double sink = 0.0;
    {
        gsm::Result warm = solver.solve(workload.front(), options);
        sink = warm.x + warm.y + warm.objective;
    }

    std::vector<gsm::Result> results;
    results.reserve(static_cast<std::size_t>(groups));
    const Clock::time_point start = Clock::now();
    for (int group = 0; group < groups; ++group) {
        results.push_back(solver.solve(workload[static_cast<std::size_t>(group)],
                                        options));
    }
    const Clock::time_point finish = Clock::now();
    const double optimized_ms = elapsed_ms(start, finish);

    double checksum = 0.0;
    int not_ok = 0;
    int active = 0;
    int collinear = 0;
    int total_iterations = 0;
    for (std::size_t result_index = 0; result_index < results.size();
         ++result_index) {
        const gsm::Result& result = results[result_index];
        checksum += result.x + result.y + result.objective;
        total_iterations += result.iterations;
        active += result.active_sample ? 1 : 0;
        collinear += result.collinear ? 1 : 0;
        if (result.status != gsm::Status::Ok) {
            ++not_ok;
        }
        if (std::getenv("GSM_BENCH_VERBOSE") != nullptr) {
            std::cerr << "group " << result_index
                      << " iterations=" << result.iterations
                      << " status=" << gsm::status_name(result.status)
                      << " active=" << result.active_sample
                      << " collinear=" << result.collinear
                      << " kkt=" << result.kkt_residual << '\n';
        }
    }
    sink += checksum;

    const double input_bytes =
            static_cast<double>(groups) *
            static_cast<double>(points_per_group) * sizeof(gsm::Point);
    const double solver_bytes =
            static_cast<double>(solver.working_memory_bytes());
    const long double rss_bytes = max_rss_bytes();

    std::cout << std::fixed << std::setprecision(6);
    std::cout << "GSM_BENCH mode=" << mode << " groups=" << groups
              << " n=" << points_per_group << '\n';
    std::cout << "optimized_total_ms=" << optimized_ms
              << " optimized_per_group_ms=" << optimized_ms / groups
              << " scans_per_group="
              << static_cast<double>(total_iterations) / groups << '\n';
    std::cout << "status_not_ok=" << not_ok << " active_groups=" << active
              << " collinear_groups=" << collinear << '\n';
    std::cout << "solver_working_mb=" << solver_bytes / (1024.0 * 1024.0)
              << " input_mb=" << input_bytes / (1024.0 * 1024.0)
              << " max_rss_mb=" << static_cast<double>(rss_bytes) /
                                      (1024.0 * 1024.0)
              << '\n';
    std::cout << "checksum=" << std::setprecision(12) << checksum
              << " sink=" << sink << '\n';

    if (baseline_groups != 0) {
        const int compared = baseline_groups < 0
                                     ? groups
                                     : std::min(groups, baseline_groups);
        double baseline_checksum = 0.0;
        const Clock::time_point baseline_start = Clock::now();
        int baseline_iteration_sum = 0;
        for (int group = 0; group < compared; ++group) {
            gsm::Result baseline = naive_weiszfeld(
                    workload[static_cast<std::size_t>(group)],
                    baseline_iterations, 1.0e-12);
            baseline_checksum += baseline.x + baseline.y + baseline.objective;
            baseline_iteration_sum += baseline.iterations;
        }
        const Clock::time_point baseline_finish = Clock::now();
        const double baseline_ms = elapsed_ms(baseline_start, baseline_finish);
        const double baseline_per_group_ms = baseline_ms / compared;
        const double optimized_per_group_for_compare =
                optimized_ms / groups;
        const double speedup =
                baseline_per_group_ms / optimized_per_group_for_compare;
        std::cout << std::fixed << std::setprecision(6);
        std::cout << "baseline_compared_groups=" << compared
                  << " baseline_max_iterations=" << baseline_iterations
                  << " baseline_total_ms=" << baseline_ms
                  << " baseline_per_group_ms=" << baseline_per_group_ms
                  << " baseline_scans_per_group="
                  << static_cast<double>(baseline_iteration_sum) / compared
                  << '\n';
        std::cout << "speedup_per_group=" << speedup
                  << " baseline_checksum=" << std::setprecision(12)
                  << baseline_checksum << '\n';
    }

    return not_ok == 0 ? 0 : 1;
}
