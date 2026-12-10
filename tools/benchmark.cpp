#include "nearest_pair.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iomanip>
#include <iostream>
#include <random>
#include <string>
#include <sys/resource.h>
#include <vector>

using namespace nearest_pair;

namespace {

double now_seconds() {
    return std::chrono::duration<double>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

double peak_rss_mib() {
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) != 0) return -1.0;
#if defined(__APPLE__)
    return static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);
#else
    return static_cast<double>(usage.ru_maxrss) / 1024.0;
#endif
}

double log_uniform(std::mt19937_64& rng, double low, double high) {
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    const double u = unit(rng);
    return std::exp(std::log(low) + u * (std::log(high) - std::log(low)));
}

struct Config {
    std::size_t point_count = 1'000'000;
    int query_count = 10'000;
    std::size_t top_k = 64;
    std::uint64_t seed = 20261211ULL;
    int baseline_count = 128;
};

struct GeneratedData {
    std::vector<Point> points;
    std::vector<Point> duplicate_centers;
    std::vector<Point> cluster_centers;
};

void print_usage(const char* executable) {
    std::cout << "Usage: " << executable
              << " [--n N] [--queries Q] [--k K] [--seed S] "
                 "[--baseline B] [--quick]\n";
}

GeneratedData generate_data(const Config& config, std::mt19937_64& rng) {
    GeneratedData data;
    data.points.reserve(config.point_count);
    std::vector<Point>& points = data.points;

    std::uniform_real_distribution<double> main_coordinate(0.0, 1000.0);
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    std::uniform_real_distribution<double> extreme_coordinate(-1.0e12, 1.0e12);

    const std::size_t duplicate_points = config.point_count * 35 / 100;
    const std::size_t duplicate_sites =
        std::max<std::size_t>(1, std::min(duplicate_points, duplicate_points / 64));
    data.duplicate_centers.resize(duplicate_sites);
    for (Point& center : data.duplicate_centers) {
        center = {main_coordinate(rng), main_coordinate(rng)};
    }
    for (std::size_t i = 0; i < duplicate_points; ++i) {
        points.push_back(data.duplicate_centers[i % duplicate_sites]);
    }

    const std::size_t cluster_points = config.point_count * 35 / 100;
    const std::size_t cluster_count =
        std::max<std::size_t>(1, std::min(cluster_points, cluster_points / 90));
    data.cluster_centers.resize(cluster_count);
    std::vector<double> cluster_scales(cluster_count);
    for (std::size_t i = 0; i < cluster_count; ++i) {
        data.cluster_centers[i] = {main_coordinate(rng), main_coordinate(rng)};
        cluster_scales[i] = log_uniform(rng, 1.0e-4, 8.0);
    }
    for (std::size_t i = 0; i < cluster_points; ++i) {
        const std::size_t cluster = rng() % cluster_count;
        const double scale = cluster_scales[cluster];
        if (unit(rng) < 0.18) {
            points.push_back(data.cluster_centers[cluster]);
        } else {
            points.push_back({data.cluster_centers[cluster].x +
                                  (unit(rng) * 2.0 - 1.0) * scale,
                              data.cluster_centers[cluster].y +
                                  (unit(rng) * 2.0 - 1.0) * scale});
        }
    }

    const std::size_t uniform_points = config.point_count * 20 / 100;
    for (std::size_t i = 0; i < uniform_points; ++i) {
        points.push_back({main_coordinate(rng), main_coordinate(rng)});
    }

    while (points.size() < config.point_count) {
        const int kind = static_cast<int>(rng() % 3);
        if (kind == 0) {
            points.push_back({extreme_coordinate(rng), extreme_coordinate(rng)});
        } else if (kind == 1) {
            const double magnitude = std::pow(10.0, unit(rng) * 300.0);
            const double sign_x = unit(rng) < 0.5 ? -1.0 : 1.0;
            const double sign_y = unit(rng) < 0.5 ? -1.0 : 1.0;
            points.push_back({sign_x * magnitude, sign_y * magnitude});
        } else {
            const double magnitude = std::pow(10.0, 6.0 + unit(rng) * 20.0);
            points.push_back({(unit(rng) < 0.5 ? -1.0 : 1.0) * magnitude,
                              (unit(rng) < 0.5 ? -1.0 : 1.0) * magnitude});
        }
    }

    return data;
}

