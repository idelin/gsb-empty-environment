#include "exact_ot.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

struct CaseData {
    std::vector<double> supply;
    std::vector<double> demand;
    std::vector<exact_ot::Edge> edges;
};

exact_ot::Capacity capacity_for(const CaseData& data, size_t extra_edges = 0) {
    exact_ot::Capacity cap;
    cap.max_sources = static_cast<std::uint32_t>(data.supply.size());
    cap.max_targets = static_cast<std::uint32_t>(data.demand.size());
    cap.max_edges = data.edges.size() + extra_edges;
    return cap;
}

exact_ot::ProblemView view_for(const CaseData& data) {
    exact_ot::ProblemView problem;
    problem.source_count = static_cast<std::uint32_t>(data.supply.size());
    problem.target_count = static_cast<std::uint32_t>(data.demand.size());
    problem.supply = data.supply.data();
    problem.demand = data.demand.data();
    problem.edges = data.edges.data();
    problem.edge_count = data.edges.size();
    return problem;
}

void verify_witness(const CaseData& data, const exact_ot::Result& result,
                    double expected_cost) {
    check(result.status == exact_ot::Status::optimal,
          std::string("expected optimal, got ") +
              exact_ot::status_name(result.status));
    if (result.status != exact_ot::Status::optimal) {
        return;
    }
    check(std::abs(result.total_transport_cost - expected_cost) <=
              2e-12 * std::max(1.0, std::abs(expected_cost)),
          "unexpected total transport cost");
    check(result.max_conservation_error <= 2e-12, "conservation error");
    check(result.max_dual_violation <= 2e-12, "dual infeasibility");
    check(result.max_complementarity_error <= 2e-12, "complementarity error");
    check(result.normalized_duality_gap <= 2e-11, "duality gap");

    for (size_t e = 0; e < data.edges.size(); ++e) {
        check(result.edge_flow[e] >= 0.0, "negative flow");
        const auto& edge = data.edges[e];
        const double difference = result.target_potential[edge.target] -
                                  result.source_potential[edge.source];
        check(difference <= edge.cost + 1e-12, "dual constraint");
        if (result.edge_flow[e] > 0.0) {
            check(std::abs(difference - edge.cost) <= 1e-12,
                  "tight edge is not complementary");
        }
    }
}

void test_single_edge() {
    CaseData data{{3.0}, {3.0}, {{0, 0, 7.5}}};
    exact_ot::ExactTransportSolver solver(capacity_for(data));
    verify_witness(data, solver.solve(view_for(data)), 22.5);
}

void test_disconnected_components() {
    CaseData data{{1.0, 2.0, 4.0}, {1.0, 2.0, 4.0},
                  {{0, 0, 1.0}, {1, 1, 0.0}, {2, 2, 2.0}, {0, 0, 1.0}}};
    exact_ot::ExactTransportSolver solver(capacity_for(data));
    verify_witness(data, solver.solve(view_for(data)), 9.0);
}

void test_degenerate_zero_cost_cycle() {
    CaseData data{{1.0, 1.0}, {1.0, 1.0},
                  {{0, 0, 0.0}, {0, 1, 0.0}, {1, 0, 0.0}, {1, 1, 0.0}}};
    exact_ot::ExactTransportSolver solver(capacity_for(data));
    verify_witness(data, solver.solve(view_for(data)), 0.0);
}

void test_tied_costs() {
    CaseData data{{2.0, 2.0}, {2.0, 2.0},
                  {{0, 0, 1.0}, {0, 1, 1.0}, {1, 0, 1.0}, {1, 1, 1.0}}};
    exact_ot::ExactTransportSolver solver(capacity_for(data));
    verify_witness(data, solver.solve(view_for(data)), 4.0);
}

void test_rerouting_path() {
    CaseData data{{1.0, 1.0}, {1.0, 1.0},
                  {{0, 0, 1.0}, {0, 1, 10.0}, {1, 0, 2.0}, {1, 1, 10.0},
                   {1, 1, 3.0}}};
    exact_ot::ExactTransportSolver solver(capacity_for(data));
    verify_witness(data, solver.solve(view_for(data)), 4.0);
}

void test_mass_balance_rejection() {
    CaseData data{{1.0}, {2.0}, {{0, 0, 0.0}}};
    exact_ot::ExactTransportSolver solver(capacity_for(data));
    const auto result = solver.solve(view_for(data));
    check(result.status == exact_ot::Status::infeasible_mass_balance,
          "mass imbalance should be rejected");
}

void test_invalid_inputs() {
    {
        CaseData data{{-1.0}, {1.0}, {{0, 0, 0.0}}};
        exact_ot::ExactTransportSolver solver(capacity_for(data));
        const auto result = solver.solve(view_for(data));
        check(result.status == exact_ot::Status::invalid_mass, "negative mass");
    }
    {
        CaseData data{{1.0}, {1.0}, {{0, 0, -1.0}}};
        exact_ot::ExactTransportSolver solver(capacity_for(data));
        const auto result = solver.solve(view_for(data));
        check(result.status == exact_ot::Status::invalid_cost, "negative cost");
    }
    {
        CaseData data{{std::numeric_limits<double>::quiet_NaN()}, {1.0},
                      {{0, 0, 0.0}}};
        exact_ot::ExactTransportSolver solver(capacity_for(data));
        const auto result = solver.solve(view_for(data));
        check(result.status == exact_ot::Status::non_finite_input, "nan mass");
    }
}

