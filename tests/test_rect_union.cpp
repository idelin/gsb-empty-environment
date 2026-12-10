#include "gsb/rect_union.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

std::uint64_t failures = 0;
std::uint64_t checks = 0;

void check(bool condition, const std::string& message) {
    ++checks;
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

std::uint64_t splitmix64(std::uint64_t& state) {
    state += 0x9e3779b97f4a7c15ULL;
    std::uint64_t z = state;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

int random_int(std::uint64_t& state, int low, int high) {
    return low + static_cast<int>(splitmix64(state) %
                                  static_cast<std::uint64_t>(high - low + 1));
}

struct BruteResult {
    std::uint64_t area = 0;
    std::uint64_t perimeter = 0;
};

BruteResult brute_force(const std::vector<gsb::Rect>& rectangles,
                        int minimum = -8,
                        int maximum = 12) {
    const int width = maximum - minimum;
    const int height = maximum - minimum;
    std::vector<unsigned char> covered(static_cast<std::size_t>(width) * height, 0);

    for (const gsb::Rect& rect : rectangles) {
        if (rect.x0 >= rect.x1 || rect.y0 >= rect.y1) {
            continue;
        }
        for (int x = rect.x0; x < rect.x1; ++x) {
            for (int y = rect.y0; y < rect.y1; ++y) {
                const int ix = x - minimum;
                const int iy = y - minimum;
                if (ix >= 0 && ix < width && iy >= 0 && iy < height) {
                    covered[static_cast<std::size_t>(iy) * width + ix] = 1;
                }
            }
        }
    }

    BruteResult result;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            if (!covered[static_cast<std::size_t>(y) * width + x]) {
                continue;
            }
            ++result.area;
            const int neighbors_x[4] = {x - 1, x + 1, x, x};
            const int neighbors_y[4] = {y, y, y - 1, y + 1};
            for (int edge = 0; edge < 4; ++edge) {
                const int nx = neighbors_x[edge];
                const int ny = neighbors_y[edge];
                bool outside = nx < 0 || nx >= width || ny < 0 || ny >= height;
                if (!outside &&
                    covered[static_cast<std::size_t>(ny) * width + nx]) {
                    continue;
                }
                ++result.perimeter;
            }
        }
    }
    return result;
}

void test_wide_integer() {
    check(gsb::Exact128::product(2'000'000'000ULL, 2'000'000'000ULL)
                  .to_decimal() == "4000000000000000000",
          "128-bit coordinate product");

    check(gsb::Exact128::product(std::numeric_limits<std::uint64_t>::max(),
                                 std::numeric_limits<std::uint64_t>::max())
                  .to_decimal() == "340282366920938463426481119284349108225",
          "full 64-bit limb multiplication");

    gsb::Exact128 sum;
    for (int i = 0; i < 1'000'000; ++i) {
        sum += gsb::Exact128(4'000'000'000'000'000'000ULL);
    }
    check(sum.to_decimal() == "4000000000000000000000000",
          "128-bit accumulation");
}

void test_basic_shapes() {
    std::vector<gsb::Rect> single{{-1'000'000'000, -1'000'000'000,
                                   1'000'000'000, 1'000'000'000}};
    gsb::UnionResult result = gsb::calculate_union(std::move(single));
    check(result.ok, "maximum-range rectangle accepted");
    check(result.metrics.area.to_decimal() == "4000000000000000000",
          "maximum-range area");
    check(result.metrics.perimeter().to_decimal() == "8000000000",
          "maximum-range perimeter");

    std::vector<gsb::Rect> overlap{
        {0, 0, 2, 2},
        {1, 1, 3, 3},
    };
    result = gsb::calculate_union(overlap);
    check(result.ok, "overlapping rectangles accepted");
    check(result.metrics.area.to_decimal() == "7", "two-square overlap area");
    check(result.metrics.perimeter().to_decimal() == "12",
          "two-square overlap perimeter");

    std::vector<gsb::Rect> hole{
        {0, 0, 10, 3},
        {0, 7, 10, 10},
        {0, 3, 3, 7},
        {7, 3, 10, 7},
    };
    result = gsb::calculate_union(hole);
    check(result.ok, "hole ring accepted");
    check(result.metrics.area.to_decimal() == "84", "hole ring area");
    check(result.metrics.perimeter().to_decimal() == "56",
          "hole ring perimeter includes inner contour");

    std::vector<gsb::Rect> duplicates(1000, gsb::Rect{0, 0, 10, 10});
    result = gsb::calculate_union(duplicates);
    check(result.ok, "duplicate rectangles accepted");
    check(result.metrics.area.to_decimal() == "100", "duplicate area deduplicated");
    check(result.metrics.perimeter().to_decimal() == "40",
          "duplicate perimeter deduplicated");
}