std::vector<Rectangle> generate_queries(const Config& config,
                                        const std::vector<Point>& duplicate_centers,
                                        const std::vector<Point>& cluster_centers,
                                        std::mt19937_64& rng) {
    std::vector<Rectangle> queries;
    queries.reserve(static_cast<std::size_t>(config.query_count));
    std::uniform_real_distribution<double> main_coordinate(0.0, 1000.0);
    std::uniform_real_distribution<double> unit(0.0, 1.0);

    for (int query = 0; query < config.query_count; ++query) {
        const double choice = unit(rng);
        if (choice < 0.42 && !duplicate_centers.empty()) {
            const Point center = duplicate_centers[rng() % duplicate_centers.size()];
            const double half_width = unit(rng) < 0.1 ? 0.0 : log_uniform(rng, 1.0e-9, 2.0);
            queries.push_back({center.x - half_width, center.y - half_width,
                               center.x + half_width, center.y + half_width});
        } else if (choice < 0.82 && !cluster_centers.empty()) {
            const Point center = cluster_centers[rng() % cluster_centers.size()];
            const double half_width = unit(rng) < 0.05 ? 0.0 : log_uniform(rng, 0.05, 25.0);
            queries.push_back({center.x - half_width, center.y - half_width,
                               center.x + half_width, center.y + half_width});
        } else {
            const double center_x = main_coordinate(rng);
            const double center_y = main_coordinate(rng);
            const double half_x = log_uniform(rng, 0.5, 40.0);
            const double half_y = log_uniform(rng, 0.5, 40.0);
            queries.push_back({center_x - half_x, center_y - half_y,
                               center_x + half_x, center_y + half_y});
        }
    }

    std::shuffle(queries.begin(), queries.end(), rng);
    return queries;
}

std::uint64_t checksum_of(const std::vector<std::optional<PairResult>>& results) {
    std::uint64_t checksum = 0;
    for (const auto& result : results) {
        if (!result.has_value()) continue;
        checksum ^= std::hash<double>{}(result->distance_sq) +
                   static_cast<std::uint64_t>(result->first) * 1'000'003ULL +
                   static_cast<std::uint64_t>(result->second) * 9'999'937ULL +
                   0x9e3779b97f4a7c15ULL;
    }
    return checksum;
}

}  // namespace

