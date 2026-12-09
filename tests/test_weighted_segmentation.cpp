#include "wsb/weighted_segmentation.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const std::string& message) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "CHECK FAILED: %s\n", message.c_str());
    }
}

bool close_enough(double actual, double expected, double relative_tolerance) {
    const double scale = std::max({1.0, std::fabs(actual), std::fabs(expected)});
    return std::fabs(actual - expected) <= relative_tolerance * scale;
}

struct BruteResult {
    double cost;
    std::vector<std::size_t> boundaries;
};

BruteResult brute_force(const std::vector<double>& x,
                        const std::vector<double>& w,
                        std::size_t k) {
    const std::size_t n = x.size();
    std::vector<std::vector<double>> cost(n + 1,
                                         std::vector<double>(n + 1, 0.0));
    for (std::size_t l = 0; l < n; ++l) {
        for (std::size_t r = l + 1; r <= n; ++r) {
            cost[l][r] = wsb::weighted_segment_cost(x.data(), w.data(), l, r);
        }
    }

    const double inf = std::numeric_limits<double>::infinity();
    std::vector<std::vector<double>> dp(k + 1,
                                      std::vector<double>(n + 1, inf));
    std::vector<std::vector<std::size_t>> parent(
        k + 1, std::vector<std::size_t>(n + 1, 0));
    dp[0][0] = 0.0;

    for (std::size_t segments = 1; segments <= k; ++segments) {
        for (std::size_t end = segments; end <= n; ++end) {
            for (std::size_t begin = segments - 1; begin < end; ++begin) {
                if (!std::isfinite(dp[segments - 1][begin])) {
                    continue;
                }
                const double candidate =
                    dp[segments - 1][begin] + cost[begin][end];
                if (candidate < dp[segments][end]) {
                    dp[segments][end] = candidate;
                    parent[segments][end] = begin;
                }
            }
        }
    }

    std::vector<std::size_t> boundaries;
    std::size_t end = n;
    for (std::size_t segments = k; segments >= 1; --segments) {
        boundaries.push_back(parent[segments][end]);
        end = parent[segments][end];
    }
    std::reverse(boundaries.begin(), boundaries.end());
    boundaries.push_back(n);
    return {dp[k][n], boundaries};
}

void validate_output(const std::vector<double>& x,
                     const std::vector<double>& w,
                     const wsb::Result& result,
                     std::size_t k,
                     double optimal_cost) {
    check(result.segments.size() == k, "exact K segments");
    check(result.segments.size() == k, "result segment count");
    std::size_t expected_begin = 0;
    double previous_median = -std::numeric_limits<double>::infinity();
    double recomputed_total = 0.0;
    for (std::size_t i = 0; i < result.segments.size(); ++i) {
        const auto& segment = result.segments[i];
        check(segment.begin == expected_begin, "seamless segment start");
        check(segment.end > segment.begin, "non-empty segment");
        check(segment.end <= x.size(), "segment end in range");
        check(segment.median >= previous_median, "monotone medians");
        check(segment.median >= x[segment.begin] - 1e-12, "median lower bound");
        check(segment.median <= x[segment.end - 1] + 1e-12,
              "median upper bound");
        const double exact = wsb::weighted_segment_cost(
            x.data(), w.data(), segment.begin, segment.end);
        check(close_enough(segment.cost, exact, 1e-10),
              "reported segment cost matches direct weighted median cost");
        recomputed_total += exact;
        previous_median = segment.median;
        expected_begin = segment.end;
    }
    check(expected_begin == x.size(), "full coverage");
    const double total_scale =
        std::max({1.0, std::fabs(result.total_cost), std::fabs(recomputed_total)});
    const double total_recompute_rel =
        std::fabs(result.total_cost - recomputed_total) / total_scale;
    if (total_recompute_rel > 1e-12) {
        std::fprintf(stderr,
                     "TOTALDIFF k=%zu reported=%.17g recomputed=%.17g rel=%.3e optimal=%.17g\n",
                     k, result.total_cost, recomputed_total,
                     total_recompute_rel, optimal_cost);
    }
    check(total_recompute_rel <= 1e-10,
          "total cost equals recomputed segment sum");
    check(close_enough(result.total_cost, optimal_cost, 1e-10),
          "DP cost matches exhaustive optimum");
}

