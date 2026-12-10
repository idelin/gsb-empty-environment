#include "gsb/rect_union.hpp"

#include <sys/resource.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <stdexcept>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr std::int64_t kCoordinateLow = -1'000'000'000LL;
constexpr std::int64_t kCoordinateHigh = 1'000'000'000LL;

std::uint64_t splitmix64(std::uint64_t& state) {
    state += 0x9e3779b97f4a7c15ULL;
    std::uint64_t value = state;
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

std::int64_t random_coordinate(std::uint64_t& state) {
    constexpr std::uint64_t span =
        static_cast<std::uint64_t>(kCoordinateHigh - kCoordinateLow + 1);
    return kCoordinateLow + static_cast<std::int64_t>(splitmix64(state) % span);
}

gsb::Rect random_rectangle(std::uint64_t& state) {
    std::int64_t x0 = random_coordinate(state);
    std::int64_t x1 = random_coordinate(state);
    std::int64_t y0 = random_coordinate(state);
    std::int64_t y1 = random_coordinate(state);
    if (x0 > x1) {
        std::swap(x0, x1);
    }
    if (y0 > y1) {
        std::swap(y0, y1);
    }
    return gsb::Rect{static_cast<gsb::Coord>(x0),
                     static_cast<gsb::Coord>(y0),
                     static_cast<gsb::Coord>(x1),
                     static_cast<gsb::Coord>(y1)};
}

std::vector<gsb::Rect> generate_rectangles(std::size_t count,
                                           std::uint64_t seed,
                                           const std::string& mode) {
    std::vector<gsb::Rect> rectangles;
    rectangles.reserve(count);
    std::uint64_t state = seed;

    if (mode == "random") {
        const gsb::Rect anchor = random_rectangle(state);
        for (std::size_t i = 0; i < count; ++i) {
            gsb::Rect rect = random_rectangle(state);
            if (i % 53 == 0) {
                rect.y1 = rect.y0;
            }
            if (i % 97 == 0) {
                rect.x1 = rect.x0;
            }
            if (i % 1009 == 0) {
                rect = anchor;
            }
            rectangles.push_back(rect);
        }
        return rectangles;
    }

    if (mode == "clustered") {
        for (std::size_t i = 0; i < count; ++i) {
            const std::int64_t width =
                1 + static_cast<std::int64_t>(splitmix64(state) % 20'000U);
            const std::int64_t height =
                1 + static_cast<std::int64_t>(splitmix64(state) % 20'000U);
            const std::int64_t x0 = kCoordinateLow +
                static_cast<std::int64_t>(splitmix64(state) %
                                          static_cast<std::uint64_t>(
                                              kCoordinateHigh - kCoordinateLow - width));
            const std::int64_t y0 = kCoordinateLow +
                static_cast<std::int64_t>(splitmix64(state) %
                                          static_cast<std::uint64_t>(
                                              kCoordinateHigh - kCoordinateLow - height));
            rectangles.push_back(gsb::Rect{
                static_cast<gsb::Coord>(x0),
                static_cast<gsb::Coord>(y0),
                static_cast<gsb::Coord>(x0 + width),
                static_cast<gsb::Coord>(y0 + height),
            });
        }
        return rectangles;
    }

    if (mode == "grid") {
        std::uint64_t side = 1;
        while (side * side < count) {
            ++side;
        }
        const std::int64_t step = 2'000'000'000LL / static_cast<std::int64_t>(side);
        for (std::size_t i = 0; i < count; ++i) {
            const std::uint64_t gx = static_cast<std::uint64_t>(i) % side;
            const std::uint64_t gy = static_cast<std::uint64_t>(i) / side;
            const std::int64_t x0 = kCoordinateLow +
                static_cast<std::int64_t>(gx) * step;
            const std::int64_t y0 = kCoordinateLow +
                static_cast<std::int64_t>(gy) * step;
            const std::int64_t span = step + (splitmix64(state) % (step / 4 + 1));
            rectangles.push_back(gsb::Rect{
                static_cast<gsb::Coord>(x0),
                static_cast<gsb::Coord>(y0),
                static_cast<gsb::Coord>(std::min(kCoordinateHigh, x0 + span)),
                static_cast<gsb::Coord>(std::min(kCoordinateHigh, y0 + span)),
            });
        }
        return rectangles;
    }

    throw std::invalid_argument("unknown benchmark mode: " + mode);
}

std::size_t peak_rss_bytes() {
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) != 0) {
        return 0;
    }
#if defined(__APPLE__)
    return static_cast<std::size_t>(usage.ru_maxrss);
#else
    return static_cast<std::size_t>(usage.ru_maxrss) * 1024U;
#endif
}

void print_usage() {
    std::cout <<
        "Usage: rect_union_bench [--count N] [--seed S] [--mode random|clustered|grid]\n";
}

}  // namespace

int main(int argc, char** argv) {
    std::size_t count = 5'000'000;
    std::uint64_t seed = 0x517cc1b727220a95ULL;
    std::string mode = "random";

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        auto require_value = [&](const std::string& name) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "missing value for " << name << '\n';
                std::exit(EXIT_FAILURE);
            }
            return argv[++i];
        };
        if (argument == "--help" || argument == "-h") {
            print_usage();
            return EXIT_SUCCESS;
        } else if (argument == "--count") {
            count = static_cast<std::size_t>(std::stoull(require_value(argument)));
        } else if (argument == "--seed") {
            seed = std::stoull(require_value(argument));
        } else if (argument == "--mode") {
            mode = require_value(argument);
        } else {
            std::cerr << "unknown argument: " << argument << '\n';
            print_usage();
            return EXIT_FAILURE;
        }
    }

    std::vector<gsb::Rect> rectangles = generate_rectangles(count, seed, mode);
    const auto start = std::chrono::steady_clock::now();
    gsb::UnionResult result = gsb::calculate_union(std::move(rectangles));
    const auto finish = std::chrono::steady_clock::now();

    if (!result.ok) {
        std::cerr << "benchmark failed at rectangle " << result.error.index << ": "
                  << result.error.message << '\n';
        return EXIT_FAILURE;
    }

    const double elapsed_ms =
        std::chrono::duration<double, std::milli>(finish - start).count();
    const std::size_t rss_bytes = peak_rss_bytes();

    std::cout << "GSB_BENCH"
              << " count=" << count
              << " mode=" << mode
              << " seed=" << seed
              << " elapsed_ms=" << elapsed_ms
              << " throughput_rect_per_s=" << static_cast<std::uint64_t>(
                     static_cast<double>(count) / (elapsed_ms / 1000.0))
              << " peak_rss_bytes=" << rss_bytes
              << " peak_rss_mib=" << static_cast<double>(rss_bytes) / 1048576.0
              << " area=" << result.metrics.area.to_decimal()
              << " perimeter=" << result.metrics.perimeter().to_decimal()
              << " x_groups=" << result.metrics.x_event_groups
              << " y_groups=" << result.metrics.y_event_groups
              << '\n';
    return EXIT_SUCCESS;
}
