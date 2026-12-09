#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <deque>
#include <limits>
#include <numeric>
#include <queue>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace gsb {

using i64 = std::int64_t;
using i128 = __int128_t;

enum class Status {
  Ok = 0,
  InvalidArgument = 1,
  InternalError = 2,
  BufferTooSmall = 3
};

enum class Mode {
  MaxWeight = 0,
  MaxCardinalityThenWeight = 1
};

struct Edge {
  int u = 0;
  int v = 0;
  int color = 0;
  i64 weight = 0;
};

struct Input {
  int vertex_count = 0;
  int color_count = 0;
  const Edge* edges = nullptr;
  int edge_count = 0;
  const i64* quota = nullptr;
};

struct Options {
  Mode mode = Mode::MaxWeight;
  bool produce_certificate = true;
};

struct Result {
  Status status = Status::Ok;
  std::string error;
  std::vector<int> selected;
  int cardinality = 0;
  i128 total = 0;
  std::vector<i128> graph_split;
  std::vector<i128> color_split;
  bool strict_unconstrained_certificate = false;
};

inline const char* status_name(Status status) {
  switch (status) {
    case Status::Ok: return "Ok";
    case Status::InvalidArgument: return "InvalidArgument";
    case Status::InternalError: return "InternalError";
    case Status::BufferTooSmall: return "BufferTooSmall";
  }
  return "Unknown";
}

inline std::string to_string_i128(i128 value) {
  if (value == 0) return "0";
  bool negative = value < 0;
  if (negative) value = -value;
  std::string out;
  while (value > 0) {
    out.push_back(char('0' + value % 10));
    value /= 10;
  }
  if (negative) out.push_back('-');
  std::reverse(out.begin(), out.end());
  return out;
}

inline bool valid_input(const Input& input, std::string* error = nullptr) {
  auto fail = [&](const char* message) {
    if (error != nullptr) *error = message;
    return false;
  };
  if (input.vertex_count < 0 || input.color_count < 0 || input.edge_count < 0)
    return fail("negative dimension");
  if (input.edge_count > 0 && input.edges == nullptr)
    return fail("null edges");
  if (input.color_count > 0 && input.quota == nullptr)
    return fail("null quotas");
  for (int e = 0; e < input.edge_count; ++e) {
    const Edge& edge = input.edges[e];
    if (edge.u < 0 || edge.u >= input.vertex_count ||
        edge.v < 0 || edge.v >= input.vertex_count)
      return fail("vertex id out of range");
    if (edge.color < 0 || edge.color >= input.color_count)
      return fail("color id out of range");
  }
  for (int c = 0; c < input.color_count; ++c) {
    if (input.quota[c] < 0) return fail("negative quota");
  }
  return true;
}

class Dsu {
 public:
  explicit Dsu(int n = 0) : parent_(n), size_(n, 1) {
    std::iota(parent_.begin(), parent_.end(), 0);
  }
  int find(int x) {
    if (parent_[x] == x) return x;
    return parent_[x] = find(parent_[x]);
  }
  bool unite(int a, int b) {
    a = find(a);
    b = find(b);
    if (a == b) return false;
    if (size_[a] < size_[b]) std::swap(a, b);
    parent_[b] = a;
    size_[a] += size_[b];
    return true;
  }
 private:
  std::vector<int> parent_;
  std::vector<int> size_;
};

struct FeasibilityReport {
  bool valid = false;
  std::string reason;
  int cardinality = 0;
};

inline FeasibilityReport check_feasible(const Input& input,
                                       std::span<const int> selected,
                                       std::string* error = nullptr) {
  std::string reason;
  if (!valid_input(input, &reason)) {
    if (error != nullptr) *error = reason;
    return {false, reason, 0};
  }
  Dsu dsu(input.vertex_count);
  std::vector<int> color_count(input.color_count, 0);
  std::vector<unsigned char> seen(input.edge_count, 0);
  for (int id : selected) {
    if (id < 0 || id >= input.edge_count)
      return {false, "selected edge id out of range", 0};
    if (seen[id]) return {false, "duplicate selected edge", 0};
    seen[id] = 1;
    const Edge& edge = input.edges[id];
    if (edge.u == edge.v || !dsu.unite(edge.u, edge.v))
      return {false, "selected edges contain a cycle", 0};
    if (++color_count[edge.color] > input.quota[edge.color])
      return {false, "color quota exceeded", 0};
  }
  return {true, {}, static_cast<int>(selected.size())};
}

