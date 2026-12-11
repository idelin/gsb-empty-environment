#include "benchmark_common.hpp"

#include <cstdint>
#include <iostream>
#include <queue>
#include <string>

int main(int argc, char** argv) {
    vtbench::BenchmarkOptions options;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--n" && i + 1 < argc)
            options.n = static_cast<std::size_t>(std::stoull(argv[++i]));
        else if (arg == "--shape" && i + 1 < argc)
            options.shape = argv[++i];
        else if (arg == "--adj" && i + 1 < argc)
            options.adjacency = std::stoi(argv[++i]);
        else if (arg == "--thickness" && i + 1 < argc)
            options.thickness = std::stoi(argv[++i]);
    }

    const std::vector<std::uint8_t> voxels = vtbench::make_shape(options);
    const std::size_t n = options.n;
    const std::size_t total = n * n * n;
    std::vector<std::uint8_t> visited(total, 0);
    std::queue<std::size_t> queue;

    const int offsets_6[6][3] = {{1, 0, 0},  {-1, 0, 0}, {0, 1, 0},
                                 {0, -1, 0}, {0, 0, 1},  {0, 0, -1}};
    int offsets_26[26][3];
    int offset_count = 0;
    for (int dx = -1; dx <= 1; ++dx) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dz = -1; dz <= 1; ++dz) {
                if (dx == 0 && dy == 0 && dz == 0) continue;
                offsets_26[offset_count][0] = dx;
                offsets_26[offset_count][1] = dy;
                offsets_26[offset_count][2] = dz;
                ++offset_count;
            }
        }
    }

    const auto start = std::chrono::steady_clock::now();
    std::uint64_t foreground = 0;
    std::size_t components = 0;
    for (std::size_t z = 0; z < n; ++z) {
        for (std::size_t y = 0; y < n; ++y) {
            for (std::size_t x = 0; x < n; ++x) {
                const std::size_t seed = (z * n + y) * n + x;
                if (voxels[seed] == 0 || visited[seed]) continue;
                ++components;
                visited[seed] = 1;
                queue.push(seed);
                while (!queue.empty()) {
                    const std::size_t p = queue.front();
                    queue.pop();
                    ++foreground;

                    const std::size_t px = p % n;
                    const std::size_t py = (p / n) % n;
                    const std::size_t pz = p / (n * n);
                    const int (*offsets)[3] =
                        options.adjacency == 26 ? offsets_26 : offsets_6;
                    const int count_offsets = options.adjacency == 26 ? 26 : 6;
                    for (int k = 0; k < count_offsets; ++k) {
                        const std::ptrdiff_t qx =
                            static_cast<std::ptrdiff_t>(px) + offsets[k][0];
                        const std::ptrdiff_t qy =
                            static_cast<std::ptrdiff_t>(py) + offsets[k][1];
                        const std::ptrdiff_t qz =
                            static_cast<std::ptrdiff_t>(pz) + offsets[k][2];
                        if (qx < 0 || qx >= static_cast<std::ptrdiff_t>(n) ||
                            qy < 0 || qy >= static_cast<std::ptrdiff_t>(n) ||
                            qz < 0 || qz >= static_cast<std::ptrdiff_t>(n)) {
                            continue;
                        }
                        const std::size_t q =
                            (static_cast<std::size_t>(qz) * n +
                             static_cast<std::size_t>(qy)) *
                                n +
                            static_cast<std::size_t>(qx);
                        if (voxels[q] != 0 && !visited[q]) {
                            visited[q] = 1;
                            queue.push(q);
                        }
                    }
                }
            }
        }
    }
    const auto finish = std::chrono::steady_clock::now();

    std::cout << "naive_cc shape=" << options.shape << " n=" << n
              << " adj=" << options.adjacency
              << " seconds=" << vtbench::elapsed_seconds(start, finish)
              << " foreground=" << foreground << " components=" << components
              << " max_rss_bytes=" << vtbench::max_rss_bytes() << '\n';
    return 0;
}
