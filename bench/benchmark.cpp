#include "exact_ot.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <random>
#include <vector>

namespace {

struct Instance {
    std::vector<double> supply;
    std::vector<double> demand;
    std::vector<exact_ot::Edge> edges;
};

Instance make_instance(std::uint32_t sources, std::uint32_t targets,
                       std::size_t edges_per_source, std::uint64_t seed) {
    Instance instance;
    instance.supply.resize(sources);
    instance.demand.resize(targets);
    instance.edges.reserve(static_cast<std::size_t>(sources) * edges_per_source);

    std::mt19937_64 rng(seed);
    std::uniform_real_distribution<double> exponent(-3.5, 3.5);
    std::uniform_int_distribution<std::uint32_t> target_dist(0, targets - 1);
    std::uniform_int_distribution<int> cost_kind(0, 15);

    for (auto& value : instance.supply) {
        value = std::pow(10.0, exponent(rng));
    }
    std::vector<std::uint32_t> permutation(targets);
    for (std::uint32_t i = 0; i < targets; ++i) {
        permutation[i] = i;
    }
    for (std::uint32_t i = 0; i + 1 < targets; ++i) {
        const std::uint32_t j =
            i + static_cast<std::uint32_t>(rng() % (targets - i));
        std::swap(permutation[i], permutation[j]);
    }
    for (std::uint32_t i = 0; i < std::min(sources, targets); ++i) {
        instance.demand[permutation[i]] = instance.supply[i];
    }
    const std::uint32_t paired = std::min(sources, targets);
    for (std::uint32_t i = paired; i < sources; ++i) {
        instance.demand[permutation[i % targets]] += instance.supply[i];
    }
    for (std::uint32_t j = 0; j < targets; ++j) {
        if (instance.demand[j] == 0.0) {
            instance.demand[j] = 1e-12;
        }
    }

    for (std::uint32_t source = 0; source < sources; ++source) {
        if (source < paired) {
            instance.edges.push_back(
                {source, permutation[source],
                 static_cast<double>(cost_kind(rng))});
        }
        for (std::size_t k = 1; k < edges_per_source; ++k) {
            const int kind = cost_kind(rng);
            double cost;
            if (kind < 3) {
                cost = 0.0;
            } else if (kind < 10) {
                cost = static_cast<double>(kind / 3);
            } else {
                cost = static_cast<double>(kind - 9) + 0.25;
            }
            instance.edges.push_back({source, target_dist(rng), cost});
        }
    }
    return instance;
}

exact_ot::ProblemView make_view(const Instance& instance) {
    exact_ot::ProblemView view;
    view.source_count = static_cast<std::uint32_t>(instance.supply.size());
    view.target_count = static_cast<std::uint32_t>(instance.demand.size());
    view.supply = instance.supply.data();
    view.demand = instance.demand.data();
    view.edges = instance.edges.data();
    view.edge_count = instance.edges.size();
    return view;
}

exact_ot::Capacity make_capacity(const Instance& instance) {
    exact_ot::Capacity capacity;
    capacity.max_sources = static_cast<std::uint32_t>(instance.supply.size());
    capacity.max_targets = static_cast<std::uint32_t>(instance.demand.size());
    capacity.max_edges = instance.edges.size();
    return capacity;
}

double seconds_since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(
               std::chrono::steady_clock::now() - start)
        .count();
}

}  // namespace

int main(int argc, char** argv) {
    const std::uint32_t sources =
        argc > 1 ? static_cast<std::uint32_t>(std::stoul(argv[1])) : 100000;
    const std::uint32_t targets =
        argc > 2 ? static_cast<std::uint32_t>(std::stoul(argv[2])) : sources;
    const std::size_t degree =
        argc > 3 ? static_cast<std::size_t>(std::stoul(argv[3])) : 10;
    const int repetitions = argc > 4 ? std::stoi(argv[4]) : 3;

    Instance instance = make_instance(sources, targets, degree, 0x5eed1234ULL);
    exact_ot::ExactTransportSolver solver(make_capacity(instance));
    const auto problem = make_view(instance);

    const auto warm = solver.solve(problem);
    std::cout << "status=" << exact_ot::status_name(warm.status)
              << " edges=" << instance.edges.size()
              << " rounds=" << warm.scaling_rounds
              << " relabels=" << warm.relabel_count
              << " cost=" << warm.total_transport_cost
              << " dual=" << warm.dual_objective
              << " gap=" << warm.normalized_duality_gap
              << " conservation=" << warm.max_conservation_error
              << " dual_violation=" << warm.max_dual_violation
              << " complementarity=" << warm.max_complementarity_error << '\n';

    double best = 1e9;
    double total = 0.0;
    exact_ot::Result last = warm;
    for (int r = 0; r < repetitions; ++r) {
        const auto start = std::chrono::steady_clock::now();
        last = solver.solve(problem);
        const double elapsed = seconds_since(start);
        best = std::min(best, elapsed);
        total += elapsed;
        std::cout << "run " << r + 1 << ": " << elapsed * 1000.0 << " ms\n";
    }
    std::cout << "best_ms=" << best * 1000.0
              << " avg_ms=" << (total / repetitions) * 1000.0 << '\n';
    return last.status == exact_ot::Status::optimal ? 0 : 2;
}
