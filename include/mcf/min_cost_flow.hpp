#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#if !defined(__SIZEOF_INT128__)
#error "mcf requires a C++20 compiler with 128-bit integer support"
#endif

namespace mcf {

using WideCost = __int128_t;
using VertexId = std::uint32_t;

inline constexpr std::size_t kNoArc = static_cast<std::size_t>(-1);

enum class Status : std::uint8_t {
  Optimal = 0,
  Infeasible = 1,
  NegativeCycle = 2,
  SupplyMismatch = 3,
  InvalidInput = 4,
  CostOverflow = 5,
  InternalError = 6,

  Ok = Optimal,
  HasNegativeCycle = NegativeCycle,
};

const char* statusName(Status status) noexcept;

enum class NegativeCyclePolicy : std::uint8_t {
  Report = 0,
  Optimize = 1,
};

enum class Algorithm : std::uint8_t {
  Auto = 0,
  NetworkSimplex = 1,
  CostScaling = 2,
  SuccessiveShortestPath = 3,
};

struct Arc {
  std::int64_t from;
  std::int64_t to;
  std::uint64_t capacity;
  std::int64_t cost;
};

struct Problem {
  std::size_t vertex_count = 0;
  const Arc* arcs = nullptr;
  std::size_t arc_count = 0;
  const std::int64_t* supplies = nullptr;
};

struct SolveOptions {
  NegativeCyclePolicy negative_cycle_policy = NegativeCyclePolicy::Report;
  Algorithm algorithm = Algorithm::Auto;
};

struct SolveResult {
  Status status = Status::InvalidInput;
  WideCost total_cost = 0;

  const std::uint64_t* flows = nullptr;
  const WideCost* potentials = nullptr;

  std::size_t vertex_count = 0;
  std::size_t arc_count = 0;
  std::size_t phases = 0;
  std::size_t relabels = 0;
  std::size_t pushes = 0;

  bool optimal() const noexcept { return status == Status::Optimal; }
};

class Solver {
 public:
  Solver() = default;
  ~Solver() = default;

  Solver(const Solver&) = delete;
  Solver& operator=(const Solver&) = delete;
  Solver(Solver&&) noexcept = default;
  Solver& operator=(Solver&&) noexcept = default;

  void reserve(std::size_t max_vertices, std::size_t max_arcs);
  void release() noexcept;

  SolveResult solve(const Problem& problem,
                    SolveOptions options = {});

  SolveResult solve(std::size_t vertex_count,
                    const Arc* arcs,
                    std::size_t arc_count,
                    const std::int64_t* supplies,
                    SolveOptions options = {});

  std::size_t prepared_vertices() const noexcept { return max_vertices_; }
  std::size_t prepared_arcs() const noexcept { return max_arcs_; }
  std::size_t workspace_bytes() const noexcept;

 private:
  void ensureCapacity(std::size_t vertex_count, std::size_t arc_count);
  bool runNegativeCycleCheck();
  bool runFeasibilityMaxFlow(WideCost total_supply);
  bool runSuccessiveShortestPath(WideCost total_supply);
  WideCost runZeroReducedBlockingFlow();
  Status runNetworkSimplex(const Problem& problem,
                           NegativeCyclePolicy policy,
                           WideCost& total_cost);
  bool nsNegativeCycle(const std::int64_t* supplies);
  bool nsFindEntering(std::size_t& arc, bool& forward, WideCost& quality);
  void nsAddChild(VertexId parent, VertexId child);
  void nsRemoveChild(VertexId child);
  void nsPivot(std::size_t entering, bool forward, std::size_t leaving);
  bool refine(WideCost epsilon, bool zero_is_admissible);
  bool discharge(VertexId u, WideCost epsilon, bool zero_is_admissible);
  bool tightenPotentials();
  bool audit(Status& status, WideCost& total_cost);
  bool heapLess(std::size_t a, std::size_t b) const noexcept;
  void heapSiftUp(std::size_t index) noexcept;
  void heapSiftDown(std::size_t index) noexcept;
  void heapInsert(VertexId v) noexcept;
  VertexId heapPopMin() noexcept;
  void heapDecrease(VertexId v) noexcept;

  WideCost arcCost(std::size_t e) const noexcept {
    if ((e & 1u) != 0u) {
      return -static_cast<WideCost>(arc_cost_[e >> 1u]);
    }
    return static_cast<WideCost>(arc_cost_[e >> 1u]);
  }

