#include "gsb/rect_union.hpp"
#include "gsb/wide_int.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

std::uint64_t splitmix64(std::uint64_t& state) {
    state += 0x9e3779b97f4a7c15ULL;
    std::uint64_t value = state;
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

gsb::Rect make_random_rectangle(std::uint64_t& state) {
    constexpr std::int64_t low = -1'000'000'000LL;
    constexpr std::int64_t high = 1'000'000'000LL;
    constexpr std::uint64_t span = static_cast<std::uint64_t>(high - low + 1);
    auto coordinate = [&]() -> gsb::Coord {
        return static_cast<gsb::Coord>(
            low + static_cast<std::int64_t>(splitmix64(state) % span));
    };
    gsb::Coord x0 = coordinate();
    gsb::Coord x1 = coordinate();
    gsb::Coord y0 = coordinate();
    gsb::Coord y1 = coordinate();
    if (x0 > x1) {
        std::swap(x0, x1);
    }
    if (y0 > y1) {
        std::swap(y0, y1);
    }
    return gsb::Rect{x0, y0, x1, y1};
}

gsb::Exact128 discrete_brute_area(const std::vector<gsb::Rect>& rectangles) {
    std::vector<gsb::Coord> x_coordinates;
    x_coordinates.reserve(rectangles.size() * 2U);
    for (const gsb::Rect& rect : rectangles) {
        x_coordinates.push_back(rect.x0);
        x_coordinates.push_back(rect.x1);
    }
    std::sort(x_coordinates.begin(), x_coordinates.end());
    x_coordinates.erase(std::unique(x_coordinates.begin(), x_coordinates.end()),
                        x_coordinates.end());

    gsb::Exact128 area;
    std::vector<std::pair<gsb::Coord, gsb::Coord>> intervals;

    for (std::size_t i = 0; i + 1 < x_coordinates.size(); ++i) {
        const gsb::Coord left_x = x_coordinates[i];
        const gsb::Coord right_x = x_coordinates[i + 1];
        intervals.clear();

        for (const gsb::Rect& rect : rectangles) {
            if (rect.x0 <= left_x && rect.x1 >= right_x && rect.y0 < rect.y1) {
                intervals.emplace_back(rect.y0, rect.y1);
            }
        }

        std::sort(intervals.begin(), intervals.end());
        gsb::Coord merged_left = 0;
        gsb::Coord merged_right = 0;
        bool has_interval = false;
        std::int64_t covered_y = 0;

        for (const auto& [y0, y1] : intervals) {
            if (!has_interval) {
                merged_left = y0;
                merged_right = y1;
                has_interval = true;
            } else if (y0 > merged_right) {
                covered_y += static_cast<std::int64_t>(merged_right) - merged_left;
                merged_left = y0;
                merged_right = y1;
            } else if (y1 > merged_right) {
                merged_right = y1;
            }
        }
        if (has_interval) {
            covered_y += static_cast<std::int64_t>(merged_right) - merged_left;
        }

        const std::uint64_t width =
            static_cast<std::uint64_t>(static_cast<std::int64_t>(right_x) - left_x);
        area += gsb::Exact128::product(width, static_cast<std::uint64_t>(covered_y));
    }
    return area;
}

double elapsed_ms(const std::chrono::steady_clock::time_point& start,
                  const std::chrono::steady_clock::time_point& finish) {
    return std::chrono::duration<double, std::milli>(finish - start).count();
}

}  // namespace

int main(int argc, char** argv) {
    std::size_t count = 2'000;
    std::uint64_t seed = 20261211ULL;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--count" && i + 1 < argc) {
            count = static_cast<std::size_t>(std::stoull(argv[++i]));
        } else if (argument == "--seed" && i + 1 < argc) {
            seed = std::stoull(argv[++i]);
        } else if (argument == "--help" || argument == "-h") {
            std::cout << "Usage: rect_union_compare_baseline [--count N] [--seed S]\n";
            return 0;
        }
    }

    std::uint64_t rng_state = seed;
    std::vector<gsb::Rect> rectangles;
    rectangles.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        rectangles.push_back(make_random_rectangle(rng_state));
    }

    const auto baseline_start = std::chrono::steady_clock::now();
    const gsb::Exact128 baseline_area = discrete_brute_area(rectangles);
    const auto baseline_finish = std::chrono::steady_clock::now();
    const double baseline_ms = elapsed_ms(baseline_start, baseline_finish);

    const auto engine_start = std::chrono::steady_clock::now();
    const gsb::UnionResult engine_result = gsb::calculate_union(rectangles);
    const auto engine_finish = std::chrono::steady_clock::now();
    const double engine_ms = elapsed_ms(engine_start, engine_finish);

    if (!engine_result.ok) {
        std::cerr << "engine failed: " << engine_result.error.message << '\n';
        return 1;
    }

    const bool area_match = engine_result.metrics.area == baseline_area;
    const double speedup = baseline_ms / engine_ms;
    std::cout << "COMPARE count=" << count
              << " baseline_ms=" << baseline_ms
              << " engine_ms=" << engine_ms
              << " speedup=" << speedup
              << " area_match=" << (area_match ? 1 : 0)
              << " baseline_area=" << baseline_area.to_decimal()
              << " engine_area=" << engine_result.metrics.area.to_decimal()
              << " engine_perimeter=" << engine_result.metrics.perimeter().to_decimal()
              << '\n';
    return area_match ? 0 : 2;
}
