#include "nearest_pair.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <vector>

using namespace nearest_pair;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                      \
    do {                                                                                      \
        ++g_checks;                                                                            \
        if (!(condition)) {                                                                   \
            ++g_failures;                                                                      \
            std::cerr << "CHECK failed: " << #condition << " at " << __FILE__ << ':'           \
                      << __LINE__ << '\n';                                                     \
        }                                                                                      \
    } while (0)

void check_distance_close(long double actual, long double expected, long double tolerance) {
    ++g_checks;
    if (!std::isfinite(actual) || std::fabsl(actual - expected) > tolerance) {
        ++g_failures;
        std::cerr << "Distance mismatch: actual=" << static_cast<double>(actual)
                  << " expected=" << static_cast<double>(expected)
                  << " tolerance=" << tolerance << '\n';
    }
}

Rectangle random_rectangle(std::mt19937_64& rng, double low, double high) {
    std::uniform_real_distribution<double> distribution(low, high);
    double first_x = distribution(rng);
    double second_x = distribution(rng);
    double first_y = distribution(rng);
    double second_y = distribution(rng);
    return {std::min(first_x, second_x), std::min(first_y, second_y),
            std::max(first_x, second_x), std::max(first_y, second_y)};
}

std::vector<Point> make_random_points(std::mt19937_64& rng, std::size_t count, int mode) {
    std::uniform_real_distribution<double> coordinate(-100.0, 100.0);
    std::vector<Point> points;
    points.reserve(count);

    for (std::size_t i = 0; i < count; ++i) {
        if (mode == 1 && i % 4 == 0) {
            points.push_back({12.5, -7.25});
        } else if (mode == 2) {
            points.push_back({static_cast<double>(i % 25) * 0.25,
                              static_cast<double>((i * 7) % 31) * 0.5});
        } else if (mode == 3 && i % 5 == 0) {
            const double value = coordinate(rng);
            points.push_back({value, value});
        } else {
            points.push_back({coordinate(rng), coordinate(rng)});
        }
    }
    return points;
}

}  // namespace