void test_infeasible_support_component() {
    CaseData data{{1.0, 1.0}, {1.0, 1.0}, {{0, 0, 0.0}, {1, 1, 0.0}}};
    CaseData changed = data;
    changed.demand = {0.5, 1.5};
    exact_ot::ExactTransportSolver solver(capacity_for(changed));
    const auto result = solver.solve(view_for(changed));
    check(result.status == exact_ot::Status::infeasible_support,
          "support imbalance");
}

void test_heavy_tail_random() {
    std::mt19937_64 rng(1234567);
    std::uniform_real_distribution<double> exponent(-3.0, 3.0);
    std::uniform_int_distribution<std::uint32_t> target_dist(0, 63);
    std::uniform_int_distribution<int> cost_dist(0, 5);

    CaseData data;
    data.supply.resize(64);
    data.demand.resize(64);
    for (size_t i = 0; i < 64; ++i) {
        data.supply[i] = std::pow(10.0, exponent(rng));
    }
    std::vector<std::uint32_t> permutation(64);
    for (std::uint32_t i = 0; i < 64; ++i) {
        permutation[i] = i;
    }
    for (std::uint32_t i = 0; i + 1 < 64; ++i) {
        const std::uint32_t j = i + static_cast<std::uint32_t>(rng() % (64 - i));
        std::swap(permutation[i], permutation[j]);
    }
    for (std::uint32_t i = 0; i < 64; ++i) {
        data.demand[permutation[i]] = data.supply[i];
        data.edges.push_back(
            {i, permutation[i], static_cast<double>(cost_dist(rng))});
    }
    for (size_t i = 0; i < 64; ++i) {
        for (std::uint32_t target : {target_dist(rng), target_dist(rng)}) {
            data.edges.push_back(
                {static_cast<std::uint32_t>(i), target,
                 static_cast<double>(cost_dist(rng))});
        }
    }
    exact_ot::ExactTransportSolver solver(capacity_for(data));
    const auto result = solver.solve(view_for(data));
    check(result.status == exact_ot::Status::optimal,
          std::string("random instance status: ") +
              exact_ot::status_name(result.status));
    if (result.status != exact_ot::Status::optimal) {
        return;
    }
    if (result.max_conservation_error > 2e-12) {
        std::cerr << "random conservation = " << result.max_conservation_error
                  << "\n";
        for (size_t i = 0; i < data.supply.size(); ++i) {
            double outflow = 0.0;
            for (size_t e = 0; e < data.edges.size(); ++e) {
                if (data.edges[e].source == i) {
                    outflow += result.edge_flow[e];
                }
            }
            if (std::abs(outflow - data.supply[i]) >
                1e-8 * std::max(data.supply[i], 1.0)) {
                std::cerr << "  source " << i << " supply=" << data.supply[i]
                          << " outflow=" << outflow << "\n";
            }
        }
        for (size_t j = 0; j < data.demand.size(); ++j) {
            double inflow = 0.0;
            for (size_t e = 0; e < data.edges.size(); ++e) {
                if (data.edges[e].target == j) {
                    inflow += result.edge_flow[e];
                }
            }
            if (std::abs(inflow - data.demand[j]) >
                1e-8 * std::max(data.demand[j], 1.0)) {
                std::cerr << "  target " << j << " demand=" << data.demand[j]
                          << " inflow=" << inflow << "\n";
            }
        }
    }
    check(result.max_conservation_error <= 2e-12, "random conservation");
    check(result.max_dual_violation <= 2e-12, "random dual feasibility");
    check(result.max_complementarity_error <= 2e-12,
          "random complementarity");
    if (result.normalized_duality_gap > 2e-11) {
        std::cerr << "random gap = " << result.normalized_duality_gap
                  << " primal=" << result.primal_objective
                  << " dual=" << result.dual_objective << "\n";
    }
    check(result.normalized_duality_gap <= 2e-11, "random gap");
}

}  // namespace

int main() {
    std::cerr << "single\n";
    test_single_edge();
    std::cerr << "disconnected\n";
    test_disconnected_components();
    std::cerr << "zero\n";
    test_degenerate_zero_cost_cycle();
    std::cerr << "ties\n";
    test_tied_costs();
    std::cerr << "rerouting\n";
    test_rerouting_path();
    std::cerr << "balance\n";
    test_mass_balance_rejection();
    std::cerr << "invalid\n";
    test_invalid_inputs();
    std::cerr << "support\n";
    test_infeasible_support_component();
    std::cerr << "random\n";
    test_heavy_tail_random();

    if (failures != 0) {
        std::cerr << failures << " test checks failed\n";
        return 1;
    }
    std::cout << "all exact_ot tests passed\n";
    return 0;
}
