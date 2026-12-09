#include "cpm/cpm.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <mach/mach.h>
#include <sys/resource.h>
#include <unistd.h>
#else
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace {

constexpr std::uint32_t kNodes = 1'500'000U;
constexpr std::uint32_t kEdges = 8'000'000U;
constexpr std::uint32_t kPerturbations = 200'000U;

cpm::Graph make_large_graph() {
    cpm::Graph graph;
    graph.node_count = kNodes;
    graph.duration.resize(kNodes);
    graph.edge_from.reserve(kEdges);
    graph.edge_to.reserve(kEdges);
    graph.edge_delay.reserve(kEdges);

    std::mt19937_64 rng(0x5EED'C0FFEEULL);
    for (std::uint32_t node = 0; node < kNodes; ++node) {
        double duration = 0.5 + static_cast<double>(rng() % 1000U) / 100.0;
        if (node == 0) duration = 1.0e12;
        if (node % 33'333U == 0 && node != 0) duration *= 1.0e3;
        if (node % 100'000U == 0) duration = 1.0e-9;
        graph.duration[node] = duration;
    }

    auto add_edge = [&](std::uint32_t from, std::uint32_t to, double delay) {
        graph.edge_from.push_back(from);
        graph.edge_to.push_back(to);
        graph.edge_delay.push_back(delay);
    };

    // Deep serial backbone: 1,499,999 edges and more than 100,000 levels.
    for (std::uint32_t edge = 0; edge + 1U < kNodes; ++edge) {
        const double delay = (edge % 100'000U == 0) ? 1.0e-6 : 0.1;
        add_edge(edge, edge + 1U, delay);
    }

    // Dense local forward edges: offsets 2..5 contribute 4N-14 edges.
    for (std::uint32_t offset = 2; offset <= 5; ++offset) {
        for (std::uint32_t from = 0; from + offset < kNodes; ++from) {
            const double delay =
                0.05 * static_cast<double>(offset - 1U) +
                0.001 * static_cast<double>(from % 7U);
            add_edge(from, from + offset, delay);
        }
    }

    // One additional offset-6 block, exactly 300,015 edges.
    for (std::uint32_t from = 0; from < 300'015U; ++from) {
        add_edge(from, from + 6U, 0.07);
    }

    // High fanout: one hub reaches 100,000 later nodes.
    for (std::uint32_t index = 0; index < 100'000U; ++index) {
        add_edge(100U, 200'000U + index,
                 0.001 * static_cast<double>(index % 100U));
    }

    // High fan-in: 100,000 earlier nodes converge on one merge node.
    for (std::uint32_t index = 0; index < 100'000U; ++index) {
        add_edge(800'000U + index, 1'000'000U,
                 0.01 * static_cast<double>(index % 50U));
    }

    if (graph.edge_from.size() != kEdges) {
        std::fprintf(stderr, "generator produced %zu edges, expected %u\n",
                     graph.edge_from.size(), kEdges);
        std::exit(2);
    }
    return graph;
}

std::vector<cpm::Perturbation> make_perturbations() {
    std::vector<cpm::Perturbation> perturbations;
    perturbations.reserve(kPerturbations);
    for (std::uint32_t index = 0; index < kPerturbations; ++index) {
        if ((index & 1U) == 0) {
            const std::uint32_t node =
                static_cast<std::uint32_t>(
                    (static_cast<std::uint64_t>(index) * 1'000'003ULL) %
                    kNodes);
            double delta = 0.01 + static_cast<double>(index % 1'000U) * 0.001;
            if (index % 997U == 0) delta *= 1.0e3;
            perturbations.push_back(cpm::Perturbation::node_delta(node, delta));
        } else {
            const std::uint32_t edge =
                static_cast<std::uint32_t>(
                    (static_cast<std::uint64_t>(index) * 1'047'29ULL) %
                    kEdges);
            double delta = 0.001 + static_cast<double>(index % 500U) * 0.01;
            if (index % 991U == 0) delta *= 1.0e2;
            perturbations.push_back(cpm::Perturbation::edge_delta(edge, delta));
        }
    }
    return perturbations;
}

std::uint64_t peak_rss_bytes() {
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) != 0) return 0;
#if defined(__APPLE__)
    // Darwin reports ru_maxrss in bytes for this API on current macOS.
    return static_cast<std::uint64_t>(usage.ru_maxrss);
#else
    // Linux reports kilobytes.
    return static_cast<std::uint64_t>(usage.ru_maxrss) * 1024ULL;
#endif
}

} // namespace

int main(int argc, char** argv) {
    const bool generic_mode = argc > 1 && std::string(argv[1]) == "--generic";
    const bool generic_all_mode =
        argc > 1 && std::string(argv[1]) == "--generic-all";
    std::printf("cpm_scale_bench nodes=%u edges=%u perturbations=%u\n",
                kNodes, kEdges, kPerturbations);

    cpm::Graph graph = make_large_graph();
    std::vector<cpm::Perturbation> perturbations = make_perturbations();
    if (generic_mode && !perturbations.empty()) {
        perturbations[0].value = -1.0;
    }
    if (generic_all_mode) {
        for (cpm::Perturbation& perturbation : perturbations) {
            perturbation.value = -std::abs(perturbation.value) - 0.01;
        }
    }
    std::printf("generation_done graph_edges=%zu perturbation_bytes=%zu\n",
                graph.edge_from.size(),
                perturbations.size() * sizeof(cpm::Perturbation));

    const auto start = std::chrono::steady_clock::now();
    cpm::BatchResult result =
        cpm::solve_batch(std::move(graph), perturbations);
    const auto finish = std::chrono::steady_clock::now();
    const double elapsed_ms =
        std::chrono::duration<double, std::milli>(finish - start).count();
    const std::uint64_t rss_bytes = peak_rss_bytes();

    std::uint64_t negative_total_slack = 0;
    std::uint64_t negative_free_slack = 0;
    std::uint64_t nonfinite_effects = 0;
    std::uint64_t monotonic_violations = 0;
    const double base_duration = result.timing.makespan;
    const double monotonic_tolerance = 1.0e-9 * std::max(1.0, base_duration);

    for (double slack : result.timing.total_float) {
        if (!std::isfinite(slack) || slack < 0.0) ++negative_total_slack;
    }
    for (double slack : result.timing.free_float) {
        if (!std::isfinite(slack) || slack < 0.0) ++negative_free_slack;
    }
    for (std::size_t index = 0; index < result.effects.size(); ++index) {
        const cpm::PerturbationResult& effect = result.effects[index];
        if (!std::isfinite(effect.new_makespan) ||
            !std::isfinite(effect.increment)) {
            ++nonfinite_effects;
        }
        if (!generic_mode && !generic_all_mode &&
            effect.new_makespan + monotonic_tolerance < base_duration) {
            ++monotonic_violations;
        }
        if (effect.increment != effect.new_makespan - base_duration) {
            ++monotonic_violations;
        }
    }

    std::printf("RESULT elapsed_ms=%.3f limit_ms=380.000 time_ok=%s\n",
                elapsed_ms, elapsed_ms <= 380.0 ? "true" : "false");
    std::printf("RESULT makespan=%.17g critical_nodes=%zu\n",
                base_duration,
                static_cast<std::size_t>(
                    std::count(result.timing.critical.begin(),
                               result.timing.critical.end(), 1U)));
    std::printf("RESULT peak_rss_bytes=%llu peak_rss_mib=%.2f limit_mib=343.33 "
                "memory_ok=%s\n",
                static_cast<unsigned long long>(rss_bytes),
                static_cast<double>(rss_bytes) / (1024.0 * 1024.0),
                rss_bytes <= 360ULL * 1000ULL * 1000ULL ? "true" : "false");
    std::printf("CHECKS negative_total_slack=%llu negative_free_slack=%llu "
                "nonfinite_effects=%llu consistency_violations=%llu\n",
                static_cast<unsigned long long>(negative_total_slack),
                static_cast<unsigned long long>(negative_free_slack),
                static_cast<unsigned long long>(nonfinite_effects),
                static_cast<unsigned long long>(monotonic_violations));
    std::printf("THROUGHPUT graph_edges_per_ms=%.0f perturbations_per_ms=%.1f "
                "speedup_vs_50s=%.1fx\n",
                static_cast<double>(kEdges) / elapsed_ms,
                static_cast<double>(kPerturbations) / elapsed_ms,
                50'000.0 / elapsed_ms);

    const bool ok = elapsed_ms <= 380.0 &&
                    rss_bytes <= 360ULL * 1000ULL * 1000ULL &&
                    negative_total_slack == 0 &&
                    negative_free_slack == 0 &&
                    nonfinite_effects == 0 &&
                    monotonic_violations == 0 &&
                    result.effects.size() == kPerturbations;
    std::printf("MODE %s\n", generic_all_mode ? "generic-all-negative"
                                          : generic_mode ? "one-slow-top2"
                                                         : "positive-fast");
    std::printf("BENCH_STATUS %s\n", ok ? "PASS" : "FAIL");
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
