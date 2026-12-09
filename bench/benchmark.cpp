#include "wsb/weighted_segmentation.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <sys/resource.h>
#include <vector>

namespace {

std::size_t peak_rss_bytes() {
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0) {
        return 0;
    }
#if defined(__APPLE__)
    return static_cast<std::size_t>(usage.ru_maxrss);
#else
    return static_cast<std::size_t>(usage.ru_maxrss) * 1024ULL;
#endif
}

std::vector<std::pair<double, double>> make_samples(std::size_t n,
                                                   std::uint64_t seed,
                                                   const std::string& profile) {
    std::mt19937_64 rng(seed);
    std::vector<std::pair<double, double>> samples(n);
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    std::lognormal_distribution<double> log_weight(0.0, 0.8);

    for (std::size_t i = 0; i < n; ++i) {
        double x = 0.0;
        double w = 1.0;
        if (profile == "ties") {
            x = static_cast<double>(i / 64) + (unit(rng) - 0.5) * 1e-12;
            w = log_weight(rng);
        } else if (profile == "clusters") {
            const std::size_t cluster = i % 32;
            x = static_cast<double>(cluster) * 100.0 +
                (unit(rng) - 0.5) * 2.0;
            w = log_weight(rng);
        } else if (profile == "zeros") {
            x = static_cast<double>(i) + (unit(rng) - 0.5);
            w = (i % 10 == 0) ? 0.0 : log_weight(rng);
        } else if (profile == "extreme") {
            x = static_cast<double>(i) + (unit(rng) - 0.5);
            w = log_weight(rng);
        } else {
            x = static_cast<double>(i) + (unit(rng) - 0.5);
            w = log_weight(rng);
        }
        samples[i] = {x, w};
    }

    if (profile == "extreme") {
        double other_weight = 0.0;
        for (auto& sample : samples) {
            other_weight += sample.second;
        }
        const std::size_t dominant = n / 2;
        samples[dominant].second = 1.0e6 * other_weight;
    }

    std::sort(samples.begin(), samples.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    return samples;
}

void validate_result(const std::vector<double>& x,
                    const std::vector<double>& w,
                    const wsb::Result& result,
                    std::size_t k) {
    if (result.segments.size() != k) {
        throw std::runtime_error("segment count mismatch");
    }
    std::size_t expected_begin = 0;
    double previous_median = -std::numeric_limits<double>::infinity();
    double recomputed_total = 0.0;
    double max_cost_rel = 0.0;
    double max_oracle_rel = 0.0;
    std::size_t bad_segment = 0;
    for (std::size_t segment_index = 0;
         segment_index < result.segments.size(); ++segment_index) {
        const wsb::Segment& segment = result.segments[segment_index];
        if (segment.begin != expected_begin || segment.end <= segment.begin ||
            segment.end > x.size()) {
            throw std::runtime_error("invalid segment coverage");
        }
        double direct_cost = 0.0;
        double direct_compensation = 0.0;
        for (std::size_t i = segment.begin; i < segment.end; ++i) {
            const double term = w[i] * std::fabs(x[i] - segment.median);
            const double adjusted = term - direct_compensation;
            const double next = direct_cost + adjusted;
            direct_compensation = (next - direct_cost) - adjusted;
            direct_cost = next;
        }
        const double oracle_cost = wsb::weighted_segment_cost(
            x.data(), w.data(), segment.begin, segment.end);
        const double scale = std::max({1.0, std::fabs(segment.cost),
                                      std::fabs(direct_cost),
                                      std::fabs(oracle_cost)});
        const double direct_rel = std::fabs(direct_cost - segment.cost) / scale;
        const double oracle_rel = std::fabs(oracle_cost - segment.cost) / scale;
        if (direct_rel > max_cost_rel) {
            max_cost_rel = direct_rel;
            bad_segment = segment_index;
        }
        max_oracle_rel = std::max(max_oracle_rel, oracle_rel);
        if (direct_rel > 1e-10 || oracle_rel > 1e-9) {
            std::fprintf(stderr,
                         "COSTDIFF seg=%zu [%zu,%zu) median=%.17g reported=%.17g "
                         "direct=%.17g oracle=%.17g directRel=%.3e oracleRel=%.3e\n",
                         bad_segment, segment.begin, segment.end, segment.median,
                         segment.cost, direct_cost, oracle_cost, direct_rel,
                         oracle_rel);
        }
        if (segment.median < previous_median) {
            throw std::runtime_error("median order violation");
        }
        if (segment.median < x[segment.begin] - 1e-12 ||
            segment.median > x[segment.end - 1] + 1e-12) {
            throw std::runtime_error("median outside segment");
        }
        previous_median = segment.median;
        recomputed_total += direct_cost;
        expected_begin = segment.end;
    }
    if (expected_begin != x.size()) {
        throw std::runtime_error("segments do not cover all samples");
    }
    const double relative =
        std::fabs(recomputed_total - result.total_cost) /
        std::max(1.0, std::fabs(recomputed_total));
    if (relative > 1e-12) {
        throw std::runtime_error("total cost mismatch");
    }
    std::fprintf(stderr, "VALIDATE maxDirectRel=%.3e maxOracleRel=%.3e bad=%zu totalRel=%.3e\n",
                 max_cost_rel, max_oracle_rel, bad_segment, relative);
}

}  // namespace