void test_degenerate() {
    std::vector<gsb::Rect> vertical{{0, 0, 0, 5}};
    gsb::UnionResult result = gsb::calculate_union(vertical);
    check(result.ok, "vertical degenerate segment accepted");
    check(result.metrics.area.is_zero(), "degenerate area is zero");
    check(result.metrics.perimeter().to_decimal() == "10",
          "vertical segment counts two coincident rectangle edges");

    std::vector<gsb::Rect> horizontal{{0, 0, 5, 0}};
    result = gsb::calculate_union(horizontal);
    check(result.ok, "horizontal degenerate segment accepted");
    check(result.metrics.area.is_zero(), "horizontal degenerate area is zero");
    check(result.metrics.perimeter().to_decimal() == "10",
          "horizontal segment counts two coincident rectangle edges");

    std::vector<gsb::Rect> point{{2, 3, 2, 3}};
    result = gsb::calculate_union(point);
    check(result.ok, "point rectangle accepted");
    check(result.metrics.area.is_zero(), "point area is zero");
    check(result.metrics.perimeter().is_zero(), "point perimeter is zero");

    std::vector<gsb::Rect> overlapping_lines{
        {0, 0, 3, 0},
        {2, 0, 5, 0},
        {2, 0, 5, 0},
    };
    result = gsb::calculate_union(overlapping_lines);
    check(result.ok, "overlapping degenerate lines accepted");
    check(result.metrics.perimeter().to_decimal() == "10",
          "overlapping line union deduplicates geometry");
}

void test_invalid() {
    std::vector<gsb::Rect> reversed_x{{1, 0, 0, 1}};
    gsb::UnionResult result = gsb::calculate_union(reversed_x);
    check(!result.ok && result.error.code == gsb::ErrorCode::InvalidRectangle &&
              result.error.index == 0,
          "reversed x coordinates return error");

    std::vector<gsb::Rect> reversed_y{{0, 1, 1, 0}};
    result = gsb::calculate_union(reversed_y);
    check(!result.ok && result.error.index == 0, "reversed y coordinates return error");

    std::vector<gsb::Rect> mixed{
        {0, 0, 1, 1},
        {2, 2, 3, 3},
        {4, 4, 3, 5},
    };
    result = gsb::calculate_union(mixed);
    check(!result.ok && result.error.index == 2,
          "invalid rectangle reports its index");
}

void test_random_against_brute() {
    for (std::uint64_t seed = 1; seed <= 240; ++seed) {
        std::uint64_t state = seed * 0x123456789abcdefULL;
        const int count = 1 + random_int(state, 0, 90);
        std::vector<gsb::Rect> rectangles;
        rectangles.reserve(static_cast<std::size_t>(count));

        for (int i = 0; i < count; ++i) {
            const int x0 = random_int(state, -6, 8);
            const int y0 = random_int(state, -6, 8);
            const int x1 = x0 + random_int(state, 1, 4);
            const int y1 = y0 + random_int(state, 1, 4);
            rectangles.push_back(gsb::Rect{
                static_cast<gsb::Coord>(x0),
                static_cast<gsb::Coord>(y0),
                static_cast<gsb::Coord>(x1),
                static_cast<gsb::Coord>(y1),
            });
        }

        const BruteResult expected = brute_force(rectangles);
        gsb::UnionResult actual = gsb::calculate_union(rectangles);
        check(actual.ok, "random seed " + std::to_string(seed) + " computes");
        if (!actual.ok) {
            continue;
        }
        check(actual.metrics.area.to_decimal() == std::to_string(expected.area),
              "random seed " + std::to_string(seed) + " area matches brute");
        check(actual.metrics.perimeter().to_decimal() ==
                  std::to_string(expected.perimeter),
              "random seed " + std::to_string(seed) + " perimeter matches brute");
    }
}

void test_sliding_windows() {
    std::vector<gsb::Rect> rectangles{
        {0, 0, 1, 1},
        {1, 0, 2, 1},
        {2, 0, 3, 1},
        {3, 0, 4, 1},
        {4, 0, 5, 1},
    };
    std::vector<gsb::WindowMetrics> windows =
        gsb::sliding_windows(rectangles, 2, 2);
    check(windows.size() == 2, "fixed-step window count");
    check(windows[0].start == 0 && windows[0].finish == 2, "first window bounds");
    check(windows[1].start == 2 && windows[1].finish == 4, "second window bounds");

    gsb::UnionResult expected = gsb::calculate_union(
        std::vector<gsb::Rect>{rectangles[2], rectangles[3]});
    check(expected.ok &&
              windows[1].metrics.area == expected.metrics.area &&
              windows[1].metrics.perimeter() == expected.metrics.perimeter(),
          "sliding window metrics match direct batch");

    bool threw = false;
    try {
        (void)gsb::sliding_windows(rectangles, 0, 1);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "zero window size is rejected");
}

}  // namespace

int main() {
    test_wide_integer();
    test_basic_shapes();
    test_degenerate();
    test_invalid();
    test_random_against_brute();
    test_sliding_windows();

    std::cout << "checks=" << checks << " failures=" << failures << '\n';
    return failures == 0 ? 0 : 1;
}
