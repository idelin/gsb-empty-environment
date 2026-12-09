#pragma once

#include <cstddef>
#include <cstdint>

namespace exact_ot {

struct Edge {
    std::uint32_t source = 0;
    std::uint32_t target = 0;
    double cost = 0.0;
};

struct ProblemView {
    std::uint32_t source_count = 0;
    std::uint32_t target_count = 0;
    const double* supply = nullptr;
    const double* demand = nullptr;
    const Edge* edges = nullptr;
    std::size_t edge_count = 0;
};

struct Capacity {
    std::uint32_t max_sources = 0;
    std::uint32_t max_targets = 0;
    std::size_t max_edges = 0;
};

enum class Status : std::uint8_t {
    optimal = 0,
    infeasible_mass_balance,
    infeasible_support,
    invalid_mass,
    invalid_cost,
    non_finite_input,
    insufficient_capacity,
    numerical_failure
};

struct HallCertificate {
    bool available = false;
    const std::uint8_t* source_mask = nullptr;
    const std::uint32_t* source_indices = nullptr;
    std::size_t source_index_count = 0;
    double subset_supply = 0.0;
    double reachable_demand = 0.0;
};

struct SolutionView {
    double* edge_flow = nullptr;
    std::size_t edge_flow_capacity = 0;
    double* source_potential = nullptr;
    std::size_t source_potential_capacity = 0;
    double* target_potential = nullptr;
    std::size_t target_potential_capacity = 0;
    std::uint8_t* violating_source_mask = nullptr;
    std::size_t violating_source_mask_capacity = 0;
    std::uint32_t* violating_source_indices = nullptr;
    std::size_t violating_source_index_capacity = 0;
};

// The result pointers refer to storage owned by the Solver and remain valid
// until the next call to solve() on that Solver.
struct Result {
    Status status = Status::invalid_mass;
    std::size_t error_index = 0;
    const double* edge_flow = nullptr;
    const double* source_potential = nullptr;
    const double* target_potential = nullptr;
    HallCertificate hall_certificate{};
    double total_transport_cost = 0.0;
    double primal_objective = 0.0;
    double dual_objective = 0.0;
    double normalized_duality_gap = 0.0;
    double max_conservation_error = 0.0;
    double max_dual_violation = 0.0;
    double max_complementarity_error = 0.0;
    std::size_t scaling_rounds = 0;
    std::size_t relabel_count = 0;
};

class ExactTransportSolver {
public:
    ExactTransportSolver();
    explicit ExactTransportSolver(const Capacity& capacity);
    ~ExactTransportSolver();

    ExactTransportSolver(const ExactTransportSolver&) = delete;
    ExactTransportSolver& operator=(const ExactTransportSolver&) = delete;
    ExactTransportSolver(ExactTransportSolver&&) noexcept;
    ExactTransportSolver& operator=(ExactTransportSolver&&) noexcept;

    // Allocation is confined to configure(). Matching capacity avoids any
    // allocation in subsequent solve() calls.
    void configure(const Capacity& capacity);
    Capacity capacity() const;

    // The optional output view is filled when supplied. Potentials use the
    // convention target_potential[t] - source_potential[s] <= cost(s,t).
    Result solve(const ProblemView& problem);
    Result solve(const ProblemView& problem, const SolutionView& output);

private:
    struct Impl;
    Impl* impl_;
};

const char* status_name(Status status);

}  // namespace exact_ot
