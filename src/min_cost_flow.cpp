#include "mcf/min_cost_flow.hpp"

#include <algorithm>
#include <cassert>
#include <cstring>

namespace mcf {
namespace {

constexpr VertexId kNone = std::numeric_limits<VertexId>::max();
constexpr WideCost kCostScale = 8;

inline std::size_t preparatoryResidualArcs(std::size_t vertices,
                                           std::size_t arcs) noexcept {
  return 2u * arcs + 2u * vertices;
}

inline std::size_t ringNext(std::size_t index, std::size_t ring) noexcept {
  ++index;
  return index == ring ? 0u : index;
}

inline WideCost floorDiv(WideCost value, WideCost divisor) noexcept {
  if (value >= 0) {
    return value / divisor;
  }
  return -((-value + divisor - 1) / divisor);
}

}  // namespace

const char* statusName(Status status) noexcept {
  switch (status) {
    case Status::Optimal:
      return "optimal";
    case Status::Infeasible:
      return "infeasible";
    case Status::NegativeCycle:
      return "negative-cycle";
    case Status::SupplyMismatch:
      return "supply-mismatch";
    case Status::InvalidInput:
      return "invalid-input";
    case Status::CostOverflow:
      return "cost-overflow";
    case Status::InternalError:
      return "internal-error";
  }
  return "unknown";
}

void Solver::reserve(std::size_t max_vertices, std::size_t max_arcs) {
  if (max_vertices > std::numeric_limits<VertexId>::max() - 2u) {
    max_vertices = std::numeric_limits<VertexId>::max() - 2u;
  }
  max_vertices_ = std::max(max_vertices_, max_vertices);
  max_arcs_ = std::max(max_arcs_, max_arcs);

  const std::size_t n = max_vertices_;
  const std::size_t m = max_arcs_;
  const std::size_t vertices_with_terminals = n + 2u;

  head_.reserve(vertices_with_terminals);
  to_.reserve(m);
  next_.reserve(m);
  cap_.reserve(m);
  arc_map_.reserve(m);

  supply_.reserve(n);
  result_flow_.reserve(m);
  potential_.reserve(vertices_with_terminals);
  distance_.reserve(vertices_with_terminals);
  queue_.reserve(vertices_with_terminals);
  stack_vertices_.reserve(vertices_with_terminals);
  distance_count_.reserve(n);
  in_queue_.reserve(vertices_with_terminals);

  const std::size_t simplex_arcs = m + n;
  ns_from_.reserve(simplex_arcs);
  ns_to_.reserve(simplex_arcs);
  ns_cap_.reserve(simplex_arcs);
  ns_flow_.reserve(simplex_arcs);
  ns_cost_.reserve(simplex_arcs);
  ns_in_tree_.reserve(simplex_arcs);
  ns_parent_node_.reserve(vertices_with_terminals);
  ns_parent_arc_.reserve(vertices_with_terminals);
  ns_parent_dir_.reserve(vertices_with_terminals);
  ns_depth_.reserve(vertices_with_terminals);
  ns_first_child_.reserve(vertices_with_terminals);
  ns_next_sibling_.reserve(vertices_with_terminals);
  ns_prev_sibling_.reserve(vertices_with_terminals);
  ns_component_.reserve(vertices_with_terminals);
  ns_path_nodes_.reserve(vertices_with_terminals);
  ns_path_arcs_.reserve(vertices_with_terminals);
  ns_path_dirs_.reserve(vertices_with_terminals);
  ns_path_tmp_arcs_.reserve(vertices_with_terminals);
  ns_path_tmp_dirs_.reserve(vertices_with_terminals);
  ns_subtree_size_.reserve(vertices_with_terminals);
  ns_order_.reserve(vertices_with_terminals);
}

void Solver::release() noexcept {
  max_vertices_ = 0;
  max_arcs_ = 0;
  vertices_ = 0;
  input_arcs_ = 0;
  active_arcs_ = 0;
  residual_end_ = 0;

  head_.clear();
  to_.clear();
  next_.clear();
  cap_.clear();
  from_.clear();
  arc_map_.clear();
  arc_cost_.clear();
  supply_.clear();
  result_flow_.clear();
  potential_.clear();
  excess_.clear();
  distance_.clear();
  level_.clear();
  current_.clear();
  queue_.clear();
  stack_vertices_.clear();
  stack_edges_.clear();
  distance_count_.clear();
  in_queue_.clear();
  heap_position_.clear();
  heap_.clear();
  heap_size_ = 0;
  ns_from_.clear();
  ns_to_.clear();
  ns_cap_.clear();
  ns_flow_.clear();
  ns_cost_.clear();
  ns_in_tree_.clear();
  ns_parent_node_.clear();
  ns_parent_arc_.clear();
  ns_parent_dir_.clear();
  ns_depth_.clear();
  ns_first_child_.clear();
  ns_next_sibling_.clear();
  ns_prev_sibling_.clear();
  ns_component_.clear();
  ns_path_nodes_.clear();
  ns_path_arcs_.clear();
  ns_path_dirs_.clear();
  ns_path_tmp_arcs_.clear();
  ns_path_tmp_dirs_.clear();
  ns_subtree_size_.clear();
  ns_order_.clear();
  ns_scan_cursor_ = 0;
}

std::size_t Solver::workspace_bytes() const noexcept {
  return head_.capacity() * sizeof(VertexId) +
         to_.capacity() * sizeof(VertexId) +
         next_.capacity() * sizeof(VertexId) +
         cap_.capacity() * sizeof(std::uint64_t) +
         from_.capacity() * sizeof(VertexId) +
         arc_map_.capacity() * sizeof(std::uint32_t) +
         arc_cost_.capacity() * sizeof(std::int64_t) +
         supply_.capacity() * sizeof(std::int64_t) +
         result_flow_.capacity() * sizeof(std::uint64_t) +
         potential_.capacity() * sizeof(WideCost) +
         excess_.capacity() * sizeof(WideCost) +
         distance_.capacity() * sizeof(WideCost) +
         level_.capacity() * sizeof(std::int32_t) +
         current_.capacity() * sizeof(VertexId) +
         queue_.capacity() * sizeof(VertexId) +
         stack_vertices_.capacity() * sizeof(VertexId) +
         stack_edges_.capacity() * sizeof(VertexId) +
         distance_count_.capacity() * sizeof(std::uint32_t) +
         in_queue_.capacity() * sizeof(std::uint8_t) +
         heap_position_.capacity() * sizeof(std::uint32_t) +
         heap_.capacity() * sizeof(VertexId) +
         ns_from_.capacity() * sizeof(VertexId) +
         ns_to_.capacity() * sizeof(VertexId) +
         ns_cap_.capacity() * sizeof(std::uint64_t) +
         ns_flow_.capacity() * sizeof(std::uint64_t) +
         ns_cost_.capacity() * sizeof(WideCost) +
         ns_in_tree_.capacity() * sizeof(std::uint8_t) +
         ns_parent_node_.capacity() * sizeof(VertexId) +
         ns_parent_arc_.capacity() * sizeof(VertexId) +
         ns_parent_dir_.capacity() * sizeof(std::int8_t) +
         ns_depth_.capacity() * sizeof(std::int32_t) +
         ns_first_child_.capacity() * sizeof(VertexId) +
         ns_next_sibling_.capacity() * sizeof(VertexId) +
         ns_prev_sibling_.capacity() * sizeof(VertexId) +
         ns_component_.capacity() * sizeof(VertexId) +
         ns_path_nodes_.capacity() * sizeof(VertexId) +
         ns_path_arcs_.capacity() * sizeof(VertexId) +
         ns_path_dirs_.capacity() * sizeof(std::int8_t) +
         ns_path_tmp_arcs_.capacity() * sizeof(VertexId) +
         ns_path_tmp_dirs_.capacity() * sizeof(std::int8_t) +
         ns_subtree_size_.capacity() * sizeof(std::uint32_t) +
         ns_order_.capacity() * sizeof(VertexId);
}

void Solver::ensureCapacity(std::size_t vertex_count, std::size_t arc_count) {
  if (vertex_count > max_vertices_ || arc_count > max_arcs_) {
    reserve(std::max(vertex_count, max_vertices_),
            std::max(arc_count, max_arcs_));
  }
}

SolveResult Solver::solve(std::size_t vertex_count, const Arc* arcs,
                          std::size_t arc_count, const std::int64_t* supplies,
                          SolveOptions options) {
  Problem problem;
  problem.vertex_count = vertex_count;
  problem.arcs = arcs;
  problem.arc_count = arc_count;
  problem.supplies = supplies;
  return solve(problem, options);
}

SolveResult Solver::solve(const Problem& problem, SolveOptions options) {
  SolveResult result;
  result.vertex_count = problem.vertex_count;
  result.arc_count = problem.arc_count;

  stat_phases_ = 0;
  stat_relabels_ = 0;
  stat_pushes_ = 0;
  cost_multiplier_ = 1;
  active_enqueue_ = false;
  vertices_ = 0;
  input_arcs_ = 0;
  active_arcs_ = 0;
  residual_end_ = 0;

  if (problem.vertex_count > std::numeric_limits<VertexId>::max() - 2u) {
    result.status = Status::InvalidInput;
    return result;
  }
  if (problem.arc_count > 0u && problem.arcs == nullptr) {
    result.status = Status::InvalidInput;
    return result;
  }
  if (problem.vertex_count > 0u && problem.supplies == nullptr) {
    result.status = Status::InvalidInput;
    return result;
  }

  ensureCapacity(problem.vertex_count, problem.arc_count);
  vertices_ = problem.vertex_count;
  input_arcs_ = problem.arc_count;

  WideCost total_supply = 0;
  WideCost total_positive = 0;
  std::size_t terminal_arcs = 0;
  for (std::size_t v = 0; v < vertices_; ++v) {
    total_supply += static_cast<WideCost>(problem.supplies[v]);
    if (problem.supplies[v] > 0) {
      total_positive += static_cast<WideCost>(problem.supplies[v]);
    }
    if (problem.supplies[v] > 0 || problem.supplies[v] < 0) {
      ++terminal_arcs;
    }
  }
  if (total_supply != 0) {
    result.status = Status::SupplyMismatch;
    return result;
  }

  const bool use_network_simplex =
      options.algorithm == Algorithm::NetworkSimplex ||
      (options.algorithm == Algorithm::Auto && terminal_arcs > 32u);
  if (use_network_simplex) {
    WideCost simplex_cost = 0;
    result.status = runNetworkSimplex(problem, options.negative_cycle_policy,
                                      simplex_cost);
    if (result.status == Status::Optimal) {
      result.total_cost = simplex_cost;
      result.flows = result_flow_.data();
      result.potentials = potential_.data();
    }
    result.phases = stat_phases_;
    result.relabels = stat_relabels_;
    result.pushes = stat_pushes_;
    return result;
  }

  head_.resize(vertices_ + 2u);
  std::fill(head_.begin(), head_.end(), kNone);

  supply_.resize(vertices_);
  std::memcpy(supply_.data(), problem.supplies,
              vertices_ * sizeof(std::int64_t));

  from_.resize(problem.arc_count);
  arc_map_.resize(problem.arc_count);
  arc_cost_.resize(problem.arc_count);
  result_flow_.resize(problem.arc_count);
  std::fill(result_flow_.begin(), result_flow_.end(), std::uint64_t{0});

  const std::size_t scratch_residual =
      2u * problem.arc_count + 2u * terminal_arcs;
  to_.resize(scratch_residual);
  next_.resize(scratch_residual);
  cap_.resize(scratch_residual);

  std::size_t active = 0;
  for (std::size_t i = 0; i < problem.arc_count; ++i) {
    const Arc& a = problem.arcs[i];
    if (a.from < 0 || a.to < 0 ||
        static_cast<std::uint64_t>(a.from) >= vertices_ ||
        static_cast<std::uint64_t>(a.to) >= vertices_) {
      result.status = Status::InvalidInput;
      return result;
    }
    if (a.capacity == 0u) {
      continue;
    }
    from_[active] = static_cast<VertexId>(a.from);
    to_[2u * active] = static_cast<VertexId>(a.to);
    to_[2u * active + 1u] = static_cast<VertexId>(a.from);
    cap_[2u * active] = a.capacity;
    cap_[2u * active + 1u] = 0u;
    arc_cost_[active] = a.cost;
    arc_map_[active] = static_cast<std::uint32_t>(i);
    ++active;
  }
  active_arcs_ = active;
  residual_end_ = 2u * active;

  const std::size_t total_residual =
      2u * active + 2u * terminal_arcs;
  to_.resize(total_residual);
  next_.resize(total_residual);
  cap_.resize(total_residual);

  for (std::size_t i = 0; i < active; ++i) {
    const std::size_t e = 2u * i;
    next_[e] = head_[from_[i]];
    head_[from_[i]] = static_cast<VertexId>(e);
    next_[e + 1u] = head_[to_[e]];
    head_[to_[e]] = static_cast<VertexId>(e + 1u);
  }

  potential_.resize(vertices_);
  excess_.resize(vertices_);
  std::fill(excess_.begin(), excess_.end(), WideCost{0});

  if (options.negative_cycle_policy == NegativeCyclePolicy::Report) {
    if (vertices_ > 0u && !runNegativeCycleCheck()) {
      result.status = Status::NegativeCycle;
      return result;
    }
  } else {
    std::fill(potential_.begin(), potential_.end(), WideCost{0});
  }

  if (options.negative_cycle_policy == NegativeCyclePolicy::Report &&
      options.algorithm != Algorithm::CostScaling) {
    if (total_positive > 0) {
      if (!runSuccessiveShortestPath(total_positive)) {
        result.status = Status::Infeasible;
        return result;
      }
      if (!tightenPotentials()) {
        result.status = Status::InternalError;
        return result;
      }
    }

    for (std::size_t i = 0; i < active; ++i) {
      result_flow_[arc_map_[i]] = cap_[2u * i + 1u];
    }
    Status audit_status = Status::Optimal;
    WideCost total_cost = 0;
    if (!audit(audit_status, total_cost)) {
      result.status = audit_status;
      return result;
    }
    result.status = audit_status;
    result.total_cost = total_cost;
    result.flows = result_flow_.data();
    result.potentials = potential_.data();
    result.phases = stat_phases_;
    result.relabels = stat_relabels_;
    result.pushes = stat_pushes_;
    return result;
  }

  if (terminal_arcs > 0u) {
    if (!runFeasibilityMaxFlow(total_positive)) {
      result.status = Status::Infeasible;
      return result;
    }
  }

  std::size_t artificial_residual = 2u * active;
  for (std::size_t v = 0; v < vertices_; ++v) {
    if (supply_[v] > 0) {
      artificial_residual += 2u;
    } else if (supply_[v] < 0) {
      artificial_residual += 2u;
    }
  }
  to_.resize(artificial_residual);
  next_.resize(artificial_residual);
  cap_.resize(artificial_residual);

  for (std::size_t v = 0; v <= vertices_ + 1u; ++v) {
    head_[v] = kNone;
  }
  for (std::size_t i = 0; i < active; ++i) {
    const std::size_t e = 2u * i;
    next_[e] = head_[from_[i]];
    head_[from_[i]] = static_cast<VertexId>(e);
    next_[e + 1u] = head_[to_[e]];
    head_[to_[e]] = static_cast<VertexId>(e + 1u);
  }
  for (std::size_t i = 0; i < active; ++i) {
    cap_[2u * i] += cap_[2u * i + 1u];
    cap_[2u * i + 1u] = 0u;
  }
  for (std::size_t v = 0; v < vertices_; ++v) {
    excess_[v] = static_cast<WideCost>(supply_[v]);
  }
  WideCost max_abs_cost = 0;
  for (std::size_t i = 0; i < active; ++i) {
    const WideCost c = static_cast<WideCost>(arc_cost_[i]);
    const WideCost abs_c = c < 0 ? -c : c;
    if (abs_c > max_abs_cost) {
      max_abs_cost = abs_c;
    }
  }

  if (max_abs_cost > 0) {
    WideCost epsilon = max_abs_cost;
    while (epsilon > 1) {
      ++stat_phases_;
      if (!refine(epsilon, false)) {
        result.status = Status::InternalError;
        return result;
      }
      epsilon = (epsilon + kCostScale - 1) / kCostScale;
    }
    ++stat_phases_;
    if (!refine(1, false)) {
      result.status = Status::InternalError;
      return result;
    }
    const WideCost multiplier = static_cast<WideCost>(vertices_) + 1;
    for (std::size_t v = 0; v < vertices_; ++v) {
      potential_[v] *= multiplier;
    }
    cost_multiplier_ = multiplier;
    WideCost scaled_epsilon = multiplier;
    while (scaled_epsilon > 1) {
      ++stat_phases_;
      if (!refine(scaled_epsilon, false)) {
        result.status = Status::InternalError;
        return result;
      }
      scaled_epsilon =
          (scaled_epsilon + kCostScale - 1) / kCostScale;
    }
    ++stat_phases_;
    if (!refine(1, false)) {
      result.status = Status::InternalError;
      return result;
    }
    for (std::size_t v = 0; v < vertices_; ++v) {
      potential_[v] = floorDiv(potential_[v], multiplier);
    }
    cost_multiplier_ = 1;
    if (!tightenPotentials()) {
      result.status = Status::InternalError;
      return result;
    }
  }

  for (std::size_t i = 0; i < active; ++i) {
    result_flow_[arc_map_[i]] = cap_[2u * i + 1u];
  }

  Status audit_status = Status::Optimal;
  WideCost total_cost = 0;
  if (!audit(audit_status, total_cost)) {
    result.status = audit_status;
    return result;
  }

  result.status = audit_status;
  result.total_cost = total_cost;
  result.flows = result_flow_.data();
  result.potentials = potential_.data();
  result.phases = stat_phases_;
  result.relabels = stat_relabels_;
  result.pushes = stat_pushes_;
  return result;
}

bool Solver::runNegativeCycleCheck() {
  potential_.resize(vertices_);
  in_queue_.resize(vertices_ + 1u);
  queue_.resize(vertices_ + 1u);
  distance_count_.resize(vertices_);

  const std::size_t ring = vertices_ + 1u;
  std::size_t q_head = 0;
  std::size_t q_tail = 0;

  for (std::size_t v = 0; v < vertices_; ++v) {
    potential_[v] = 0;
    distance_count_[v] = 0;
    in_queue_[v] = 1;
    queue_[q_tail] = static_cast<VertexId>(v);
    q_tail = ringNext(q_tail, ring);
  }

  while (q_head != q_tail) {
    const VertexId u = queue_[q_head];
    q_head = ringNext(q_head, ring);
    in_queue_[u] = 0;

    for (std::size_t e = head_[u]; e != kNone; e = next_[e]) {
      if (cap_[e] == 0u) {
        continue;
      }
      const VertexId v = to_[e];
      const WideCost candidate =
          potential_[u] + arcCost(e);
      if (candidate >= potential_[v]) {
        continue;
      }
      potential_[v] = candidate;
      distance_count_[v] = distance_count_[u] + 1u;
      if (distance_count_[v] >= vertices_) {
        return false;
      }
      if (in_queue_[v] == 0u) {
        in_queue_[v] = 1;
        queue_[q_tail] = v;
        q_tail = ringNext(q_tail, ring);
      }
    }
  }
  return true;
}

bool Solver::runFeasibilityMaxFlow(WideCost total_supply) {
  const VertexId source = static_cast<VertexId>(vertices_);
  const VertexId sink = static_cast<VertexId>(vertices_ + 1u);

  std::size_t add = residual_end_;
  for (std::size_t v = 0; v < vertices_; ++v) {
    if (supply_[v] > 0) {
      const VertexId u = static_cast<VertexId>(v);
      cap_[add] = static_cast<std::uint64_t>(supply_[v]);
      to_[add] = u;
      next_[add] = head_[source];
      head_[source] = static_cast<VertexId>(add);

      cap_[add + 1u] = 0u;
      to_[add + 1u] = source;
      next_[add + 1u] = head_[u];
      head_[u] = static_cast<VertexId>(add + 1u);
      add += 2u;
    } else if (supply_[v] < 0) {
      const VertexId u = static_cast<VertexId>(v);
      cap_[add] = static_cast<std::uint64_t>(-static_cast<WideCost>(supply_[v]));
      to_[add] = sink;
      next_[add] = head_[u];
      head_[u] = static_cast<VertexId>(add);

      cap_[add + 1u] = 0u;
      to_[add + 1u] = u;
      next_[add + 1u] = head_[sink];
      head_[sink] = static_cast<VertexId>(add + 1u);
      add += 2u;
    }
  }

  level_.resize(vertices_ + 2u);
  current_.resize(vertices_ + 2u);
  queue_.resize(vertices_ + 2u);
  stack_vertices_.resize(vertices_ + 2u);
  stack_edges_.resize(vertices_ + 2u);

  WideCost sent = 0;
  while (true) {
    std::fill(level_.begin(), level_.end(), std::int32_t{-1});
    std::size_t q_head = 0;
    std::size_t q_tail = 0;
    queue_[q_tail++] = source;
    level_[source] = 0;

    while (q_head < q_tail) {
      const VertexId u = queue_[q_head++];
      for (std::size_t e = head_[u]; e != kNone; e = next_[e]) {
        if (cap_[e] == 0u) {
          continue;
        }
        const VertexId v = to_[e];
        if (level_[v] >= 0) {
          continue;
        }
        level_[v] = level_[u] + 1;
        queue_[q_tail++] = v;
      }
    }
    if (level_[sink] < 0) {
      break;
    }
    for (std::size_t v = 0; v <= vertices_ + 1u; ++v) {
      current_[v] = head_[v];
    }

    std::size_t top = 0;
    stack_vertices_[0] = source;
    while (true) {
      const VertexId u = stack_vertices_[top];
      if (u == sink) {
        std::uint64_t bottleneck = std::numeric_limits<std::uint64_t>::max();
        for (std::size_t i = 0; i < top; ++i) {
          bottleneck = std::min(bottleneck, cap_[stack_edges_[i]]);
        }
        for (std::size_t i = 0; i < top; ++i) {
          const std::size_t e = stack_edges_[i];
          cap_[e] -= bottleneck;
          cap_[e ^ 1u] += bottleneck;
        }
        sent += static_cast<WideCost>(bottleneck);

        std::size_t saturated = top - 1u;
        while (saturated > 0u && cap_[stack_edges_[saturated]] != 0u) {
          --saturated;
        }
        const VertexId pivot = stack_vertices_[saturated];
        current_[pivot] = next_[stack_edges_[saturated]];
        top = saturated;
        continue;
      }

      VertexId& edge = current_[u];
      while (edge != kNone) {
        if (cap_[edge] != 0u &&
            level_[to_[edge]] == level_[u] + 1) {
          break;
        }
        edge = next_[edge];
      }

      if (edge == kNone) {
        level_[u] = -1;
        if (top == 0u) {
          break;
        }
        --top;
        const VertexId parent = stack_vertices_[top];
        current_[parent] = next_[stack_edges_[top]];
        continue;
      }

      stack_edges_[top] = static_cast<VertexId>(edge);
      ++top;
      stack_vertices_[top] = to_[edge];
    }
  }

  return sent == total_supply;
}

bool Solver::nsNegativeCycle(const std::int64_t* supplies) {
  (void)supplies;
  if (vertices_ == 0u) {
    return false;
  }

  head_.resize(vertices_);
  std::fill(head_.begin(), head_.end(), kNone);
  to_.resize(active_arcs_);
  next_.resize(active_arcs_);
  for (std::size_t i = 0; i < active_arcs_; ++i) {
    const VertexId u = ns_from_[i];
    to_[i] = ns_to_[i];
    next_[i] = head_[u];
    head_[u] = static_cast<VertexId>(i);
  }

  distance_.resize(vertices_);
  distance_count_.resize(vertices_);
  in_queue_.resize(vertices_ + 1u);
  queue_.resize(vertices_ + 1u);
  std::fill(distance_.begin(), distance_.end(), WideCost{0});
  std::fill(distance_count_.begin(), distance_count_.end(), std::uint32_t{0});
  std::fill(in_queue_.begin(), in_queue_.end(), std::uint8_t{1});
  for (std::size_t v = 0; v < vertices_; ++v) {
    queue_[v] = static_cast<VertexId>(v);
  }
  std::size_t head = 0;
  std::size_t tail = vertices_;
  const std::size_t ring = vertices_ + 1u;

  while (head != tail) {
    const VertexId u = queue_[head];
    head = ringNext(head, ring);
    in_queue_[u] = 0;
    for (std::size_t e = head_[u]; e != kNone; e = next_[e]) {
      if (ns_cap_[e] == 0u) {
        continue;
      }
      const VertexId v = to_[e];
      const WideCost candidate = distance_[u] + ns_cost_[e];
      if (candidate >= distance_[v]) {
        continue;
      }
      distance_[v] = candidate;
      distance_count_[v] = distance_count_[u] + 1u;
      if (distance_count_[v] >= vertices_) {
        return true;
      }
      if (in_queue_[v] == 0u) {
        in_queue_[v] = 1;
        queue_[tail] = v;
        tail = ringNext(tail, ring);
      }
    }
  }
  return false;
}

bool Solver::nsFindEntering(std::size_t& arc, bool& forward,
                            WideCost& quality) {
  const std::size_t total = ns_from_.size();
  if (total == 0u) {
    return false;
  }
  if (ns_scan_cursor_ >= total) {
    ns_scan_cursor_ = 0;
  }

  constexpr std::size_t kBlock = 1024u;
  std::size_t examined = 0;
  while (examined < total) {
    const std::size_t start = ns_scan_cursor_;
    const std::size_t length = std::min(kBlock, total - start);
    bool found = false;
    WideCost best_quality = 0;
    for (std::size_t i = start; i < start + length; ++i) {
      if (ns_in_tree_[i] != 0u) {
        continue;
      }
      const WideCost reduced =
          ns_cost_[i] + potential_[ns_from_[i]] - potential_[ns_to_[i]];
      if (ns_flow_[i] < ns_cap_[i] && reduced < 0) {
        const WideCost q = -reduced;
        if (!found || q > best_quality) {
          found = true;
          best_quality = q;
          arc = i;
          forward = true;
        }
      } else if (ns_flow_[i] > 0u && reduced > 0) {
        if (!found || reduced > best_quality) {
          found = true;
          best_quality = reduced;
          arc = i;
          forward = false;
        }
      }
    }
    examined += length;
    ns_scan_cursor_ = (start + length) % total;
    if (found) {
      quality = best_quality;
      return true;
    }
  }
  return false;
}

void Solver::nsAddChild(VertexId parent, VertexId child) {
  ns_parent_node_[child] = parent;
  ns_prev_sibling_[child] = kNone;
  ns_next_sibling_[child] = ns_first_child_[parent];
  if (ns_first_child_[parent] != kNone) {
    ns_prev_sibling_[ns_first_child_[parent]] = child;
  }
  ns_first_child_[parent] = child;
}

void Solver::nsRemoveChild(VertexId child) {
  const VertexId parent = ns_parent_node_[child];
  const VertexId prev = ns_prev_sibling_[child];
  const VertexId next = ns_next_sibling_[child];
  if (prev == kNone) {
    ns_first_child_[parent] = next;
  } else {
    ns_next_sibling_[prev] = next;
  }
  if (next != kNone) {
    ns_prev_sibling_[next] = prev;
  }
  ns_prev_sibling_[child] = kNone;
  ns_next_sibling_[child] = kNone;
}

Status Solver::runNetworkSimplex(const Problem& problem,
                                 NegativeCyclePolicy policy,
                                 WideCost& total_cost) {
  total_cost = 0;
  const std::size_t root = vertices_;
  const std::size_t node_count = vertices_ + 1u;

  std::size_t active = 0;
  WideCost total_positive = 0;
  WideCost max_abs_cost = 0;
  for (std::size_t v = 0; v < vertices_; ++v) {
    if (problem.supplies[v] > 0) {
      total_positive += static_cast<WideCost>(problem.supplies[v]);
    }
  }
  for (std::size_t i = 0; i < problem.arc_count; ++i) {
    const Arc& a = problem.arcs[i];
    if (a.from < 0 || a.to < 0 ||
        static_cast<std::uint64_t>(a.from) >= vertices_ ||
        static_cast<std::uint64_t>(a.to) >= vertices_) {
      return Status::InvalidInput;
    }
    if (a.capacity == 0u) {
      continue;
    }
    const WideCost cost = static_cast<WideCost>(a.cost);
    if (cost < 0 ? -cost > max_abs_cost : cost > max_abs_cost) {
      max_abs_cost = cost < 0 ? -cost : cost;
    }
    ++active;
  }
  active_arcs_ = active;
  result_flow_.resize(problem.arc_count);
  std::fill(result_flow_.begin(), result_flow_.end(), std::uint64_t{0});
  arc_map_.resize(active);

  const std::size_t simplex_arcs = active + vertices_;
  ns_from_.resize(simplex_arcs);
  ns_to_.resize(simplex_arcs);
  ns_cap_.resize(simplex_arcs);
  ns_flow_.resize(simplex_arcs);
  ns_cost_.resize(simplex_arcs);
  ns_in_tree_.resize(simplex_arcs);
  std::fill(ns_in_tree_.begin(), ns_in_tree_.end(), std::uint8_t{0});

  const WideCost big = (max_abs_cost + 1) * (static_cast<WideCost>(vertices_) + 1);
  const std::uint64_t inf_capacity =
      total_positive >= static_cast<WideCost>(std::numeric_limits<std::uint64_t>::max())
          ? std::numeric_limits<std::uint64_t>::max()
          : static_cast<std::uint64_t>(total_positive) + 1u;

  std::size_t real = 0;
  for (std::size_t i = 0; i < problem.arc_count; ++i) {
    const Arc& a = problem.arcs[i];
    if (a.capacity == 0u) {
      continue;
    }
    ns_from_[real] = static_cast<VertexId>(a.from);
    ns_to_[real] = static_cast<VertexId>(a.to);
    ns_cap_[real] = a.capacity;
    ns_flow_[real] = 0u;
    ns_cost_[real] = static_cast<WideCost>(a.cost);
    arc_map_[real] = static_cast<std::uint32_t>(i);
    ++real;
  }
  for (std::size_t v = 0; v < vertices_; ++v) {
    const std::size_t e = active + v;
    ns_cap_[e] = inf_capacity;
    ns_cost_[e] = big;
    if (problem.supplies[v] > 0) {
      ns_from_[e] = static_cast<VertexId>(v);
      ns_to_[e] = static_cast<VertexId>(root);
      ns_flow_[e] = static_cast<std::uint64_t>(problem.supplies[v]);
    } else {
      ns_from_[e] = static_cast<VertexId>(root);
      ns_to_[e] = static_cast<VertexId>(v);
      ns_flow_[e] = static_cast<std::uint64_t>(
          -static_cast<WideCost>(problem.supplies[v]));
    }
    ns_in_tree_[e] = 1;
  }

  if (policy == NegativeCyclePolicy::Report &&
      nsNegativeCycle(problem.supplies)) {
    return Status::NegativeCycle;
  }

  potential_.resize(node_count);
  ns_parent_node_.resize(node_count);
  ns_parent_arc_.resize(node_count);
  ns_parent_dir_.resize(node_count);
  ns_depth_.resize(node_count);
  ns_first_child_.resize(node_count);
  ns_next_sibling_.resize(node_count);
  ns_prev_sibling_.resize(node_count);
  ns_component_.resize(node_count);
  ns_path_nodes_.resize(node_count);
  ns_path_arcs_.resize(node_count);
  ns_path_dirs_.resize(node_count);
  ns_path_tmp_arcs_.resize(node_count);
  ns_path_tmp_dirs_.resize(node_count);
  ns_subtree_size_.resize(node_count);
  ns_order_.resize(node_count);
  stack_vertices_.resize(node_count);

  std::fill(ns_first_child_.begin(), ns_first_child_.end(), kNone);
  std::fill(ns_next_sibling_.begin(), ns_next_sibling_.end(), kNone);
  std::fill(ns_prev_sibling_.begin(), ns_prev_sibling_.end(), kNone);
  ns_parent_node_[root] = kNone;
  ns_parent_arc_[root] = kNone;
  ns_parent_dir_[root] = 0;
  ns_depth_[root] = 0;
  potential_[root] = 0;
  for (std::size_t v = 0; v < vertices_; ++v) {
    const std::size_t e = active + v;
    nsAddChild(static_cast<VertexId>(root), static_cast<VertexId>(v));
    ns_parent_arc_[v] = static_cast<VertexId>(e);
    ns_depth_[v] = 1;
    if (ns_from_[e] == static_cast<VertexId>(root)) {
      ns_parent_dir_[v] = 1;
      potential_[v] = big;
    } else {
      ns_parent_dir_[v] = -1;
      potential_[v] = -big;
    }
    ns_subtree_size_[v] = 1u;
  }
  ns_subtree_size_[root] = static_cast<std::uint32_t>(vertices_);

  ns_scan_cursor_ = 0;
  std::size_t iterations = 0;
  while (true) {
    std::size_t entering = kNone;
    bool forward = false;
    WideCost quality = 0;
    if (!nsFindEntering(entering, forward, quality)) {
      break;
    }
    ++iterations;
    ++stat_phases_;

    const VertexId u = ns_from_[entering];
    const VertexId v = ns_to_[entering];
    const VertexId tree_from = forward ? v : u;
    const VertexId tree_to = forward ? u : v;

    VertexId a = tree_from;
    VertexId b = tree_to;
    while (ns_depth_[a] > ns_depth_[b]) {
      a = ns_parent_node_[a];
    }
    while (ns_depth_[b] > ns_depth_[a]) {
      b = ns_parent_node_[b];
    }
    while (a != b) {
      a = ns_parent_node_[a];
      b = ns_parent_node_[b];
    }
    const VertexId lca = a;

    std::size_t path_length = 0;
    VertexId cur = tree_from;
    while (cur != lca) {
      const std::size_t e = ns_parent_arc_[cur];
      ns_path_arcs_[path_length] = static_cast<VertexId>(e);
      ns_path_dirs_[path_length] =
          static_cast<std::int8_t>(-ns_parent_dir_[cur]);
      ++path_length;
      cur = ns_parent_node_[cur];
    }
    std::size_t tmp_length = 0;
    cur = tree_to;
    while (cur != lca) {
      const std::size_t e = ns_parent_arc_[cur];
      ns_path_tmp_arcs_[tmp_length] = static_cast<VertexId>(e);
      ns_path_tmp_dirs_[tmp_length] = ns_parent_dir_[cur];
      ++tmp_length;
      cur = ns_parent_node_[cur];
    }
    for (std::size_t i = tmp_length; i > 0u; --i) {
      ns_path_arcs_[path_length] = ns_path_tmp_arcs_[i - 1u];
      ns_path_dirs_[path_length] = ns_path_tmp_dirs_[i - 1u];
      ++path_length;
    }

    const std::uint64_t entering_available =
        forward ? ns_cap_[entering] - ns_flow_[entering]
                : ns_flow_[entering];
    std::uint64_t theta = entering_available;
    std::size_t leaving = kNone;
    std::uint32_t leaving_size = std::numeric_limits<std::uint32_t>::max();
    for (std::size_t i = 0; i < path_length; ++i) {
      const std::size_t e = ns_path_arcs_[i];
      const std::uint64_t limit =
          ns_path_dirs_[i] > 0 ? ns_cap_[e] - ns_flow_[e] : ns_flow_[e];
      const VertexId tree_child =
          ns_parent_arc_[ns_from_[e]] == e ? ns_from_[e] : ns_to_[e];
      const std::uint32_t subtree = ns_subtree_size_[tree_child];
      if (limit < theta) {
        theta = limit;
        leaving = e;
        leaving_size = subtree;
      } else if (limit == theta && subtree < leaving_size) {
        leaving = e;
        leaving_size = subtree;
      }
    }

    if (forward) {
      ns_flow_[entering] += theta;
    } else {
      ns_flow_[entering] -= theta;
    }
    for (std::size_t i = 0; i < path_length; ++i) {
      const std::size_t e = ns_path_arcs_[i];
      if (ns_path_dirs_[i] > 0) {
        ns_flow_[e] += theta;
      } else {
        ns_flow_[e] -= theta;
      }
    }

    if (leaving == kNone) {
      continue;
    }

    VertexId child = kNone;
    if (ns_parent_arc_[ns_from_[leaving]] == leaving) {
      child = ns_from_[leaving];
    } else {
      child = ns_to_[leaving];
    }
    std::size_t comp_length = 0;
    std::size_t top = 0;
    stack_vertices_[top++] = child;
    while (top > 0u) {
      const VertexId x = stack_vertices_[--top];
      ns_component_[comp_length++] = x;
      for (VertexId y = ns_first_child_[x]; y != kNone;
           y = ns_next_sibling_[y]) {
        stack_vertices_[top++] = y;
      }
    }
    stat_relabels_ += comp_length;

    VertexId inside = kNone;
    bool has_u = false;
    bool has_v = false;
    for (std::size_t i = 0; i < comp_length; ++i) {
      if (ns_component_[i] == u) {
        has_u = true;
      }
      if (ns_component_[i] == v) {
        has_v = true;
      }
    }
    if (has_u && !has_v) {
      inside = u;
    } else if (has_v && !has_u) {
      inside = v;
    } else {
      return Status::InternalError;
    }

    const VertexId attach_outside =
        ns_from_[entering] == inside ? ns_to_[entering] : ns_from_[entering];
    const WideCost delta =
        ns_from_[entering] == attach_outside
            ? ns_cost_[entering] + potential_[attach_outside] -
                  potential_[inside]
            : potential_[attach_outside] - ns_cost_[entering] -
                  potential_[inside];
    for (std::size_t i = 0; i < comp_length; ++i) {
      potential_[ns_component_[i]] += delta;
    }

    const VertexId old_parent = ns_parent_node_[child];
    ns_subtree_size_[old_parent] -= ns_subtree_size_[child];
    nsRemoveChild(child);

    std::size_t rel_length = 0;
    cur = inside;
    while (cur != child) {
      ns_path_nodes_[rel_length++] = cur;
      cur = ns_parent_node_[cur];
    }
    ns_path_nodes_[rel_length++] = child;
    for (std::size_t i = 0; i < rel_length; ++i) {
      const VertexId x = ns_path_nodes_[i];
      ns_path_tmp_arcs_[i] = ns_parent_arc_[x];
      ns_path_tmp_dirs_[i] = ns_parent_dir_[x];
    }
    for (std::size_t i = 0; i + 1u < rel_length; ++i) {
      const VertexId now_child = ns_path_nodes_[i + 1u];
      ns_parent_node_[now_child] = ns_path_nodes_[i];
      ns_parent_arc_[now_child] = ns_path_tmp_arcs_[i];
      ns_parent_dir_[now_child] =
          static_cast<std::int8_t>(-ns_path_tmp_dirs_[i]);
    }
    ns_parent_node_[inside] = attach_outside;
    ns_parent_arc_[inside] = static_cast<VertexId>(entering);
    ns_parent_dir_[inside] =
        ns_from_[entering] == attach_outside ? 1 : -1;

    for (std::size_t i = 0; i < comp_length; ++i) {
      const VertexId x = ns_component_[i];
      ns_first_child_[x] = kNone;
      ns_next_sibling_[x] = kNone;
      ns_prev_sibling_[x] = kNone;
    }
    for (std::size_t i = 0; i < comp_length; ++i) {
      const VertexId x = ns_component_[i];
      if (x != inside) {
        nsAddChild(ns_parent_node_[x], x);
      }
    }
    nsAddChild(attach_outside, inside);

    ns_depth_[inside] = ns_depth_[attach_outside] + 1;
    for (std::size_t i = 0; i < comp_length; ++i) {
      ns_subtree_size_[ns_component_[i]] = 1u;
    }
    std::size_t order_length = 0;
    top = 0;
    stack_vertices_[top++] = inside;
    while (top > 0u) {
      const VertexId x = stack_vertices_[--top];
      ns_order_[order_length++] = x;
      for (VertexId y = ns_first_child_[x]; y != kNone;
           y = ns_next_sibling_[y]) {
        ns_depth_[y] = ns_depth_[x] + 1;
        stack_vertices_[top++] = y;
      }
    }
    for (std::size_t i = order_length; i > 0u; --i) {
      const VertexId x = ns_order_[i - 1u];
      if (x != inside) {
        ns_subtree_size_[ns_parent_node_[x]] += ns_subtree_size_[x];
      }
    }
    ns_subtree_size_[attach_outside] += ns_subtree_size_[inside];

    ns_in_tree_[leaving] = 0;
    ns_in_tree_[entering] = 1;
  }

  (void)iterations;
  for (std::size_t v = 0; v < vertices_; ++v) {
    if (ns_flow_[active + v] != 0u) {
      return Status::Infeasible;
    }
  }

  for (std::size_t i = 0; i < active; ++i) {
    result_flow_[arc_map_[i]] = ns_flow_[i];
  }

  for (std::size_t i = 0; i < active; ++i) {
    const WideCost c = ns_cost_[i];
    const VertexId u = ns_from_[i];
    const VertexId v = ns_to_[i];
    const std::uint64_t f = ns_flow_[i];
    if (f > ns_cap_[i]) {
      return Status::InternalError;
    }
    if (f < ns_cap_[i] && c + potential_[u] - potential_[v] < 0) {
      return Status::InternalError;
    }
    if (f > 0u && -c + potential_[v] - potential_[u] < 0) {
      return Status::InternalError;
    }
    const WideCost product = c * static_cast<WideCost>(f);
    WideCost next_total = 0;
    if (__builtin_add_overflow(total_cost, product, &next_total)) {
      return Status::CostOverflow;
    }
    total_cost = next_total;
  }

  for (std::size_t v = 0; v < vertices_; ++v) {
    WideCost balance = -static_cast<WideCost>(problem.supplies[v]);
    for (std::size_t i = 0; i < active; ++i) {
      if (ns_from_[i] == v) {
        balance += static_cast<WideCost>(ns_flow_[i]);
      }
      if (ns_to_[i] == v) {
        balance -= static_cast<WideCost>(ns_flow_[i]);
      }
    }
    if (balance != 0) {
      return Status::InternalError;
    }
  }
  return Status::Optimal;
}

bool Solver::heapLess(std::size_t a, std::size_t b) const noexcept {
  return distance_[heap_[a]] < distance_[heap_[b]];
}

void Solver::heapSiftUp(std::size_t index) noexcept {
  while (index > 0u) {
    const std::size_t parent = (index - 1u) >> 1u;
    if (!heapLess(index, parent)) {
      break;
    }
    std::swap(heap_[index], heap_[parent]);
    heap_position_[heap_[index]] = static_cast<std::uint32_t>(index);
    heap_position_[heap_[parent]] = static_cast<std::uint32_t>(parent);
    index = parent;
  }
}

void Solver::heapSiftDown(std::size_t index) noexcept {
  while (true) {
    const std::size_t left = index * 2u + 1u;
    if (left >= heap_size_) {
      return;
    }
    std::size_t child = left;
    const std::size_t right = left + 1u;
    if (right < heap_size_ && heapLess(right, left)) {
      child = right;
    }
    if (!heapLess(child, index)) {
      return;
    }
    std::swap(heap_[index], heap_[child]);
    heap_position_[heap_[index]] = static_cast<std::uint32_t>(index);
    heap_position_[heap_[child]] = static_cast<std::uint32_t>(child);
    index = child;
  }
}

void Solver::heapInsert(VertexId v) noexcept {
  const std::size_t index = heap_size_++;
  heap_[index] = v;
  heap_position_[v] = static_cast<std::uint32_t>(index);
  heapSiftUp(index);
}

VertexId Solver::heapPopMin() noexcept {
  const VertexId result = heap_[0];
  heap_position_[result] = kNone;
  --heap_size_;
  if (heap_size_ > 0u) {
    heap_[0] = heap_[heap_size_];
    heap_position_[heap_[0]] = 0u;
    heapSiftDown(0);
  }
  return result;
}

void Solver::heapDecrease(VertexId v) noexcept {
  const std::uint32_t index = heap_position_[v];
  if (index != kNone) {
    heapSiftUp(index);
  }
}

bool Solver::runSuccessiveShortestPath(WideCost total_supply) {
  const VertexId source = static_cast<VertexId>(vertices_);
  const VertexId sink = static_cast<VertexId>(vertices_ + 1u);

  size_t add = residual_end_;
  for (std::size_t v = 0; v < vertices_; ++v) {
    if (supply_[v] > 0) {
      const VertexId u = static_cast<VertexId>(v);
      cap_[add] = static_cast<std::uint64_t>(supply_[v]);
      to_[add] = u;
      next_[add] = head_[source];
      head_[source] = static_cast<VertexId>(add);
      cap_[add + 1u] = 0u;
      to_[add + 1u] = source;
      next_[add + 1u] = head_[u];
      head_[u] = static_cast<VertexId>(add + 1u);
      add += 2u;
    } else if (supply_[v] < 0) {
      const VertexId u = static_cast<VertexId>(v);
      cap_[add] = static_cast<std::uint64_t>(-static_cast<WideCost>(supply_[v]));
      to_[add] = sink;
      next_[add] = head_[u];
      head_[u] = static_cast<VertexId>(add);
      cap_[add + 1u] = 0u;
      to_[add + 1u] = u;
      next_[add + 1u] = head_[sink];
      head_[sink] = static_cast<VertexId>(add + 1u);
      add += 2u;
    }
  }

  potential_.resize(vertices_ + 2u);
  WideCost max_potential = potential_[0];
  WideCost min_potential = potential_[0];
  for (std::size_t v = 1; v < vertices_; ++v) {
    max_potential = std::max(max_potential, potential_[v]);
    min_potential = std::min(min_potential, potential_[v]);
  }
  potential_[source] = max_potential;
  potential_[sink] = min_potential;

  const std::size_t node_count = vertices_ + 2u;
  distance_.resize(node_count);
  heap_position_.resize(node_count);
  heap_.resize(node_count);
  level_.resize(node_count);
  current_.resize(node_count);
  queue_.resize(node_count);
  stack_vertices_.resize(node_count);
  stack_edges_.resize(node_count);

  const WideCost infinity = WideCost{1} << 125;
  WideCost sent = 0;
  while (sent < total_supply) {
    std::fill(distance_.begin(), distance_.end(), infinity);
    std::fill(heap_position_.begin(), heap_position_.end(),
              std::numeric_limits<std::uint32_t>::max());
    heap_size_ = 0;
    distance_[source] = 0;
    heapInsert(source);

    while (heap_size_ > 0u) {
      const VertexId u = heapPopMin();
      const WideCost du = distance_[u];
      for (std::size_t e = head_[u]; e != kNone; e = next_[e]) {
        if (cap_[e] == 0u) {
          continue;
        }
        const VertexId v = to_[e];
        const WideCost reduced =
            residualArcCost(e) + potential_[u] - potential_[v];
        if (reduced < 0) {
          return false;
        }
        const WideCost candidate = du + reduced;
        if (candidate >= distance_[v]) {
          continue;
        }
        distance_[v] = candidate;
        if (heap_position_[v] == std::numeric_limits<std::uint32_t>::max()) {
          heapInsert(v);
        } else {
          heapDecrease(v);
        }
      }
    }

    if (distance_[sink] == infinity) {
      return false;
    }
    for (std::size_t v = 0; v < node_count; ++v) {
      if (distance_[v] != infinity) {
        potential_[v] += distance_[v];
      }
    }

    const WideCost blocked = runZeroReducedBlockingFlow();
    if (blocked == 0) {
      return false;
    }
    sent += blocked;
    ++stat_phases_;
  }
  return true;
}

WideCost Solver::runZeroReducedBlockingFlow() {
  const VertexId source = static_cast<VertexId>(vertices_);
  const VertexId sink = static_cast<VertexId>(vertices_ + 1u);
  WideCost sent = 0;

  while (true) {
    std::fill(level_.begin(), level_.end(), std::int32_t{-1});
    std::size_t q_head = 0;
    std::size_t q_tail = 0;
    queue_[q_tail++] = source;
    level_[source] = 0;
    while (q_head < q_tail) {
      const VertexId u = queue_[q_head++];
      for (std::size_t e = head_[u]; e != kNone; e = next_[e]) {
        if (cap_[e] == 0u) {
          continue;
        }
        const VertexId v = to_[e];
        if (level_[v] >= 0) {
          continue;
        }
        const WideCost reduced =
            residualArcCost(e) + potential_[u] - potential_[v];
        if (reduced != 0) {
          continue;
        }
        level_[v] = level_[u] + 1;
        queue_[q_tail++] = v;
      }
    }
    if (level_[sink] < 0) {
      break;
    }

    for (std::size_t v = 0; v <= vertices_ + 1u; ++v) {
      current_[v] = head_[v];
    }
    std::size_t top = 0;
    stack_vertices_[0] = source;
    while (true) {
      const VertexId u = stack_vertices_[top];
      if (u == sink) {
        std::uint64_t bottleneck = std::numeric_limits<std::uint64_t>::max();
        for (std::size_t i = 0; i < top; ++i) {
          bottleneck = std::min(bottleneck, cap_[stack_edges_[i]]);
        }
        for (std::size_t i = 0; i < top; ++i) {
          const std::size_t e = stack_edges_[i];
          cap_[e] -= bottleneck;
          cap_[e ^ 1u] += bottleneck;
        }
        sent += static_cast<WideCost>(bottleneck);
        ++stat_pushes_;

        std::size_t saturated = top - 1u;
        while (saturated > 0u && cap_[stack_edges_[saturated]] != 0u) {
          --saturated;
        }
        const VertexId pivot = stack_vertices_[saturated];
        current_[pivot] = next_[stack_edges_[saturated]];
        top = saturated;
        continue;
      }

      VertexId& edge = current_[u];
      while (edge != kNone) {
        if (cap_[edge] != 0u) {
          const VertexId v = to_[edge];
          const WideCost reduced =
              residualArcCost(edge) + potential_[u] - potential_[v];
          if (level_[v] == level_[u] + 1 && reduced == 0) {
            break;
          }
        }
        edge = next_[edge];
      }
      if (edge == kNone) {
        level_[u] = -1;
        if (top == 0u) {
          break;
        }
        --top;
        const VertexId parent = stack_vertices_[top];
        current_[parent] = next_[stack_edges_[top]];
        continue;
      }

      stack_edges_[top] = edge;
      ++top;
      stack_vertices_[top] = to_[edge];
    }
  }
  return sent;
}

bool Solver::refine(WideCost epsilon, bool zero_is_admissible) {
  active_enqueue_ = false;
  for (std::size_t e = 0; e < residual_end_; ++e) {
    const std::uint64_t available = cap_[e];
    if (available == 0u) {
      continue;
    }
    const VertexId u = arcSource(e);
    const VertexId v = to_[e];
    const WideCost reduced =
        scaledArcCost(e) + potential_[u] - potential_[v];
    if (reduced < 0) {
      pushArc(e, available);
    }
  }

  in_queue_.resize(vertices_ + 1u);
  std::fill(in_queue_.begin(), in_queue_.end(), std::uint8_t{0});
  current_.resize(vertices_ + 1u);
  for (std::size_t v = 0; v <= vertices_; ++v) {
    current_[v] = head_[v];
  }
  queue_.resize(vertices_ + 1u);
  const std::size_t ring = vertices_ + 1u;
  std::size_t q_head = 0;
  active_ring_ = ring;
  active_tail_ = 0;

  for (std::size_t v = 0; v < vertices_; ++v) {
    if (excess_[v] > 0) {
      in_queue_[v] = 1;
      queue_[active_tail_] = static_cast<VertexId>(v);
      active_tail_ = ringNext(active_tail_, ring);
    }
  }

  active_enqueue_ = true;
  while (q_head != active_tail_) {
    const VertexId u = queue_[q_head];
    q_head = ringNext(q_head, ring);
    in_queue_[u] = 0;
    if (excess_[u] <= 0) {
      continue;
    }
    if (!discharge(u, epsilon, zero_is_admissible)) {
      return false;
    }
  }
  active_enqueue_ = false;
  return true;
}

bool Solver::discharge(VertexId u, WideCost epsilon,
                       bool zero_is_admissible) {
  std::size_t edge = current_[u];

  while (excess_[u] > 0) {
    while (edge != kNone) {
      if (cap_[edge] == 0u) {
        edge = next_[edge];
        continue;
      }
      const VertexId v = to_[edge];
      const WideCost reduced =
          scaledArcCost(edge) + potential_[u] - potential_[v];
      if (reduced < 0 || (zero_is_admissible && reduced == 0)) {
        break;
      }
      edge = next_[edge];
    }

    if (edge != kNone) {
      std::uint64_t amount = cap_[edge];
      if (excess_[u] < static_cast<WideCost>(amount)) {
        amount = static_cast<std::uint64_t>(excess_[u]);
      }
      pushArc(edge, amount);
      if (cap_[edge] == 0u) {
        edge = next_[edge];
      }
      current_[u] = static_cast<VertexId>(edge);
      continue;
    }

    if (head_[u] == kNone) {
      return false;
    }
    potential_[u] -= epsilon;
    ++stat_relabels_;
    edge = head_[u];
    current_[u] = static_cast<VertexId>(edge);
  }

  current_[u] = static_cast<VertexId>(edge);
  return true;
}

bool Solver::tightenPotentials() {
  if (vertices_ == 0u) {
    return true;
  }
  excess_.resize(vertices_);
  std::fill(excess_.begin(), excess_.end(), WideCost{0});
  distance_count_.resize(vertices_);
  std::fill(distance_count_.begin(), distance_count_.end(), std::uint32_t{0});
  in_queue_.resize(vertices_ + 1u);
  std::fill(in_queue_.begin(), in_queue_.end(), std::uint8_t{0});
  queue_.resize(vertices_ + 1u);

  const std::size_t ring = vertices_ + 1u;
  std::size_t q_head = 0;
  std::size_t q_tail = 0;
  for (std::size_t v = 0; v < vertices_; ++v) {
    in_queue_[v] = 1;
    queue_[q_tail] = static_cast<VertexId>(v);
    q_tail = ringNext(q_tail, ring);
  }

  while (q_head != q_tail) {
    const VertexId u = queue_[q_head];
    q_head = ringNext(q_head, ring);
    in_queue_[u] = 0;

    for (std::size_t e = head_[u]; e != kNone; e = next_[e]) {
      if (e >= residual_end_) {
        continue;
      }
      if (cap_[e] == 0u) {
        continue;
      }
      const VertexId v = to_[e];
      const WideCost weight =
          arcCost(e) + potential_[u] - potential_[v];
      const WideCost candidate = excess_[u] + weight;
      if (candidate >= excess_[v]) {
        continue;
      }
      excess_[v] = candidate;
      distance_count_[v] = distance_count_[u] + 1u;
      if (distance_count_[v] >= vertices_) {
        return false;
      }
      if (in_queue_[v] == 0u) {
        in_queue_[v] = 1;
        queue_[q_tail] = v;
        q_tail = ringNext(q_tail, ring);
      }
    }
  }

  for (std::size_t v = 0; v < vertices_; ++v) {
    potential_[v] += excess_[v];
  }
  return true;
}

bool Solver::audit(Status& status, WideCost& total_cost) {
  total_cost = 0;
  status = Status::Optimal;

  for (std::size_t v = 0; v < vertices_; ++v) {
    WideCost balance = -static_cast<WideCost>(supply_[v]);
    for (std::size_t e = head_[v]; e != kNone; e = next_[e]) {
      if (e >= residual_end_) {
        continue;
      }
      if ((e & 1u) == 0u) {
        balance += static_cast<WideCost>(cap_[e ^ 1u]);
      } else {
        balance -= static_cast<WideCost>(cap_[e]);
      }
    }
    if (balance != 0) {
      status = Status::InternalError;
      return false;
    }
  }

  for (std::size_t e = 0; e < residual_end_; ++e) {
    if (cap_[e] == 0u) {
      continue;
    }
    const VertexId u = arcSource(e);
    const VertexId v = to_[e];
    if (arcCost(e) + potential_[u] - potential_[v] < 0) {
      status = Status::InternalError;
      return false;
    }
  }

  for (std::size_t i = 0; i < active_arcs_; ++i) {
    const std::uint64_t flow = cap_[2u * i + 1u];
    if (flow == 0u) {
      continue;
    }
    const WideCost product =
        static_cast<WideCost>(arc_cost_[i]) *
        static_cast<WideCost>(flow);
    WideCost next_total = 0;
    if (__builtin_add_overflow(total_cost, product, &next_total)) {
      status = Status::CostOverflow;
      return false;
    }
    total_cost = next_total;
  }
  return true;
}

}  // namespace mcf
