#include "gsb/persistent_homology.hpp"
#include "naive_reducer.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <random>
#include <string>
#include <sys/resource.h>
#include <vector>

namespace ph = gsb::persistence;

namespace {

[[nodiscard]] std::uint64_t choose(std::uint32_t n, std::uint32_t k) {
    if (k > n) {
        return 0;
    }
    std::uint64_t result = 1;
    for (std::uint32_t i = 1; i <= k; ++i) {
        result = result * (n - k + i) / i;
    }
    return result;
}

[[nodiscard]] std::uint64_t skeleton_size(std::uint32_t n,
                                          std::uint32_t max_dim) {
    std::uint64_t total = 0;
    for (std::uint32_t d = 0; d <= max_dim; ++d) {
        total += choose(n, d + 1);
    }
    return total;
}

[[nodiscard]] std::vector<ph::Simplex> make_skeleton(std::uint32_t n,
                                                      std::uint32_t max_dim,
                                                      bool rips) {
    const std::uint64_t size = skeleton_size(n, max_dim);
    if (size > 5000000) {
        std::cerr << "generated complex would contain " << size
                  << " simplices; refusing to exceed the five-million target\n";
        std::exit(2);
    }
    std::vector<ph::Simplex> cells;
    cells.reserve(static_cast<std::size_t>(size));
    std::vector<std::array<double, 3>> points(n);
    std::mt19937_64 rng(0x9e3779b97f4a7c15ull);
    std::uniform_real_distribution<double> coordinate(0.0, 1.0);
    for (auto& point : points) {
        point = {coordinate(rng), coordinate(rng), coordinate(rng)};
    }
    std::vector<std::uint32_t> vertices(max_dim + 1);
    for (std::uint32_t d = 0; d <= max_dim; ++d) {
        const std::uint32_t size = d + 1;
        std::iota(vertices.begin(), vertices.begin() + size, 0u);
        while (true) {
            ph::Simplex cell;
            cell.filtration = static_cast<double>(d);
            for (std::uint32_t i = 0; i < size; ++i) {
                cell.vertices[i] = vertices[i];
            }
            if (rips && size > 1) {
                double diameter = 0.0;
                for (std::uint32_t i = 0; i < size; ++i) {
                    for (std::uint32_t j = i + 1; j < size; ++j) {
                        double squared = 0.0;
                        for (std::size_t coordinate_index = 0;
                             coordinate_index < 3; ++coordinate_index) {
                            const double delta =
                                points[vertices[i]][coordinate_index] -
                                points[vertices[j]][coordinate_index];
                            squared += delta * delta;
                        }
                        diameter = std::max(diameter, std::sqrt(squared));
                    }
                }
                cell.filtration = diameter;
            }
            cells.push_back(cell);
            std::int32_t index = static_cast<std::int32_t>(size) - 1;
            while (index >= 0 &&
                   vertices[static_cast<std::size_t>(index)] ==
                       n - size + static_cast<std::uint32_t>(index)) {
                --index;
            }
            if (index < 0) {
                break;
            }
            const std::size_t changed = static_cast<std::size_t>(index);
            ++vertices[changed];
            for (std::size_t i = changed + 1; i < size; ++i) {
                vertices[i] = vertices[i - 1] + 1;
            }
        }
    }
    return cells;
}

[[nodiscard]] long peak_rss_megabytes() {
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) != 0) {
        return -1;
    }
#if defined(__APPLE__)
    return usage.ru_maxrss / (1024 * 1024);
#else
    return usage.ru_maxrss / 1024;
#endif
}

void run(std::uint32_t vertices, std::uint32_t max_dim,
         std::uint32_t characteristic, bool rips, bool naive) {
    auto cells = make_skeleton(vertices, max_dim, rips);
    const std::uint64_t count = cells.size();
    const auto start = std::chrono::steady_clock::now();
    const ph::Result result = ph::compute(cells, characteristic);
    const auto stop = std::chrono::steady_clock::now();
    const double seconds =
        std::chrono::duration<double>(stop - start).count();

    if (!result.ok()) {
        std::cerr << "compute failed: " << ph::error_code_name(result.status)
                  << ": " << result.error.message << '\n';
        std::exit(1);
    }
    std::cout << "vertices=" << vertices << " maxdim=" << max_dim
              << " p=" << characteristic << " simplices=" << count
              << " seconds=" << std::fixed << std::setprecision(3) << seconds
              << " rips=" << (rips ? 1 : 0)
              << " peak_rss_mb=" << peak_rss_megabytes()
              << " finite=" << result.barcode.finite[0].size() << ","
              << result.barcode.finite[1].size() << ","
              << result.barcode.finite[2].size()
              << " infinite=" << result.barcode.infinite[0] << ","
              << result.barcode.infinite[1] << ","
              << result.barcode.infinite[2] << '\n';

    if (naive) {
        const auto naive_start = std::chrono::steady_clock::now();
        const auto ranks = gsb_bench::naive_rank_counts(cells, characteristic);
        const auto naive_stop = std::chrono::steady_clock::now();
        const double naive_seconds =
            std::chrono::duration<double>(naive_stop - naive_start).count();
        std::cout << "naive_seconds=" << std::fixed << std::setprecision(3)
                  << naive_seconds << " speedup=" << (naive_seconds / seconds)
                  << " naive_ranks=" << ranks[0] << "," << ranks[1] << ","
                  << ranks[2] << '\n';
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::uint32_t vertices = 105;
    std::uint32_t max_dim = 3;
    std::uint32_t characteristic = 2;
    bool rips = false;
    bool naive = false;
    if (argc > 1) {
        vertices = static_cast<std::uint32_t>(std::stoul(argv[1]));
    }
    if (argc > 2) {
        max_dim = static_cast<std::uint32_t>(std::stoul(argv[2]));
    }
    if (argc > 3) {
        characteristic = static_cast<std::uint32_t>(std::stoul(argv[3]));
    }
    if (argc > 4) {
        rips = std::stoul(argv[4]) != 0;
    }
    if (argc > 5) {
        naive = std::stoul(argv[5]) != 0;
    }
    run(vertices, max_dim, characteristic, rips, naive);
    return 0;
}
