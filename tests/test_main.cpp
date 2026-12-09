#include "gsb/generalized_gain_flow.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

using namespace gsb::ggf;

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("FAIL %s:%d: %s\n", file, line, expression);
    }
}

#define CHECK(condition) check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

struct CaseResult {
    Status status;
    Stats stats;
    CertificateReport report;
    std::vector<double> flows;
    std::vector<double> prices;
};

CaseResult solve_case(int n, int sink, std::vector<Arc> arcs, Mode mode, int source = -1,
                      Workspace* workspace = nullptr) {
    static Workspace default_workspace(64, 128);
    Workspace& ws = workspace != nullptr ? *workspace : default_workspace;
    Solver solver(ws);
    CaseResult result;
    result.flows.assign(arcs.size(), 0.0);
    result.prices.assign(n, 1.0);
    ProblemView problem{n, sink, source, mode, arcs};
    result.status = solver.solve(problem, result.flows, result.prices, {}, Options{}, &result.stats);
    result.report = verify_certificate(problem, result.flows, result.prices, 1.0e-12);
    return result;
}

void test_wide_gain_cycle_certificate() {
    std::vector<Arc> arcs = {
        {0, 1, 1.0, 2.0},
        {1, 0, 1.0, 2.0},
        {1, 2, 10.0, 1.0},
    };
    CaseResult result = solve_case(3, 2, arcs, Mode::SinkConservation);
    CHECK(result.status == Status::Ok);
    CHECK(std::abs(result.stats.sink_net_inflow - 1.5) < 1.0e-12);
    CHECK(result.report.valid);
    CHECK(result.report.relative_gap <= 1.0e-10);
    CHECK(result.report.reduced_gain_violation <= 1.0e-12);
    CHECK(result.report.conservation_error <= 1.0e-12);
    CHECK(result.report.capacity_error <= 1.0e-12);
    CHECK(std::abs(result.flows[0] - 1.0) < 1.0e-12);
    CHECK(std::abs(result.flows[1] - 0.5) < 1.0e-12);
    CHECK(std::abs(result.flows[2] - 1.5) < 1.0e-12);
}

void test_source_gain_path() {
    std::vector<Arc> arcs = {
        {0, 1, 10.0, 1.0},
        {1, 2, 5.0, 2.0},
    };
    CaseResult result = solve_case(3, 2, arcs, Mode::SourceSink, 0);
    CHECK(result.status == Status::Ok);
    CHECK(std::abs(result.stats.sink_net_inflow - 10.0) < 1.0e-12);
    CHECK(result.report.valid);
    CHECK(result.report.relative_gap <= 1.0e-10);
    CHECK(result.report.reduced_gain_violation <= 1.0e-12);
}

void test_parallel_zero_and_self_loops() {
    std::vector<Arc> arcs = {
        {0, 1, 0.0, 1.0},
        {0, 1, 3.0, 1.0},
        {0, 1, 4.0, 1.0},
        {1, 2, 2.0, 0.5},
        {2, 3, 2.0, 2.0},
        {3, 4, 100.0, 1.0},
        {2, 2, 1.0, 1.5},
        {4, 4, 1.0, 1.0},
    };
    CaseResult result = solve_case(5, 4, arcs, Mode::SinkConservation);
    CHECK(result.status == Status::Ok);
    CHECK(std::abs(result.stats.sink_net_inflow - 1.0) < 1.0e-12);
    CHECK(result.report.valid);
    CHECK(result.report.conservation_error <= 1.0e-12);
    CHECK(result.report.capacity_error <= 1.0e-12);
    CHECK(result.report.reduced_gain_violation <= 1.0e-12);
}

void test_no_sink_path_and_isolated_cycle() {
    {
        std::vector<Arc> arcs;
        CaseResult result = solve_case(3, 2, arcs, Mode::SinkConservation);
        CHECK(result.status == Status::Ok);
        CHECK(result.stats.sink_net_inflow == 0.0);
        CHECK(result.report.valid);
    }
    {
        std::vector<Arc> arcs = {
            {0, 1, 1.0, 2.0},
            {1, 0, 1.0, 2.0},
        };
        CaseResult result = solve_case(3, 2, arcs, Mode::SinkConservation);
        CHECK(result.status == Status::Ok);
        CHECK(result.stats.sink_net_inflow == 0.0);
        for (double flow : result.flows) CHECK(flow == 0.0);
        CHECK(result.report.capacity_error <= 1.0e-12);
    }
}

void test_near_one_critical_cycle() {
    const double critical_product = std::expm1(1.0e-12);
    const double factor = std::pow(1.0 + critical_product, 1.0 / 4.0);
    std::vector<Arc> arcs = {
        {0, 1, 1.0e6, factor},
        {1, 2, 1.0e6, factor},
        {2, 3, 1.0e6, factor},
        {3, 0, 1.0e6, factor},
        {0, 4, 1.0e9, 1.0},
    };
    CaseResult result = solve_case(5, 4, arcs, Mode::SinkConservation);
    CHECK(result.status == Status::Ok);
    CHECK(result.report.valid);
    CHECK(result.report.relative_gap <= 1.0e-10);
    CHECK(result.report.reduced_gain_violation <= 1.0e-12);
    CHECK(result.stats.sink_net_inflow > 0.0);
}

