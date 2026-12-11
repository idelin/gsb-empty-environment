#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include <sys/resource.h>

namespace vtbench {

struct BenchmarkOptions {
    std::size_t n = 512;
    std::string shape = "shell";
    int adjacency = 6;
    int thickness = 1;
    int shells = 6;
    double density = 0.25;
};

inline double elapsed_seconds(std::chrono::steady_clock::time_point start,
                              std::chrono::steady_clock::time_point finish) {
    return std::chrono::duration<double>(finish - start).count();
}

inline long long max_rss_bytes() {
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0) {
        return -1;
    }
#if defined(__APPLE__)
    return static_cast<long long>(usage.ru_maxrss);
#else
    return static_cast<long long>(usage.ru_maxrss) * 1024LL;
#endif
}

inline std::vector<std::uint8_t> make_shape(const BenchmarkOptions& options) {
    const std::size_t n = options.n;
    const std::size_t total = n * n * n;
    std::vector<std::uint8_t> data(total, 0);
    const int thickness = std::max(1, options.thickness);

    if (options.shape == "full") {
        std::fill(data.begin(), data.end(), 1);
        return data;
    }

    if (options.shape == "checker") {
        for (std::size_t z = 0; z < n; ++z) {
            for (std::size_t y = 0; y < n; ++y) {
                for (std::size_t x = 0; x < n; ++x) {
                    data[(z * n + y) * n + x] =
                        static_cast<std::uint8_t>((x + y + z) & 1U);
                }
            }
        }
        return data;
    }

    if (options.shape == "random") {
        std::uint64_t state = 0x9e3779b97f4a7c15ULL ^
                             static_cast<std::uint64_t>(n * 1000003ULL);
        const std::uint64_t threshold =
            static_cast<std::uint64_t>(options.density * 1000.0);
        for (std::size_t i = 0; i < total; ++i) {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            data[i] = (state % 1000ULL < threshold) ? 1 : 0;
        }
        return data;
    }

    if (options.shape == "nested") {
        const int shell_count = std::max(1, options.shells);
        for (int shell = 0; shell < shell_count; ++shell) {
            const std::size_t offset =
                static_cast<std::size_t>(shell) *
                (2U * static_cast<unsigned>(thickness) + 6U);
            if (offset + static_cast<std::size_t>(thickness) * 2 >= n) {
                break;
            }
            const std::size_t low = offset;
            const std::size_t high = n - 1 - offset;
            for (std::size_t z = 0; z < n; ++z) {
                for (std::size_t y = 0; y < n; ++y) {
                    for (std::size_t x = 0; x < n; ++x) {
                        const bool inside_box = x >= low && x <= high &&
                                                 y >= low && y <= high &&
                                                 z >= low && z <= high;
                        if (!inside_box) continue;
                        const bool wall =
                            x < low + static_cast<std::size_t>(thickness) ||
                            x > high - static_cast<std::size_t>(thickness) ||
                            y < low + static_cast<std::size_t>(thickness) ||
                            y > high - static_cast<std::size_t>(thickness) ||
                            z < low + static_cast<std::size_t>(thickness) ||
                            z > high - static_cast<std::size_t>(thickness);
                        if (wall) {
                            data[(z * n + y) * n + x] = 1;
                        }
                    }
                }
            }
        }
        return data;
    }

    // Default: one closed cubic shell with configurable wall thickness.
    for (std::size_t z = 0; z < n; ++z) {
        for (std::size_t y = 0; y < n; ++y) {
            for (std::size_t x = 0; x < n; ++x) {
                if (x < static_cast<std::size_t>(thickness) ||
                    x >= n - static_cast<std::size_t>(thickness) ||
                    y < static_cast<std::size_t>(thickness) ||
                    y >= n - static_cast<std::size_t>(thickness) ||
                    z < static_cast<std::size_t>(thickness) ||
                    z >= n - static_cast<std::size_t>(thickness)) {
                    data[(z * n + y) * n + x] = 1;
                }
            }
        }
    }
    return data;
}

}  // namespace vtbench