struct VerifyReport {
  bool valid = false;
  std::string reason;
  i128 selected_original_weight = 0;
  i128 selected_graph_split = 0;
  i128 selected_color_split = 0;
  i128 graph_optimum = 0;
  i128 color_optimum = 0;
  int checked_cardinality = -1;
};

namespace detail {

using u128 = __uint128_t;

inline u128 signed_key_to_unsigned(i128 value) {
  return static_cast<u128>(value) ^ (static_cast<u128>(1) << 127);
}

// LSD radix sort of edge ids by their signed 128-bit key, ascending.
// The key width is fixed by the component contract, so this is linear.
inline void radix_sort_indices(std::vector<int>& order,
                               std::span<const i128> keys) {
  const int m = static_cast<int>(order.size());
  if (m <= 1) return;
  std::vector<int> temporary(m);
  for (int shift = 0; shift < 16; ++shift) {
    int count[256] = {};
    for (int id = 0; id < m; ++id) {
      const u128 bits = signed_key_to_unsigned(keys[id]);
      const int byte = static_cast<int>((bits >> (8 * shift)) & 255ULL);
      ++count[byte];
    }
    int position[256];
    int total = 0;
    for (int byte = 0; byte < 256; ++byte) {
      position[byte] = total;
      total += count[byte];
    }
    for (int index = 0; index < m; ++index) {
      const int id = order[index];
      const u128 bits = signed_key_to_unsigned(keys[id]);
      const int byte = static_cast<int>((bits >> (8 * shift)) & 255ULL);
      temporary[position[byte]++] = id;
    }
    order.swap(temporary);
  }
}

}  // namespace detail

// Verifies an additive split.  With required_cardinality < 0 it checks the
// literal unconstrained matroid optima demanded by the delivery contract.
// With required_cardinality >= 0 it checks the fixed-cardinality truncation
// certificate used by the lexicographic mode when negative edges are present.
inline VerifyReport verify_certificate(
    const Input& input, std::span<const int> selected,
    std::span<const i128> graph_split, std::span<const i128> color_split,
    Mode mode = Mode::MaxWeight, int required_cardinality = -1) {
  VerifyReport report;
  std::string reason;
  if (!valid_input(input, &reason)) {
    report.reason = reason;
    return report;
  }
  const int m = input.edge_count;
  if (graph_split.size() != static_cast<size_t>(m) ||
      color_split.size() != static_cast<size_t>(m)) {
    report.reason = "split length mismatch";
    return report;
  }
  if (mode == Mode::MaxCardinalityThenWeight && required_cardinality < 0)
    required_cardinality = static_cast<int>(selected.size());
  report.checked_cardinality = required_cardinality;

  FeasibilityReport feasible = check_feasible(input, selected);
  if (!feasible.valid) {
    report.reason = feasible.reason;
    return report;
  }

  std::vector<unsigned char> is_selected(m, 0);
  for (int id : selected) {
    is_selected[id] = 1;
    const Edge& edge = input.edges[id];
    report.selected_original_weight += static_cast<i128>(edge.weight);
    report.selected_graph_split += graph_split[id];
    report.selected_color_split += color_split[id];
  }
  for (int e = 0; e < m; ++e) {
    if (graph_split[e] + color_split[e] != static_cast<i128>(input.edges[e].weight)) {
      report.reason = "weight split does not sum to original weight";
      return report;
    }
  }
  if (report.selected_graph_split + report.selected_color_split !=
      report.selected_original_weight) {
    report.reason = "selected split total disagrees with original total";
    return report;
  }

  std::vector<int> order(m);
  std::iota(order.begin(), order.end(), 0);

  auto graph_optimum = [&](i128* selected_side_sum) -> i128 {
    detail::radix_sort_indices(order, graph_split);
    Dsu dsu(input.vertex_count);
    i128 value = 0;
    int chosen = 0;
    for (auto order_it = order.rbegin(); order_it != order.rend(); ++order_it) {
      const int e = *order_it;
      const Edge& edge = input.edges[e];
      if (edge.u == edge.v) continue;
      if (required_cardinality < 0) {
        if (graph_split[e] <= 0) continue;
      } else if (chosen >= required_cardinality) {
        break;
      }
      if (!dsu.unite(edge.u, edge.v)) continue;
      value += graph_split[e];
      ++chosen;
    }
    if (selected_side_sum != nullptr) *selected_side_sum = report.selected_graph_split;
    return value;
  };

  auto color_optimum = [&]() -> i128 {
    detail::radix_sort_indices(order, color_split);
    std::vector<int> count(input.color_count, 0);
    i128 value = 0;
    int chosen = 0;
    for (auto order_it = order.rbegin(); order_it != order.rend(); ++order_it) {
      const int e = *order_it;
      const int c = input.edges[e].color;
      if (required_cardinality < 0) {
        if (color_split[e] <= 0) continue;
      } else if (chosen >= required_cardinality) {
        break;
      }
      if (static_cast<i64>(count[c]) >= input.quota[c]) continue;
      value += color_split[e];
      ++count[c];
      ++chosen;
    }
    return value;
  };

  report.graph_optimum = graph_optimum(nullptr);
  report.color_optimum = color_optimum();
  if (report.graph_optimum != report.selected_graph_split) {
    report.reason = "selected set is not graph-side optimal";
    return report;
  }
  if (report.color_optimum != report.selected_color_split) {
    report.reason = "selected set is not color-side optimal";
    return report;
  }
  if (report.graph_optimum + report.color_optimum != report.selected_original_weight) {
    report.reason = "dual objective gap is nonzero";
    return report;
  }
  report.valid = true;
  return report;
}