void test_invalid_inputs() {
    Workspace ws(16, 32);
    Solver solver(ws);
    std::vector<double> flows(4, 0.0), prices(3, 1.0);
    std::vector<Arc> valid = {{0, 1, 1.0, 1.0}, {1, 2, 1.0, 1.0}};
    ProblemView problem{3, 2, -1, Mode::SinkConservation, valid};
    CHECK(solver.solve(problem, flows, prices) == Status::Ok);

    std::vector<Arc> bad_gain_zero = {{0, 1, 1.0, 0.0}, {1, 2, 1.0, 1.0}};
    ProblemView p0{3, 2, -1, Mode::SinkConservation, bad_gain_zero};
    CHECK(solver.solve(p0, flows, prices) == Status::InvalidArgument);

    std::vector<Arc> bad_gain_negative = {{0, 1, 1.0, -2.0}};
    ProblemView p1{3, 2, -1, Mode::SinkConservation, bad_gain_negative};
    CHECK(solver.solve(p1, flows, prices) == Status::InvalidArgument);

    std::vector<Arc> bad_gain_nan = {{0, 1, 1.0, std::nan("")}};
    ProblemView p2{3, 2, -1, Mode::SinkConservation, bad_gain_nan};
    CHECK(solver.solve(p2, flows, prices) == Status::InvalidArgument);

    std::vector<Arc> bad_capacity = {{0, 1, -1.0, 1.0}};
    ProblemView p3{3, 2, -1, Mode::SinkConservation, bad_capacity};
    CHECK(solver.solve(p3, flows, prices) == Status::InvalidArgument);

    std::vector<Arc> bad_endpoint = {{0, 3, 1.0, 1.0}};
    ProblemView p4{3, 2, -1, Mode::SinkConservation, bad_endpoint};
    CHECK(solver.solve(p4, flows, prices) == Status::InvalidArgument);

    ProblemView bad_sink{3, 9, -1, Mode::SinkConservation, valid};
    CHECK(solver.solve(bad_sink, flows, prices) == Status::InvalidArgument);
}

void test_workspace_reuse() {
    Workspace ws(12, 24);
    std::vector<double> flows(8, 0.0), prices(6, 1.0);
    Solver solver(ws);

    std::vector<Arc> first = {{0, 1, 2.0, 2.0}, {1, 5, 3.0, 1.0}};
    ProblemView p1{6, 5, 0, Mode::SourceSink, first};
    Stats s1;
    CHECK(solver.solve(p1, flows, prices, {}, Options{}, &s1) == Status::Ok);
    CHECK(std::abs(s1.sink_net_inflow - 3.0) < 1.0e-12);

    std::vector<Arc> second = {
        {0, 1, 1.0, 2.0}, {1, 0, 1.0, 2.0}, {1, 5, 10.0, 1.0},
    };
    flows.assign(second.size(), 0.0);
    prices.assign(6, 1.0);
    ProblemView p2{6, 5, -1, Mode::SinkConservation, second};
    Stats s2;
    CHECK(solver.solve(p2, flows, prices, {}, Options{}, &s2) == Status::Ok);
    CHECK(std::abs(s2.sink_net_inflow - 1.5) < 1.0e-12);

    std::vector<Arc> third;
    flows.assign(0, 0.0);
    ProblemView p3{6, 5, -1, Mode::SinkConservation, third};
    CHECK(solver.solve(p3, flows, prices) == Status::Ok);
}

void test_random_small_invariants() {
    std::mt19937_64 rng(0x5eed'1234);
    Workspace ws(16, 64);
    for (int trial = 0; trial < 200; ++trial) {
        const int n = 2 + static_cast<int>(rng() % 9);
        const int sink = n - 1;
        const int m = static_cast<int>(rng() % 24);
        std::vector<Arc> arcs;
        arcs.reserve(m);
        std::uniform_real_distribution<double> cap_dist(0.0, 20.0);
        std::uniform_real_distribution<double> gain_dist(0.25, 4.0);
        for (int i = 0; i < m; ++i) {
            int from = static_cast<int>(rng() % n);
            int to = static_cast<int>(rng() % n);
            double capacity = cap_dist(rng);
            if (rng() % 17 == 0) capacity = 0.0;
            double gain = gain_dist(rng);
            if (rng() % 11 == 0) gain = 1.0 + 1.0e-12 * (rng() % 7 + 1);
            arcs.push_back({from, to, capacity, gain});
        }
        const Mode mode = (trial % 2 == 0) ? Mode::SinkConservation : Mode::SourceSink;
        const int source = (mode == Mode::SourceSink) ? 0 : -1;
        CaseResult result = solve_case(n, sink, arcs, mode, source, &ws);
        CHECK(result.status == Status::Ok);
        CHECK(result.report.conservation_error <= 1.0e-10);
        CHECK(result.report.capacity_error <= 1.0e-12);
        CHECK(std::isfinite(result.stats.sink_net_inflow));
        for (double flow : result.flows) {
            CHECK(std::isfinite(flow) && flow >= -1.0e-12);
        }
    }
}

} // namespace

int main() {
    test_wide_gain_cycle_certificate();
    test_source_gain_path();
    test_parallel_zero_and_self_loops();
    test_no_sink_path_and_isolated_cycle();
    test_near_one_critical_cycle();
    test_invalid_inputs();
    test_workspace_reuse();
    test_random_small_invariants();

    std::printf("tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