int main() {
    {
        const std::vector<Point> valid{{0.0, 0.0}, {3.0, 4.0}};
        bool caught = false;
        try {
            Engine engine(std::span<const Point>{valid});
            (void)engine;
        } catch (const InvalidInput&) {
            caught = true;
        }
        CHECK(!caught);

        const std::vector<Point> bad_points{{0.0, 0.0}, {std::nan(""), 1.0}};
        caught = false;
        try {
            Engine engine(bad_points);
            (void)engine;
        } catch (const InvalidInput&) {
            caught = true;
        }
        CHECK(caught);

        for (double bad : {std::numeric_limits<double>::infinity(),
                           -std::numeric_limits<double>::infinity(),
                           std::nan("")}) {
            const std::vector<Point> bad_y{{1.0, bad}, {2.0, 3.0}};
            caught = false;
            try {
                Engine engine(bad_y);
                (void)engine;
            } catch (const InvalidInput&) {
                caught = true;
            }
            CHECK(caught);
        }
    }

    {
        const std::vector<Point> points{{0.0, 0.0}, {3.0, 4.0}};
        const auto result = find_nearest(points);
        CHECK(result.has_value());
        CHECK(result->distance_sq == 25.0);
        CHECK(result->first == 0);
        CHECK(result->second == 1);
        check_distance_close(result->distance_sq_precise, 25.0L, 0.0L);

        const std::vector<Point> reversed{{3.0, 4.0}, {0.0, 0.0}};
        const auto reversed_result = find_nearest(reversed);
        CHECK(reversed_result.has_value());
        CHECK(reversed_result->first == 0);
        CHECK(reversed_result->second == 1);
        CHECK(reversed_result->distance_sq == 25.0);

        CHECK(!find_nearest({}).has_value());
        const std::vector<Point> one{{1.0, 2.0}};
        CHECK(!find_nearest(one).has_value());
    }

    {
        const std::vector<Point> points{
            {0.0, 0.0}, {1.0, 0.0}, {2.0, 0.0}, {10.0, 10.0}, {10.0, 10.0}};
        Engine engine(points);
        const auto nearest = engine.nearest();
        CHECK(nearest.has_value());
        CHECK(nearest->distance_sq == 0.0);
        CHECK(nearest->first == 3);
        CHECK(nearest->second == 4);

        const Rectangle duplicate_window{9.5, 9.5, 10.5, 10.5};
        const auto in_window = engine.nearest_in_rectangle(duplicate_window);
        CHECK(in_window.has_value());
        CHECK(in_window->distance_sq == 0.0);
        CHECK(in_window->first == 3);
        CHECK(in_window->second == 4);

        const Rectangle touching_boundary{10.0, 10.0, 10.0, 10.0};
        const auto boundary = engine.nearest_in_rectangle(touching_boundary);
        CHECK(boundary.has_value());
        CHECK(boundary->distance_sq == 0.0);

        const Rectangle empty_window{100.0, 100.0, 200.0, 200.0};
        CHECK(!engine.nearest_in_rectangle(empty_window).has_value());

        for (const Rectangle& invalid :
             {Rectangle{1.0, 0.0, 0.0, 1.0},
              Rectangle{0.0, 1.0, 1.0, 0.0},
              Rectangle{std::nan(""), 0.0, 1.0, 1.0},
              Rectangle{0.0, std::numeric_limits<double>::infinity(), 1.0, 1.0}}) {
            bool caught = false;
            try {
                (void)engine.nearest_in_rectangle(invalid);
            } catch (const InvalidRectangle&) {
                caught = true;
            }
            CHECK(caught);
        }
    }

    {
        std::vector<Point> many_duplicates;
        many_duplicates.reserve(20000);
        for (std::uint32_t i = 0; i < 20000; ++i) {
            many_duplicates.push_back({static_cast<double>(i % 37),
                                       static_cast<double>(i % 53)});
        }
        Engine engine(many_duplicates);
        const auto result = engine.nearest();
        CHECK(result.has_value());
        CHECK(result->distance_sq == 0.0);

        QueryContext context;
        for (int query = 0; query < 100; ++query) {
            const Rectangle window{0.0, 0.0, 36.0, 52.0};
            const auto window_result = engine.nearest_in_rectangle(window, context);
            CHECK(window_result.has_value());
            CHECK(window_result->distance_sq == 0.0);
        }
        CHECK(engine.memory_bytes() < 200'000'000ULL);
    }

    {
        std::mt19937_64 rng(0x9e3779b97f4a7c15ULL);
        for (int trial = 0; trial < 250; ++trial) {
            const std::size_t count = 2 + static_cast<std::size_t>(rng() % 260);
            const int mode = trial % 4;
            const std::vector<Point> points = make_random_points(rng, count, mode);
            Engine engine(points);
            QueryContext context;

            const auto actual = engine.nearest();
            const auto expected = brute_nearest(points);
            CHECK(actual.has_value() && expected.has_value());
            if (actual && expected) {
                check_distance_close(actual->distance_sq_precise,
                                     expected->distance_sq_precise, 1e-10L);
                const long double checked =
                    precise_squared_distance(points[actual->first], points[actual->second]);
                check_distance_close(checked, actual->distance_sq_precise, 1e-18L);
            }

            for (int query_index = 0; query_index < 6; ++query_index) {
                Rectangle rectangle;
                if (query_index < 3 && !points.empty()) {
                    const Point anchor = points[rng() % points.size()];
                    std::uniform_real_distribution<double> radius(0.0, 25.0);
                    const double rx = radius(rng);
                    const double ry = radius(rng);
                    rectangle = {anchor.x - rx, anchor.y - ry, anchor.x + rx,
                                 anchor.y + ry};
                    if (!is_valid_rectangle(rectangle)) {
                        rectangle = random_rectangle(rng, -120.0, 120.0);
                    }
                } else {
                    rectangle = random_rectangle(rng, -120.0, 120.0);
                }

                const auto actual_window =
                    engine.nearest_in_rectangle(rectangle, context);
                const auto expected_window =
                    brute_nearest_in_rectangle(points, rectangle);
                CHECK(actual_window.has_value() == expected_window.has_value());
                if (actual_window && expected_window) {
                    check_distance_close(actual_window->distance_sq_precise,
                                         expected_window->distance_sq_precise, 1e-10L);
                }
            }

            const std::vector<std::size_t> ks = {1, 2, 3, 5, 10, count + 2};
            for (std::size_t k : ks) {
                const auto actual_top = engine.top_k(k);
                const auto expected_top = brute_top_k(points, k);
                CHECK(actual_top.size() == expected_top.size());
                const std::size_t compare_count =
                    std::min(actual_top.size(), expected_top.size());
                for (std::size_t index = 0; index < compare_count; ++index) {
                    check_distance_close(actual_top[index].distance_sq_precise,
                                         expected_top[index].distance_sq_precise, 1e-12L);
                    CHECK(actual_top[index].first == expected_top[index].first);
                    CHECK(actual_top[index].second == expected_top[index].second);
                }
            }
        }
    }

    {
        const double huge = std::nextafter(1.0e300, -std::numeric_limits<double>::infinity());
        const double huge_lower = std::nextafter(huge, -std::numeric_limits<double>::infinity());
        const std::vector<Point> extreme{
            {huge, 0.0}, {huge_lower, 0.0}, {0.0, 0.0}, {1.0e10, 0.0}};
        Engine engine(extreme);
        const auto nearest = engine.nearest();
        CHECK(nearest.has_value());
        CHECK(nearest->first == 2);
        CHECK(nearest->second == 3);
        CHECK(nearest->distance_sq == 1.0e20);

        const Rectangle huge_window{huge_lower, -1.0, 1.0e300, 1.0};
        const auto huge_result = engine.nearest_in_rectangle(huge_window);
        CHECK(huge_result.has_value());
        CHECK(std::isinf(huge_result->distance_sq_precise));
        CHECK(std::isinf(huge_result->distance_sq));

        const std::vector<Point> overflow_pair{
            {std::numeric_limits<double>::max(), 0.0},
            {-std::numeric_limits<double>::max(), 0.0}};
        Engine overflow_engine(overflow_pair);
        const auto overflow_result = overflow_engine.nearest();
        CHECK(overflow_result.has_value());
        CHECK(std::isinf(overflow_result->distance_sq));
        const auto overflow_window = overflow_engine.nearest_in_rectangle(
            {-std::numeric_limits<double>::max(), -1.0,
             std::numeric_limits<double>::max(), 1.0});
        CHECK(overflow_window.has_value());
        CHECK(std::isinf(overflow_window->distance_sq));
    }

    std::cout << "nearest_pair tests: " << g_checks << " checks, " << g_failures
              << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