struct CertificateBuildResult {
  bool ok = false;
  std::string error;
  std::vector<i128> graph_split;
  std::vector<i128> color_split;
};

// Reference certificate construction by explicitly writing every local
// optimality inequality as a difference constraint.  It is used by exhaustive
// tests; the production builder compresses the same hyper-constraints.
inline CertificateBuildResult build_strict_certificate_reference(
    const Input& input, std::span<const int> selected) {
  CertificateBuildResult out;
  std::string reason;
  if (!valid_input(input, &reason)) {
    out.error = reason;
    return out;
  }
  const int m = input.edge_count;
  const int n = input.vertex_count;
  const int colors = input.color_count;
  std::vector<unsigned char> is_selected(m, 0);
  std::vector<int> color_count(colors, 0);
  for (int id : selected) {
    if (id < 0 || id >= m) {
      out.error = "selected id out of range";
      return out;
    }
    is_selected[id] = 1;
    ++color_count[input.edges[id].color];
  }

  std::vector<std::vector<std::pair<int, int>>> tree(n);
  std::vector<int> selected_edges;
  selected_edges.reserve(static_cast<int>(selected.size()));
  for (int e = 0; e < m; ++e) {
    if (!is_selected[e]) continue;
    selected_edges.push_back(e);
    const Edge& edge = input.edges[e];
    if (edge.u != edge.v) {
      tree[edge.u].push_back({edge.v, e});
      tree[edge.v].push_back({edge.u, e});
    }
  }
  std::vector<int> parent_vertex(n, -1), parent_edge(n, -1), depth(n, -1),
      component(n, -1);
  std::vector<int> stack;
  for (int root = 0; root < n; ++root) {
    if (depth[root] != -1) continue;
    depth[root] = 0;
    component[root] = root;
    stack.push_back(root);
    while (!stack.empty()) {
      int u = stack.back();
      stack.pop_back();
      for (auto [v, edge_id] : tree[u]) {
        if (depth[v] != -1) continue;
        depth[v] = depth[u] + 1;
        parent_vertex[v] = u;
        parent_edge[v] = edge_id;
          component[v] = root;
        stack.push_back(v);
      }
    }
  }

  const int zero_node = m;
  const int nodes = m + 1;
  struct Constraint { int from; int to; i128 cost; };
  std::vector<Constraint> constraints;
  auto add_constraint = [&](int from, int to, i128 cost) {
    constraints.push_back({from, to, cost});
  };

  for (int e : selected_edges) {
    const i128 w = static_cast<i128>(input.edges[e].weight);
    add_constraint(e, zero_node, 0);
    add_constraint(zero_node, e, w);
  }

  for (int f = 0; f < m; ++f) {
    if (is_selected[f]) continue;
    const Edge& edge = input.edges[f];
    if (edge.u == edge.v) continue;
    if (component[edge.u] != component[edge.v]) {
      add_constraint(zero_node, f, 0);
      for (int e : selected_edges) add_constraint(e, f, 0);
    } else {
      int a = edge.u, b = edge.v;
      while (depth[a] > depth[b]) {
        add_constraint(parent_edge[a], f, 0);
        a = parent_vertex[a];
      }
      while (depth[b] > depth[a]) {
        add_constraint(parent_edge[b], f, 0);
        b = parent_vertex[b];
      }
      while (a != b) {
        add_constraint(parent_edge[a], f, 0);
        a = parent_vertex[a];
        add_constraint(parent_edge[b], f, 0);
        b = parent_vertex[b];
      }
    }
  }

  std::vector<std::vector<int>> selected_by_color(colors);
  std::vector<std::vector<int>> outside_by_color(colors);
  for (int e : selected_edges) selected_by_color[input.edges[e].color].push_back(e);
  for (int e = 0; e < m; ++e)
    if (!is_selected[e]) outside_by_color[input.edges[e].color].push_back(e);

  for (int c = 0; c < colors; ++c) {
    const i64 quota = input.quota[c];
    const int k = color_count[c];
    if (quota == 0) continue;
    if (static_cast<i64>(k) < quota) {
      for (int f : outside_by_color[c]) {
        add_constraint(f, zero_node,
                       -static_cast<i128>(input.edges[f].weight));
      }
    } else {
      for (int f : outside_by_color[c]) {
        const i128 wf = static_cast<i128>(input.edges[f].weight);
        for (int e : selected_by_color[c]) {
          const i128 we = static_cast<i128>(input.edges[e].weight);
          add_constraint(f, e, we - wf);
        }
      }
    }
  }

  std::vector<i128> dist(nodes, 0);
  for (int round = 0; round < nodes; ++round) {
    bool changed = false;
    for (const Constraint& constraint : constraints) {
      const i128 candidate = dist[constraint.from] + constraint.cost;
      if (candidate < dist[constraint.to]) {
        dist[constraint.to] = candidate;
        changed = true;
      }
    }
    if (!changed) break;
    if (round == nodes - 1) {
      out.error = "certificate constraint system is infeasible";
      return out;
    }
  }

  const i128 shift = dist[zero_node];
  out.graph_split.resize(m);
  out.color_split.resize(m);
  for (int e = 0; e < m; ++e) {
    out.graph_split[e] = dist[e] - shift;
    out.color_split[e] = static_cast<i128>(input.edges[e].weight) - out.graph_split[e];
  }
  out.ok = true;
  return out;
}

