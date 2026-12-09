#include "gsb/generalized_gain_flow.hpp"

#include <cstdio>
#include <vector>

using namespace gsb::ggf;

static void run_case(const char* name, int n, int sink, std::vector<Arc> arcs, Mode mode, int source = -1) {
    Workspace ws(n + 4, static_cast<int>(arcs.size()) + 4);
    Solver solver(ws);
    std::vector<double> flow(arcs.size(), 0.0), price(n, 1.0), logp(n, 0.0);
    ProblemView problem{n, sink, source, mode, arcs};
    Stats stats;
    Status status = solver.solve(problem, flow, price, logp, Options{}, &stats);
    CertificateReport report = verify_certificate(problem, flow, price, 1e-12);
    std::printf("CASE %s status=%s F=%.17g dual=%.17g gap=%.3e cons=%.3e cap=%.3e red=%.3e aug=%llu cyc=%llu ms=%.3f ws=%zuB/arc=%.1f\n",
                name, status_name(status), stats.sink_net_inflow, stats.dual_upper_bound,
                stats.relative_gap, stats.conservation_error, stats.capacity_error,
                stats.reduced_gain_violation,
                static_cast<unsigned long long>(stats.source_augmentations),
                static_cast<unsigned long long>(stats.cycle_structures),
                stats.solve_seconds * 1000.0, stats.workspace_bytes,
                arcs.empty() ? 0.0 : static_cast<double>(stats.workspace_bytes) / arcs.size());
    std::printf("  flows:");
    for (double f : flow) std::printf(" %.12g", f);
    std::printf("\n  prices:");
    for (double p : price) std::printf(" %.12g", p);
    std::printf("\n  logp:");
    for (double p : logp) std::printf(" %.12g", p);
    std::printf("\n  report valid=%d F=%.17g U=%.17g gap=%.3e red=%.3e residual=%zu\n",
                report.valid, report.sink_net_inflow, report.dual_upper_bound,
                report.relative_gap, report.reduced_gain_violation, report.residual_arc_count);
}

int main() {
    run_case("cycle-exit-wide", 3, 2, {
        {0, 1, 1.0, 2.0},
        {1, 0, 1.0, 2.0},
        {1, 2, 10.0, 1.0},
    }, Mode::SinkConservation);

    run_case("cycle-exit-bottleneck", 3, 2, {
        {0, 1, 1.0, 2.0},
        {1, 0, 1.0, 2.0},
        {1, 2, 1.0, 1.0},
    }, Mode::SinkConservation);

    run_case("isolated-positive-cycle", 3, 2, {
        {0, 1, 1.0, 2.0},
        {1, 0, 1.0, 2.0},
    }, Mode::SinkConservation);

    run_case("source-path-gain", 3, 2, {
        {0, 1, 10.0, 1.0},
        {1, 2, 5.0, 2.0},
    }, Mode::SourceSink, 0);

    run_case("zero-cap-parallel-self", 5, 4, {
        {0, 1, 0.0, 1.0},
        {0, 1, 3.0, 1.0},
        {0, 1, 4.0, 1.0},
        {1, 2, 2.0, 0.5},
        {2, 3, 2.0, 2.0},
        {3, 4, 100.0, 1.0},
        {2, 2, 1.0, 1.5},
        {4, 4, 1.0, 1.0},
    }, Mode::SinkConservation);
    return 0;
}