int main(int argc, char** argv) {
    std::size_t n = argc > 1 ? std::stoull(argv[1]) : 200000;
    std::size_t k = argc > 2 ? std::stoull(argv[2]) : 128;
    std::uint64_t seed = argc > 3 ? std::stoull(argv[3]) : 1;
    std::string profile = argc > 4 ? argv[4] : "random";
    int repeats = argc > 5 ? std::atoi(argv[5]) : 3;
    std::string engine_name = argc > 6 ? argv[6] : "dcroll";

    wsb::Engine engine = wsb::Engine::divide_conquer_rolling;
    if (engine_name == "smawk") {
        engine = wsb::Engine::smawk;
    } else if (engine_name == "auto") {
        engine = wsb::Engine::auto_;
    }

    const auto samples = make_samples(n, seed, profile);
    std::vector<double> x(n), w(n);
    for (std::size_t i = 0; i < n; ++i) {
        x[i] = samples[i].first;
        w[i] = samples[i].second;
    }

    std::vector<double> timings;
    wsb::Result result;
    for (int run = 0; run < repeats; ++run) {
        wsb::Options options;
        options.engine = engine;
        result = wsb::solve_weighted_segments(x, w, k, options);
        timings.push_back(result.elapsed_ms);
    }
    validate_result(x, w, result, k);
    std::sort(timings.begin(), timings.end());
    const double min_ms = timings.front();
    const double median_ms = timings[timings.size() / 2];
    const std::size_t rss = peak_rss_bytes();

    std::printf(
        "BENCH profile=%s n=%zu k=%zu engine=%s first_ms=%.3f min_ms=%.3f "
        "median_ms=%.3f total=%.17g segments=%zu rss_bytes=%zu\n",
        profile.c_str(), n, k, engine_name.c_str(), timings.front(), min_ms,
        median_ms, result.total_cost, result.segments.size(), rss);
    std::printf("EVALS %zu\n", result.cost_evaluations);
    for (std::size_t i = 0; i < result.segments.size() && i < 8; ++i) {
        const auto& s = result.segments[i];
        std::printf("SEG %zu [%zu,%zu) median=%.17g cost=%.17g\n", i,
                    s.begin, s.end, s.median, s.cost);
    }
    if (result.segments.size() > 8) {
        const auto& s = result.segments.back();
        std::printf("SEG_LAST [%zu,%zu) median=%.17g cost=%.17g\n", s.begin,
                    s.end, s.median, s.cost);
    }
    return 0;
}