namespace detail {

struct AugmentResult {
  bool found = false;
  std::vector<int> path;
  i128 path_cost = 0;
};

// Correct reference engine.  It is deliberately compact and deterministic;
// the reusable workspace engine in workspace.hpp shares the same exchange
// orientation and certificate invariants.
class ReferenceSolver {
 public:
  ReferenceSolver(const Input& input, Options options)
      : input_(input), options_(options), m_(input.edge_count),
        n_(input.vertex_count), c_(input.color_count) {}

  Result run() {
    if (!valid_input(input_, &last_error_)) return failure(Status::InvalidArgument);
    on_.assign(m_, 0);
    best_on_.assign(m_, 0);
    current_total_ = 0;
    best_total_ = 0;
    int best_cardinality = 0;

    const int max_iterations = m_ + 1;
    for (int iteration = 0; iteration < max_iterations; ++iteration) {
      AugmentResult aug = find_augmenting_path();
      if (!aug.found) break;
      for (int id : aug.path) on_[id] = static_cast<unsigned char>(!on_[id]);
      current_total_ -= aug.path_cost;
      const int cardinality = iteration + 1;

      if (options_.mode == Mode::MaxWeight) {
        if (current_total_ > best_total_) {
          best_total_ = current_total_;
          best_on_ = on_;
          best_cardinality = cardinality;
        }
      } else {
        best_total_ = current_total_;
        best_on_ = on_;
        best_cardinality = cardinality;
      }
      if (cardinality >= std::min(n_ > 0 ? n_ - 1 : 0, m_)) {
        // The partition rank can still be smaller, but the exchange search
        // will terminate if no path exists.  This bound only guards loops.
      }
    }

    Result result;
    result.status = Status::Ok;
    if (options_.mode == Mode::MaxWeight) {
      result.total = best_total_;
      result.cardinality = best_cardinality;
      for (int e = 0; e < m_; ++e) if (best_on_[e]) result.selected.push_back(e);
    } else {
      result.total = best_total_;
      result.cardinality = best_cardinality;
      for (int e = 0; e < m_; ++e) if (best_on_[e]) result.selected.push_back(e);
    }
    result.graph_split.assign(m_, 0);
    result.color_split.assign(m_, 0);
    return result;
  }

