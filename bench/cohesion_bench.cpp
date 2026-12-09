#include "cohesion/cohesion.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <random>
#include <sys/resource.h>
#include <string>
#include <vector>

namespace {

std::vector<std::uint32_t> generate_power_law(std::uint32_t n,
                                              std::uint64_t m,
                                              std::uint32_t seed) {
    std::vector<std::uint32_t> endpoints;
    endpoints.reserve(static_cast<std::size_t>(m) * 2);
    std::mt19937 rng(seed);
    std::vector<std::uint32_t> attachment;
    attachment.reserve(static_cast<std::size_t>(m) * 2);
    const std::uint32_t initial = std::min<std::uint32_t>(n, 8);
    for (std::uint32_t u = 0; u < initial; ++u) {
        attachment.push_back(u);
        attachment.push_back(u);
    }
    for (std::uint32_t u = initial; u < n; ++u) {
        attachment.push_back(u);
        attachment.push_back(u);
    }
    std::uint64_t produced = 0;
    auto add = [&](std::uint32_t a, std::uint32_t b) {
        if (a == b) {
            return false;
        }
        endpoints.push_back(a);
        endpoints.push_back(b);
        ++produced;
        return true;
    };
    for (std::uint32_t u = 0; u < initial && produced < m; ++u) {
        for (std::uint32_t v = u + 1; v < initial && produced < m; ++v) {
            add(u, v);
        }
    }
    while (produced < m) {
        const std::uint32_t u = rng() % n;
        const std::uint32_t picked =
            attachment[rng() % attachment.size()];
        if (add(u, picked)) {
            attachment.push_back(u);
        }
    }
    return endpoints;
}

}  // namespace

int main(int argc, char** argv) {
    std::uint32_t vertices = 2000000;
    std::uint64_t edges = 25000000;
    std::uint32_t seed = 5489u;
    bool raw_support = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--vertices" && i + 1 < argc) {
            vertices = static_cast<std::uint32_t>(std::stoull(argv[++i]));
        } else if (arg == "--edges" && i + 1 < argc) {
            edges = std::stoull(argv[++i]);
        } else if (arg == "--seed" && i + 1 < argc) {
            seed = static_cast<std::uint32_t>(std::stoul(argv[++i]));
        } else if (arg == "--raw-support") {
            raw_support = true;
        } else {
            std::cerr << "usage: cohesion_bench [--vertices N] [--edges M] "
                         "[--seed S] [--raw-support]\n";
            return 2;
        }
    }

    const auto generation_start = std::chrono::steady_clock::now();
    std::vector<std::uint32_t> endpoints =
        generate_power_law(vertices, edges, seed);
    const auto generation_end = std::chrono::steady_clock::now();

    cohesion::Options options;
    options.include_edge_results = false;
    options.include_initial_triangle_support = raw_support;
    options.compute_level_statistics = true;
    options.strict_vertex_ids = true;

    std::cout << "generated " << endpoints.size() / 2 << " raw edges in "
              << std::chrono::duration<double, std::milli>(
                     generation_end - generation_start)
                     .count()
              << " ms\n";

    const auto start = std::chrono::steady_clock::now();
    cohesion::Result result =
        cohesion::analyze_owned(vertices, endpoints, options);
    const auto end = std::chrono::steady_clock::now();
    const double milliseconds =
        std::chrono::duration<double, std::milli>(end - start).count();

    std::cout << "vertices=" << result.vertex_count
              << " unique_edges=" << result.edge_count
              << " triangles=" << result.triangle_count
              << " max_core=" << result.max_core
              << " max_truss=" << result.max_truss << '\n';
    std::cout << "elapsed_ms=" << milliseconds << '\n';
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
#if defined(__APPLE__)
        const double peak_mib =
            static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);
#else
        const double peak_mib =
            static_cast<double>(usage.ru_maxrss) / 1024.0;
#endif
        std::cout << "peak_rss_mib=" << peak_mib << '\n';
    }
    return 0;
}