void test_random_cases(wsb::Engine engine) {
    std::mt19937_64 rng(0x123456789abcdefULL + static_cast<uint64_t>(engine));
    for (int case_index = 0; case_index < 80; ++case_index) {
        const std::size_t n = 1 + rng() % 70;
        const std::size_t k = 1 + rng() % n;
        std::vector<double> x(n), w(n);
        std::uniform_real_distribution<double> coordinate(0.0, 100.0);
        std::lognormal_distribution<double> weight(0.0, 1.2);
        for (std::size_t i = 0; i < n; ++i) {
            x[i] = coordinate(rng) + static_cast<double>(i) * 0.03;
            w[i] = weight(rng);
        }
        std::vector<std::pair<double, double>> pairs(n);
        for (std::size_t i = 0; i < n; ++i) {
            pairs[i] = {x[i], w[i]};
        }
        std::sort(pairs.begin(), pairs.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        for (std::size_t i = 0; i < n; ++i) {
            x[i] = pairs[i].first;
            w[i] = pairs[i].second;
        }

        const BruteResult brute = brute_force(x, w, k);
        wsb::Options options;
        options.engine = engine;
        wsb::Result result = wsb::solve_weighted_segments(x, w, k, options);
        validate_output(x, w, result, k, brute.cost);

        if (engine == wsb::Engine::divide_conquer_rolling) {
            wsb::Options smawk_options;
            smawk_options.engine = wsb::Engine::smawk;
            wsb::Result smawk_result =
                wsb::solve_weighted_segments(x, w, k, smawk_options);
            check(close_enough(smawk_result.total_cost, result.total_cost, 1e-11),
                  "D&C and SMAWK agree");
        }
    }
}

void test_degenerate() {
    {
        std::vector<double> x(30, 7.25);
        std::vector<double> w(30, 1.0);
        for (std::size_t i = 0; i < w.size(); i += 3) {
            w[i] = 0.0;
        }
        for (std::size_t k : {1UL, 5UL, 16UL, 30UL}) {
            wsb::Result result = wsb::solve_weighted_segments(x, w, k);
            check(result.segments.size() == k, "all-equal K count");
            check(result.total_cost == 0.0, "all-equal zero cost");
            for (const auto& segment : result.segments) {
                check(segment.median == 7.25, "all-equal median");
                check(segment.cost == 0.0, "all-equal segment cost");
            }
        }
    }

    {
        std::vector<double> x = {0, 0, 1, 1, 1, 2, 2, 3};
        std::vector<double> w = {0, 0, 1, 0, 2, 0, 3, 1};
        const BruteResult brute = brute_force(x, w, 4);
        wsb::Result result = wsb::solve_weighted_segments(x, w, 4);
        validate_output(x, w, result, 4, brute.cost);
        for (const auto& segment : result.segments) {
            check(segment.median >= 0.0 && segment.median <= 3.0,
                  "tie-group median range");
        }
    }

    {
        std::vector<double> x(100);
        std::vector<double> w(100, 1.0);
        for (std::size_t i = 0; i < x.size(); ++i) {
            x[i] = static_cast<double>(i) * 0.5;
        }
        w[42] = 1.0e12;
        w[77] = 1.0e-12;
        const BruteResult brute = brute_force(x, w, 12);
        wsb::Result result = wsb::solve_weighted_segments(x, w, 12);
        validate_output(x, w, result, 12, brute.cost);
        check(result.segments[0].median <= x[42] &&
                  result.segments.back().median >= x[42],
              "dominant weight influences codebook");
    }

    {
        std::vector<double> x = {1, 2, 3, 4, 5};
        std::vector<double> w = {1e300, 1e-300, 1e300, 0.0, 1.0};
        wsb::Result result = wsb::solve_weighted_segments(x, w, 5);
        check(result.segments.size() == 5, "K=N singleton segments");
        double total = 0.0;
        for (const auto& segment : result.segments) {
            check(segment.end == segment.begin + 1, "singleton");
            check(segment.cost == 0.0, "singleton zero cost");
            total += segment.cost;
        }
        check(total == 0.0, "K=N total zero");
    }
}

void test_errors() {
    std::vector<double> x = {1, 2, 3};
    std::vector<double> w = {1, 1, 1};
    auto expect_error = [&](const std::vector<double>& bad_x,
                            const std::vector<double>& bad_w,
                            std::size_t k,
                            const std::string& label) {
        bool thrown = false;
        try {
            wsb::solve_weighted_segments(bad_x, bad_w, k);
        } catch (const wsb::SegmentationError&) {
            thrown = true;
        } catch (const std::exception&) {
            thrown = true;
        }
        check(thrown, label);
    };

    expect_error({1, 3, 2}, w, 2, "unsorted coordinates");
    expect_error(x, {-1.0, 1.0, 1.0}, 2, "negative weight");
    expect_error({1.0, std::nan(""), 3.0}, w, 2, "NaN coordinate");
    expect_error({1.0, std::numeric_limits<double>::infinity(), 3.0}, w, 2,
                 "infinite coordinate");
    expect_error(x, {1.0, std::nan(""), 1.0}, 2, "NaN weight");
    expect_error(x, {1.0, std::numeric_limits<double>::infinity(), 1.0}, 2,
                 "infinite weight");
    expect_error(x, w, 0, "K=0");
    expect_error(x, w, 4, "K>N");

    bool null_thrown = false;
    try {
        wsb::solve_weighted_segments(nullptr, w.data(), w.size(), 1);
    } catch (const std::exception&) {
        null_thrown = true;
    }
    check(null_thrown, "null coordinates");
}

}  // namespace

int main() {
    test_random_cases(wsb::Engine::divide_conquer_rolling);
    test_random_cases(wsb::Engine::smawk);
    test_degenerate();
    test_errors();
    std::printf("TESTS checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