 private:
  Result failure(Status status) {
    Result result;
    result.status = status;
    result.error = last_error_;
    return result;
  }

  i128 node_length(int e) const {
    return on_[e] ? static_cast<i128>(input_.edges[e].weight)
                  : -static_cast<i128>(input_.edges[e].weight);
  }

  AugmentResult find_augmenting_path() {
    std::vector<int> color_count(c_, 0);
    std::vector<std::vector<int>> out_by_color(c_);
    std::vector<int> selected;
    selected.reserve(m_);
    for (int e = 0; e < m_; ++e) {
      if (on_[e]) {
        selected.push_back(e);
        ++color_count[input_.edges[e].color];
      }
    }
    for (int e = 0; e < m_; ++e) {
      if (!on_[e]) out_by_color[input_.edges[e].color].push_back(e);
    }

    std::vector<std::vector<std::pair<int, int>>> tree(n_);
    for (int e : selected) {
      const Edge& edge = input_.edges[e];
      if (edge.u == edge.v) continue;
      tree[edge.u].push_back({edge.v, e});
      tree[edge.v].push_back({edge.u, e});
    }
    std::vector<int> parent_vertex(n_, -1), parent_edge(n_, -1),
        depth(n_, -1), component(n_, -1);
    std::vector<int> stack;
    stack.reserve(n_);
    for (int root = 0; root < n_; ++root) {
      if (depth[root] != -1) continue;
      depth[root] = 0;
      component[root] = root;
      stack.push_back(root);
      while (!stack.empty()) {
        int u = stack.back();
        stack.pop_back();
        for (auto [v, edge_id] : tree[u]) {
          if (depth[v] != -1) continue;
          depth[v] = depth[u] + 1;
          parent_vertex[v] = u;
          parent_edge[v] = edge_id;
          component[v] = root;
          stack.push_back(v);
        }
      }
    }

    std::vector<int> sources, sinks, spare_outside;
    sources.reserve(m_);
    sinks.reserve(m_);
    spare_outside.reserve(m_);
    for (int e = 0; e < m_; ++e) {
      if (on_[e]) continue;
      const Edge& edge = input_.edges[e];
      const int color = edge.color;
      if (static_cast<i64>(color_count[color]) < input_.quota[color]) {
        sources.push_back(e);
        spare_outside.push_back(e);
      }
      if (edge.u != edge.v && component[edge.u] != component[edge.v])
        sinks.push_back(e);
    }

    std::vector<std::vector<int>> graph(m_);
    for (int f = 0; f < m_; ++f) {
      if (on_[f]) continue;
      const Edge& edge = input_.edges[f];
      if (edge.u == edge.v) continue;
      if (component[edge.u] != component[edge.v]) {
        graph[f].insert(graph[f].end(), selected.begin(), selected.end());
      } else {
        int u = edge.u, v = edge.v;
        while (depth[u] > depth[v]) {
          graph[f].push_back(parent_edge[u]);
          u = parent_vertex[u];
        }
        while (depth[v] > depth[u]) {
          graph[f].push_back(parent_edge[v]);
          v = parent_vertex[v];
        }
        while (u != v) {
          graph[f].push_back(parent_edge[u]);
          u = parent_vertex[u];
          graph[f].push_back(parent_edge[v]);
          v = parent_vertex[v];
        }
      }
    }
    for (int e : selected) {
      const int color = input_.edges[e].color;
      if (static_cast<i64>(color_count[color]) < input_.quota[color]) {
        graph[e].insert(graph[e].end(), spare_outside.begin(), spare_outside.end());
      } else {
        graph[e].insert(graph[e].end(), out_by_color[color].begin(),
                       out_by_color[color].end());
      }
    }

    const i128 INF = (i128(1) << 120);
    std::vector<i128> dist(m_, INF);
    std::vector<int> parent(m_, -2), hops(m_, 0);
    std::vector<unsigned char> in_queue(m_, 0);
    std::deque<int> queue;
    for (int s : sources) {
      dist[s] = node_length(s);
      parent[s] = -1;
      hops[s] = 0;
      queue.push_back(s);
      in_queue[s] = 1;
    }

    long long relaxations = 0;
    const long long relaxation_limit = 200000000LL;
    while (!queue.empty()) {
      int u = queue.front();
      queue.pop_front();
      in_queue[u] = 0;
      if (dist[u] == INF) continue;
      for (int v : graph[u]) {
        const i128 nd = dist[u] + node_length(v);
        const int nh = hops[u] + 1;
        if (nd < dist[v] || (nd == dist[v] && nh < hops[v])) {
          if (++relaxations > relaxation_limit) {
            last_error_ = "shortest-path relaxation limit";
            return {};
          }
          dist[v] = nd;
          hops[v] = nh;
          parent[v] = u;
          if (!in_queue[v]) {
            in_queue[v] = 1;
            queue.push_back(v);
          }
        }
      }
    }

    int target = -1;
    for (int t : sinks) {
      if (dist[t] == INF) continue;
      if (target == -1 || dist[t] < dist[target] ||
          (dist[t] == dist[target] &&
           (hops[t] < hops[target] || (hops[t] == hops[target] && t < target))))
        target = t;
    }
    if (target == -1) return {};

    AugmentResult result;
    result.found = true;
    result.path_cost = dist[target];
    int cur = target;
    std::vector<unsigned char> on_path(m_, 0);
    while (cur != -1) {
      if (cur < 0 || cur >= m_ || on_path[cur]) {
        last_error_ = "cyclic augmenting path";
        return {};
      }
      on_path[cur] = 1;
      result.path.push_back(cur);
      cur = parent[cur];
    }
    std::reverse(result.path.begin(), result.path.end());
    return result;
  }