int main(int argc, char** argv) {
    Config config;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--help" || argument == "-h") {
            print_usage(argv[0]);
            return 0;
        } else if (argument == "--n" && i + 1 < argc) {
            config.point_count = std::stoull(argv[++i]);
        } else if (argument == "--queries" && i + 1 < argc) {
            config.query_count = std::stoi(argv[++i]);
        } else if (argument == "--k" && i + 1 < argc) {
            config.top_k = std::stoull(argv[++i]);
        } else if (argument == "--seed" && i + 1 < argc) {
            config.seed = std::stoull(argv[++i]);
        } else if (argument == "--baseline" && i + 1 < argc) {
            config.baseline_count = std::stoi(argv[++i]);
        } else if (argument == "--quick") {
            config.point_count = 100'000;
            config.query_count = 1'000;
            config.top_k = 16;
            config.baseline_count = 32;
        } else {
            std::cerr << "Unknown or incomplete argument: " << argument << '\n';
            print_usage(argv[0]);
            return 2;
        }
    }

    std::mt19937_64 rng(config.seed);
    const double generation_start = now_seconds();
    GeneratedData generated = generate_data(config, rng);
    std::vector<Point> points = std::move(generated.points);
    const double generation_seconds = now_seconds() - generation_start;

    const double query_generation_start = now_seconds();
    std::vector<Rectangle> queries =
        generate_queries(config, generated.duplicate_centers, generated.cluster_centers, rng);
    const double query_generation_seconds = now_seconds() - query_generation_start;

    std::cout << "=== nearest_pair stress benchmark ===\n";
    std::cout << "points=" << points.size() << " queries=" << queries.size()
              << " top_k=" << config.top_k << " seed=" << config.seed << '\n';
    std::cout << "generation_seconds=" << generation_seconds << '\n';
    std::cout << "query_generation_seconds=" << query_generation_seconds << '\n';
    std::cout << "peak_rss_mib_after_generation=" << peak_rss_mib() << '\n';

    const double build_start = now_seconds();
    Engine engine(points);
    const double build_seconds = now_seconds() - build_start;
    std::cout << "build_seconds=" << build_seconds << '\n';
    std::cout << "engine_memory_mib="
              << static_cast<double>(engine.memory_bytes()) / (1024.0 * 1024.0) << '\n';
    std::cout << "peak_rss_mib_after_build=" << peak_rss_mib() << '\n';

    const auto global = engine.nearest();
    if (global.has_value()) {
        std::cout << "global_nearest_sq=" << std::setprecision(17)
                  << static_cast<long double>(global->distance_sq_precise)
                  << " pair=(" << global->first << ',' << global->second << ")\n";
    }

    const double topk_start = now_seconds();
    std::vector<PairResult> top_pairs = engine.top_k(config.top_k);
    const double topk_seconds = now_seconds() - topk_start;
    std::cout << "top_k_count=" << top_pairs.size() << " topk_seconds=" << topk_seconds << '\n';
    if (!top_pairs.empty()) {
        std::cout << "top1_sq=" << std::setprecision(17)
                  << static_cast<long double>(top_pairs.front().distance_sq_precise)
                  << " pair=(" << top_pairs.front().first << ','
                  << top_pairs.front().second << ")\n";
    }

    std::vector<std::optional<PairResult>> results(queries.size());
    QueryContext query_context;
    int answered = 0;
    const double query_start = now_seconds();
    for (std::size_t i = 0; i < queries.size(); ++i) {
        results[i] = engine.nearest_in_rectangle(queries[i], query_context);
        if (results[i].has_value()) ++answered;
    }
    const double query_seconds = now_seconds() - query_start;
    const std::uint64_t checksum = checksum_of(results);
    std::cout << "query_seconds=" << query_seconds << '\n';
    std::cout << "query_ns_per_query="
              << query_seconds * 1.0e9 / static_cast<double>(queries.size()) << '\n';
    std::cout << "answered_queries=" << answered << '/' << queries.size() << '\n';
    std::cout << "result_checksum=" << checksum << '\n';
    std::cout << "peak_rss_mib_after_queries=" << peak_rss_mib() << '\n';

    const int baseline_count =
        std::min(config.baseline_count, static_cast<int>(queries.size()));
    double baseline_seconds = 0.0;
    double max_abs_error = 0.0;
    int checked_queries = 0;
    int verified_pair_queries = 0;
    int matched_empty_queries = 0;
    int correctness_failures = 0;
    for (int i = 0; i < baseline_count; ++i) {
        const double start = now_seconds();
        const auto reference = brute_nearest_in_rectangle(points, queries[static_cast<std::size_t>(i)]);
        baseline_seconds += now_seconds() - start;
        const auto& actual = results[static_cast<std::size_t>(i)];
        if (actual.has_value() != reference.has_value()) {
            ++correctness_failures;
            continue;
        }
        ++checked_queries;
        if (actual.has_value() && reference.has_value()) {
            const double error = static_cast<double>(std::fabsl(
                actual->distance_sq_precise - reference->distance_sq_precise));
            max_abs_error = std::max(max_abs_error, error);
            ++verified_pair_queries;
            if (error > 1.0e-10) ++correctness_failures;
        } else {
            ++matched_empty_queries;
        }
    }

    QueryContext sample_context;
    const double engine_sample_start = now_seconds();
    for (int i = 0; i < baseline_count; ++i) {
        (void)engine.nearest_in_rectangle(queries[static_cast<std::size_t>(i)],
                                          sample_context);
    }
    const double engine_sample_seconds = now_seconds() - engine_sample_start;
    const double measured_speedup =
        baseline_seconds / std::max(engine_sample_seconds, 1.0e-12);
    const double projected_baseline_full_seconds =
        baseline_seconds * static_cast<double>(queries.size()) / baseline_count;
    const double end_to_end_speedup =
        projected_baseline_full_seconds / (build_seconds + query_seconds);
    const double peak_rss = peak_rss_mib();

    std::cout << "--- verification and baseline ---\n";
    std::cout << "checked_queries=" << checked_queries
              << " verified_pair_queries=" << verified_pair_queries
              << " matched_empty_queries=" << matched_empty_queries
              << " correctness_failures="
              << correctness_failures << '\n';
    std::cout << "max_abs_distance_error=" << std::scientific << max_abs_error
              << std::defaultfloat << '\n';
    std::cout << "baseline_sample_seconds=" << baseline_seconds << '\n';
    std::cout << "engine_sample_seconds=" << engine_sample_seconds << '\n';
    std::cout << "measured_sample_speedup=" << measured_speedup << '\n';
    std::cout << "projected_baseline_full_seconds=" << projected_baseline_full_seconds << '\n';
    std::cout << "end_to_end_speedup_including_build=" << end_to_end_speedup << '\n';
    std::cout << "peak_rss_mib=" << peak_rss << '\n';

    const double projected_query_speedup =
        projected_baseline_full_seconds / std::max(query_seconds, 1.0e-12);
    const bool query_speedup_ok =
        measured_speedup >= 35.0 && projected_query_speedup >= 35.0;
    const bool memory_ok = peak_rss <= 400.0;
    const bool accuracy_ok = correctness_failures == 0 && max_abs_error <= 1.0e-10;
    std::cout << "projected_query_speedup=" << projected_query_speedup << '\n';
    std::cout << "acceptance_query_speedup_35=" << (query_speedup_ok ? "PASS" : "FAIL") << '\n';
    std::cout << "informational_end_to_end_speedup_incl_build=" << end_to_end_speedup << '\n';
    std::cout << "acceptance_memory_400mib=" << (memory_ok ? "PASS" : "FAIL") << '\n';
    std::cout << "acceptance_accuracy_1e-10=" << (accuracy_ok ? "PASS" : "FAIL") << '\n';

    return (query_speedup_ok && memory_ok && accuracy_ok) ? 0 : 1;
}
