#include "gsb/generalized_gain_flow.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <string_view>
#include <vector>

using namespace gsb::ggf;

namespace {

constexpr int kNodes = 50000;
constexpr int kArcs = 200000;
constexpr int kSink = kNodes - 1;
constexpr int kRings = 4;
constexpr int kRingNodes = 6;
constexpr int kLossClusters = 128;
constexpr int kDagStart = 40000;

struct Rng {
    std::uint64_t state = 0x1234'5678'9abc'def0ULL;
    std::uint64_t next_u64() noexcept {
        std::uint64_t x = state;
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        state = x; return x;
    }
    double unit() noexcept { return static_cast<double>(next_u64() >> 11) / 9007199254740992.0; }
    int integer(int n) noexcept { return static_cast<int>(next_u64() % static_cast<std::uint64_t>(n)); }
    double log_uniform(double lo, double hi) noexcept {
        return std::exp(std::log(lo) + unit() * (std::log(hi) - std::log(lo)));
    }
};

void add(std::vector<Arc>& arcs, int from, int to, double cap, double gain) {
    if (static_cast<int>(arcs.size()) < kArcs) arcs.push_back({from, to, cap, gain});
}

std::vector<Arc> build(Rng& rng) {
    std::vector<Arc> arcs;
    arcs.reserve(kArcs);

    for (int ring = 0; ring < kRings; ++ring) {
        const int base = ring * kRingNodes;
        const int size = 4 + (ring % 3);
        double log_product;
        if (ring % 4 == 0) log_product = std::log1p(1.0e-12 * (1 + ring % 3));
        else if (ring % 4 == 1) log_product = std::log1p(0.01 * (1 + ring % 3));
        else if (ring % 4 == 2) log_product = std::log(10.0) * (1.0 + 0.25 * (ring % 3));
        else log_product = std::log(100.0) * (1.0 + 0.2 * (ring % 3));
        const double gain = std::exp(log_product / size);
        const double cap = rng.log_uniform(1.0e2, 1.0e8);
        for (int j = 0; j < size; ++j) {
            add(arcs, base + j, base + (j + 1) % size,
                cap * (0.75 + 0.5 * rng.unit()), gain);
        }
        add(arcs, base, kSink, 1.0e9 * (0.5 + rng.unit()), 1.0);
    }

    for (int cluster = 0; cluster < kLossClusters; ++cluster) {
        const int base = 30000 + cluster * 4;
        const double gain = rng.log_uniform(1.0e-4, 0.9);
        for (int j = 0; j < 4; ++j) {
            add(arcs, base + j, base + (j + 1) % 4,
                rng.log_uniform(1.0, 1.0e7), gain);
        }
    }

    for (int i = 0; i < 2; ++i) {
        const int base = 1000 + i * 6;
        add(arcs, base, base + 1, 1.0e4, 1.0e4);
        add(arcs, base + 1, base, 1.0e4, 1.0e4);
        add(arcs, base, kSink, 1.0e9, 1.0);
    }

    const int dag_pool = kNodes - kDagStart;

    for (int i = 0; i < 200; ++i) {
        const int u = kDagStart + rng.integer(kNodes - kDagStart);
        add(arcs, u, u, 0.0, rng.log_uniform(1.0e-4, 1.0e4));
    }
    for (int i = 0; i < 100; ++i) {
        const int v = rng.integer(kNodes);
        add(arcs, v, v,
            rng.log_uniform(1.0e-2, 1.0e8), 1.0);
    }

    while (static_cast<int>(arcs.size()) < kArcs) {
        const int u = kDagStart + rng.integer(dag_pool - 1);
        const int span = kNodes - u - 1;
        const int v = u + 1 + rng.integer(std::max(1, span));
        add(arcs, u, v, rng.log_uniform(1.0e-4, 1.0e4), 1.0);
    }
    return arcs;
}

double median(std::vector<double> v) { std::sort(v.begin(), v.end()); return v[v.size() / 2]; }

} // namespace

int main(int argc, char** argv) {
    int reps = 11;
    for (int i = 1; i < argc; ++i) if (std::string_view(argv[i]) == "--reps" && i + 1 < argc) reps = std::atoi(argv[++i]);
    Rng rng;
    auto t0 = std::chrono::steady_clock::now();
    std::vector<Arc> arcs = build(rng);
    double gen_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("generated n=%d m=%zu rings=%d gen=%.3f ms\n", kNodes, arcs.size(), kRings, gen_ms);
    if (static_cast<int>(arcs.size()) != kArcs) return 2;

    Workspace ws(kNodes, kArcs);
    Solver solver(ws);
    std::vector<double> flows(arcs.size()), prices(kNodes), logs(kNodes);
    ProblemView problem{kNodes, kSink, -1, Mode::SinkConservation, arcs};
    Options options;
    Stats stats;
    for (int warm = 0; warm < 3; ++warm) {
        Status st = solver.solve(problem, flows, prices, logs, options, &stats);
        if (st != Status::Ok) {
            std::fprintf(stderr, "warmup failed %s F=%g U=%g red=%g cyc=%llu\n",
                         status_name(st), stats.sink_net_inflow, stats.dual_upper_bound,
                         stats.reduced_gain_violation, (unsigned long long)stats.cycle_structures);
            return 3;
        }
    }
    std::vector<double> times;
    for (int rep = 0; rep < reps; ++rep) {
        Status st = solver.solve(problem, flows, prices, logs, options, &stats);
        if (st != Status::Ok) {
            std::fprintf(stderr, "timed failed %s F=%g U=%g gap=%g red=%g cyc=%llu\n",
                         status_name(st), stats.sink_net_inflow, stats.dual_upper_bound,
                         stats.relative_gap, stats.reduced_gain_violation,
                         (unsigned long long)stats.cycle_structures);
            return 3;
        }
        times.push_back(stats.solve_seconds * 1000.0);
    }
    CertificateReport report = verify_certificate(problem, flows, prices, 1e-12);
    std::sort(times.begin(), times.end());
    double mean = std::accumulate(times.begin(), times.end(), 0.0) / times.size();
    std::printf("time ms min=%.3f median=%.3f mean=%.3f max=%.3f\n", times.front(), median(times), mean, times.back());
    std::printf("F=%.17g U=%.17g gap=%.3e valid=%d\n", report.sink_net_inflow, report.dual_upper_bound, report.relative_gap, report.valid);
    std::printf("errors cons=%.3e cap=%.3e red=%.3e residual=%zu\n", report.conservation_error, report.capacity_error, report.reduced_gain_violation, report.residual_arc_count);
    std::printf("cycles=%llu relax=%llu bytes/arc=%.2f maxlog=%.2f\n",
                (unsigned long long)stats.cycle_structures, (unsigned long long)stats.relaxations,
                double(stats.workspace_bytes) / arcs.size(), stats.max_log_price);
    bool ok = report.valid && report.conservation_error <= 1e-12 && report.capacity_error <= 1e-12 &&
              report.reduced_gain_violation <= 1e-12 && report.relative_gap <= 1e-10 &&
              times.front() <= 320 && median(times) <= 320;
    std::printf(ok ? "FARM_BENCH_OK\n" : "FARM_BENCH_FAIL\n");
    return ok ? 0 : 4;
}