  const Input& input_;
  Options options_;
  int m_;
  int n_;
  int c_;
  std::vector<unsigned char> on_;
  std::vector<unsigned char> best_on_;
  i128 current_total_ = 0;
  i128 best_total_ = 0;
  std::string last_error_;
};

}  // namespace detail

}  // namespace gsb

#include "reusable_solver.hpp"
#include "certificate_fast.hpp"

namespace gsb {

inline Result solve(const Input& input, const Options& options = {}) {
  Result result;
  SolverWorkspace workspace(input.vertex_count, input.edge_count,
                           input.color_count);
  ReusableSolver solver(workspace);
  ReusableSolveOutput output = solver.solve(input, options);
  if (output.status != Status::Ok) {
    result.status = output.status;
    result.error = output.error;
    return result;
  }
  result.status = Status::Ok;
  result.cardinality = output.cardinality;
  result.total = output.total;
  result.selected.assign(output.selected, output.selected + output.selected_count);
  if (result.status == Status::Ok && options.produce_certificate &&
      options.mode == Mode::MaxWeight) {
    FastCertificateBuildResult certificate =
        build_strict_certificate_fast(input, result.selected);
    if (certificate.ok) {
      result.graph_split = std::move(certificate.graph_split);
      result.color_split = std::move(certificate.color_split);
      result.strict_unconstrained_certificate = true;
    } else {
      result.status = Status::InternalError;
      result.error = certificate.error;
    }
  } else if (result.status == Status::Ok && options.produce_certificate &&
             options.mode == Mode::MaxCardinalityThenWeight) {
    FastCertificateBuildResult certificate =
        build_strict_certificate_fast(input, result.selected, true);
    if (certificate.ok) {
      result.graph_split = std::move(certificate.graph_split);
      result.color_split = std::move(certificate.color_split);
      result.strict_unconstrained_certificate = false;
    } else {
      result.status = Status::InternalError;
      result.error = certificate.error;
    }
  }
  return result;
}

}  // namespace gsb
