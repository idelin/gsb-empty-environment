#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace remat {

enum class NodeKind : std::uint8_t {
    Forward,
    Backward,
    Auxiliary
};

enum class CommandKind : std::uint8_t {
    Compute,
    Evict,
    Recompute
};

const char* to_string(CommandKind kind) noexcept;
const char* to_string(NodeKind kind) noexcept;

struct Command {
    CommandKind kind = CommandKind::Compute;
    int node = -1;
};

struct Node {
    std::vector<int> deps;
    std::uint64_t mem = 0;
    double flops = 0.0;
    NodeKind kind = NodeKind::Forward;
    bool initial_resident = false;
    bool pinned = false;
    std::string name;
};

struct Graph {
    std::vector<Node> nodes;

    int add_node(std::string name,
                 std::vector<int> deps,
                 std::uint64_t mem,
                 double flops,
                 NodeKind kind = NodeKind::Forward);

    const Node& operator[](int node) const;
    Node& operator[](int node);
    std::size_t size() const noexcept;
};

enum class PlanStatus : std::uint8_t {
    Optimal,
    Feasible,
    Infeasible,
    InvalidInput,
    SearchLimit
};

const char* to_string(PlanStatus status) noexcept;

struct PlanOptions {
    std::size_t beam_width = 192;
    std::size_t exact_node_limit = 20;
    std::size_t max_search_states = 4000000;
    std::size_t max_steps = 0;
    bool try_exact = true;
    bool verify = true;
};

struct Plan {
    PlanStatus status = PlanStatus::Infeasible;
    std::vector<Command> commands;
    std::uint64_t peak_memory = 0;
    double recompute_flops = 0.0;
    double total_flops = 0.0;
    std::uint64_t final_resident_memory = 0;
    std::size_t expanded_states = 0;
    std::string message;

    bool ok() const noexcept;
    bool feasible() const noexcept;
};

struct SimulationOptions {
    bool require_complete = true;
    bool require_canonical_commands = true;
};

struct SimulationResult {
    bool valid = false;
    std::string error;
    std::uint64_t peak_memory = 0;
    std::uint64_t final_resident_memory = 0;
    double recompute_flops = 0.0;
    double total_flops = 0.0;
    std::size_t recompute_count = 0;
    std::vector<std::uint64_t> resident_after;
};

SimulationResult simulate(const Graph& graph,
                          std::uint64_t max_memory,
                          const std::vector<Command>& commands,
                          SimulationOptions options = {});

bool verify_plan(const Graph& graph,
                 std::uint64_t max_memory,
                 const Plan& plan,
                 std::string* error = nullptr);

Plan plan(const Graph& graph,
          std::uint64_t max_memory,
          PlanOptions options = {});

Plan schedule(const Graph& graph,
              std::uint64_t max_memory,
              PlanOptions options = {});

namespace planner {

Plan plan(const Graph& graph,
          std::uint64_t max_memory,
          PlanOptions options = {});

}  // namespace planner

}  // namespace remat