  WideCost scaledArcCost(std::size_t e) const noexcept {
    return arcCost(e) * cost_multiplier_;
  }

  WideCost residualArcCost(std::size_t e) const noexcept {
    if (e >= residual_end_) {
      return 0;
    }
    return arcCost(e);
  }

  VertexId arcSource(std::size_t e) const noexcept {
    if ((e & 1u) != 0u) {
      return to_[e ^ 1u];
    }
    return from_[e >> 1u];
  }

  void pushArc(std::size_t e, std::uint64_t amount) noexcept {
    cap_[e] -= amount;
    cap_[e ^ 1u] += amount;
    const VertexId u = arcSource(e);
    const VertexId v = to_[e];
    const bool target_was_nonpositive = excess_[v] <= 0;
    excess_[u] -= static_cast<WideCost>(amount);
    excess_[v] += static_cast<WideCost>(amount);
    if (active_enqueue_ && target_was_nonpositive && excess_[v] > 0 &&
        in_queue_[v] == 0u) {
      in_queue_[v] = 1u;
      queue_[active_tail_] = v;
      ++active_tail_;
      if (active_tail_ == active_ring_) {
        active_tail_ = 0u;
      }
    }
    ++stat_pushes_;
  }

  std::size_t max_vertices_ = 0;
  std::size_t max_arcs_ = 0;

  std::size_t vertices_ = 0;
  std::size_t input_arcs_ = 0;
  std::size_t active_arcs_ = 0;
  std::size_t residual_end_ = 0;

  std::vector<VertexId> head_;
  std::vector<VertexId> to_;
  std::vector<VertexId> next_;
  std::vector<VertexId> from_;
  std::vector<std::uint32_t> arc_map_;

  std::vector<std::uint64_t> cap_;
  std::vector<std::int64_t> arc_cost_;
  std::vector<std::int64_t> supply_;
  std::vector<std::uint64_t> result_flow_;

  std::vector<WideCost> potential_;
  std::vector<WideCost> excess_;
  std::vector<WideCost> distance_;

  std::vector<std::int32_t> level_;
  std::vector<VertexId> current_;
  std::vector<VertexId> queue_;
  std::vector<VertexId> stack_vertices_;
  std::vector<VertexId> stack_edges_;
  std::vector<std::uint32_t> distance_count_;
  std::vector<std::uint8_t> in_queue_;
  std::vector<std::uint32_t> heap_position_;
  std::vector<VertexId> heap_;
  std::size_t heap_size_ = 0;

  std::vector<VertexId> ns_from_;
  std::vector<VertexId> ns_to_;
  std::vector<std::uint64_t> ns_cap_;
  std::vector<std::uint64_t> ns_flow_;
  std::vector<WideCost> ns_cost_;
  std::vector<std::uint8_t> ns_in_tree_;

  std::vector<VertexId> ns_parent_node_;
  std::vector<VertexId> ns_parent_arc_;
  std::vector<std::int8_t> ns_parent_dir_;
  std::vector<std::int32_t> ns_depth_;
  std::vector<VertexId> ns_first_child_;
  std::vector<VertexId> ns_next_sibling_;
  std::vector<VertexId> ns_prev_sibling_;
  std::vector<VertexId> ns_component_;
  std::vector<VertexId> ns_path_nodes_;
  std::vector<VertexId> ns_path_arcs_;
  std::vector<std::int8_t> ns_path_dirs_;
  std::vector<VertexId> ns_path_tmp_arcs_;
  std::vector<std::int8_t> ns_path_tmp_dirs_;
  std::vector<std::uint32_t> ns_subtree_size_;
  std::vector<VertexId> ns_order_;
  std::size_t ns_scan_cursor_ = 0;

  std::size_t active_ring_ = 0;
  std::size_t active_tail_ = 0;
  bool active_enqueue_ = false;
  WideCost cost_multiplier_ = 1;

  std::size_t stat_phases_ = 0;
  std::size_t stat_relabels_ = 0;
  std::size_t stat_pushes_ = 0;
};

inline SolveResult solve(const Problem& problem,
                         SolveOptions options = {}) {
  Solver solver;
  solver.reserve(problem.vertex_count, problem.arc_count);
  return solver.solve(problem, options);
}

}  // namespace mcf
