#pragma once

#include "color_forest.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace gsb {

class SolverWorkspace {
 public:
  SolverWorkspace() = default;

  SolverWorkspace(int max_vertices, int max_edges, int max_colors) {
    configure(max_vertices, max_edges, max_colors);
  }

  void configure(int max_vertices, int max_edges, int max_colors) {
    max_vertices_ = std::max(0, max_vertices);
    max_edges_ = std::max(0, max_edges);
    max_colors_ = std::max(0, max_colors);
    const int node_capacity = max_edges_ + max_colors_ + 2;

    on_.assign(max_edges_, 0);
    best_on_.assign(max_edges_, 0);
    is_source_.assign(max_edges_, 0);
    is_sink_.assign(max_edges_, 0);
    next_out_.assign(max_edges_, -1);
    selected_.assign(max_edges_, 0);
    source_list_.assign(max_edges_, 0);
    path_.assign(max_edges_, 0);
    selected_output_.reserve(max_edges_);

    parent_vertex_.assign(max_vertices_, -1);
    parent_edge_.assign(max_vertices_, -1);
    depth_.assign(max_vertices_, -1);
    component_.assign(max_vertices_, -1);
    tree_head_.assign(max_vertices_, -1);
    dfs_stack_.assign(max_vertices_, 0);
    tree_to_.assign(2 * max_edges_, 0);
    tree_edge_.assign(2 * max_edges_, 0);
    tree_next_.assign(2 * max_edges_, -1);

    color_count_.assign(max_colors_, 0);
    color_head_.assign(max_colors_, -1);

    potential_.assign(node_capacity, 0);
    dijkstra_dist_.assign(node_capacity, 0);
    spfa_dist_.assign(node_capacity, 0);
    parent_.assign(node_capacity, -2);
    heap_node_.assign(node_capacity, -1);
    heap_position_.assign(node_capacity, -1);
    queue_nodes_.assign(node_capacity, 0);
    in_queue_.assign(node_capacity, 0);
  }

  size_t workspace_bytes() const {
    size_t bytes = 0;
    bytes += on_.size() * sizeof(on_[0]);
    bytes += best_on_.size() * sizeof(best_on_[0]);
    bytes += is_source_.size() * sizeof(is_source_[0]);
    bytes += is_sink_.size() * sizeof(is_sink_[0]);
    bytes += next_out_.size() * sizeof(next_out_[0]);
    bytes += selected_.size() * sizeof(selected_[0]);
    bytes += source_list_.size() * sizeof(source_list_[0]);
    bytes += path_.size() * sizeof(path_[0]);
    bytes += selected_output_.capacity() * sizeof(int);
    bytes += parent_vertex_.size() * sizeof(parent_vertex_[0]);
    bytes += parent_edge_.size() * sizeof(parent_edge_[0]);
    bytes += depth_.size() * sizeof(depth_[0]);
    bytes += component_.size() * sizeof(component_[0]);
    bytes += tree_head_.size() * sizeof(tree_head_[0]);
    bytes += dfs_stack_.size() * sizeof(dfs_stack_[0]);
    bytes += tree_to_.size() * sizeof(tree_to_[0]);
    bytes += tree_edge_.size() * sizeof(tree_edge_[0]);
    bytes += tree_next_.size() * sizeof(tree_next_[0]);
    bytes += color_count_.size() * sizeof(color_count_[0]);
    bytes += color_head_.size() * sizeof(color_head_[0]);
    bytes += potential_.size() * sizeof(potential_[0]);
    bytes += dijkstra_dist_.size() * sizeof(dijkstra_dist_[0]);
    bytes += spfa_dist_.size() * sizeof(spfa_dist_[0]);
    bytes += parent_.size() * sizeof(parent_[0]);
    bytes += heap_node_.size() * sizeof(heap_node_[0]);
    bytes += heap_position_.size() * sizeof(heap_position_[0]);
    bytes += queue_nodes_.size() * sizeof(queue_nodes_[0]);
    bytes += in_queue_.size() * sizeof(in_queue_[0]);
    return bytes;
  }

  int max_vertices() const { return max_vertices_; }
  int max_edges() const { return max_edges_; }
  int max_colors() const { return max_colors_; }

 private:
  friend class ReusableSolver;
  int max_vertices_ = 0;
  int max_edges_ = 0;
  int max_colors_ = 0;

  std::vector<unsigned char> on_;
  std::vector<unsigned char> best_on_;
  std::vector<unsigned char> is_source_;
  std::vector<unsigned char> is_sink_;
  std::vector<int> next_out_;
  std::vector<int> selected_;
  std::vector<int> source_list_;
  std::vector<int> path_;
  std::vector<int> selected_output_;

  std::vector<int> parent_vertex_;
  std::vector<int> parent_edge_;
  std::vector<int> depth_;
  std::vector<int> component_;
  std::vector<int> tree_head_;
  std::vector<int> dfs_stack_;
  std::vector<int> tree_to_;
  std::vector<int> tree_edge_;
  std::vector<int> tree_next_;

  std::vector<int> color_count_;
  std::vector<int> color_head_;

  std::vector<i128> potential_;
  std::vector<i128> dijkstra_dist_;
  std::vector<i128> spfa_dist_;
  std::vector<int> parent_;
  std::vector<int> heap_node_;
  std::vector<int> heap_position_;
  std::vector<int> queue_nodes_;
  std::vector<unsigned char> in_queue_;
};

struct ReusableSolveOutput {
  Status status = Status::Ok;
  std::string error;
  int cardinality = 0;
  i128 total = 0;
  const int* selected = nullptr;
  int selected_count = 0;
  int fallback_searches = 0;
  int dijkstra_searches = 0;
};

class ReusableSolver {
 public:
  explicit ReusableSolver(SolverWorkspace& workspace) : ws_(workspace) {}

  ReusableSolveOutput solve(const Input& input, const Options& options = {}) {
    ReusableSolveOutput output;
    std::string validation_error;
    if (!valid_input(input, &validation_error)) {
      output.status = Status::InvalidArgument;
      output.error = validation_error;
      return output;
    }
    if (input.vertex_count > ws_.max_vertices() ||
        input.edge_count > ws_.max_edges() ||
        input.color_count > ws_.max_colors()) {
      output.status = Status::BufferTooSmall;
      output.error = "workspace capacity is smaller than input";
      return output;
    }

    input_ = &input;
    options_ = options;
    n_ = input.vertex_count;
    m_ = input.edge_count;
    c_ = input.color_count;
    source_aux_ = m_ + c_;
    sink_aux_ = source_aux_ + 1;
    node_count_ = m_ + c_ + 2;
    fallback_count_ = 0;
    dijkstra_count_ = 0;

    std::fill(ws_.on_.begin(), ws_.on_.begin() + m_, 0);
    std::fill(ws_.best_on_.begin(), ws_.best_on_.begin() + m_, 0);
    std::fill(ws_.potential_.begin(), ws_.potential_.begin() + node_count_, 0);

    i128 current_total = 0;
    i128 best_total = 0;
    int best_cardinality = 0;

    for (int iteration = 0; iteration <= m_; ++iteration) {
      BuildState state = build_state();
      if (state.source_count == 0 || state.sink_count == 0) break;

      PathResult path = find_path(state);
      if (!path.found) break;
      for (int i = 0; i < path.length; ++i)
        ws_.on_[ws_.path_[i]] = static_cast<unsigned char>(!ws_.on_[ws_.path_[i]]);
      current_total -= path.cost;
      const int cardinality = iteration + 1;

      if (options_.mode == Mode::MaxWeight) {
        if (current_total > best_total) {
          best_total = current_total;
          best_cardinality = cardinality;
          std::copy(ws_.on_.begin(), ws_.on_.begin() + m_,
                    ws_.best_on_.begin());
        }
      } else {
        best_total = current_total;
        best_cardinality = cardinality;
        std::copy(ws_.on_.begin(), ws_.on_.begin() + m_,
                  ws_.best_on_.begin());
      }
    }

    const std::vector<unsigned char>& chosen =
        options_.mode == Mode::MaxWeight ? ws_.best_on_ : ws_.on_;
    ws_.selected_output_.clear();
    for (int e = 0; e < m_; ++e)
      if (chosen[e]) ws_.selected_output_.push_back(e);

    output.status = Status::Ok;
    output.cardinality = best_cardinality;
    output.total = best_total;
    output.selected = ws_.selected_output_.data();
    output.selected_count = static_cast<int>(ws_.selected_output_.size());
    output.fallback_searches = fallback_count_;
    output.dijkstra_searches = dijkstra_count_;
    return output;
  }

 private:
  struct BuildState {
    int selected_count = 0;
    int source_count = 0;
    int sink_count = 0;
    int tree_edge_count = 0;
  };

  struct PathResult {
    bool found = false;
    int length = 0;
    i128 cost = 0;
  };

  i128 node_length(int e) const {
    return ws_.on_[e] ? static_cast<i128>(input_->edges[e].weight)
                      : -static_cast<i128>(input_->edges[e].weight);
  }

  i128 arc_cost(int from, int to) const {
    if (to == sink_aux_) return 0;
    if (from == source_aux_ || (from < m_ && to < m_))
      return node_length(to);
    if (from < m_ && to >= m_ && to < source_aux_) return 0;
    if (from >= m_ && from < source_aux_ && to < m_)
      return node_length(to);
    return node_length(to);
  }

  BuildState build_state() {
    BuildState state;
    std::fill(ws_.color_count_.begin(), ws_.color_count_.begin() + c_, 0);
    std::fill(ws_.color_head_.begin(), ws_.color_head_.begin() + c_, -1);
    std::fill(ws_.parent_vertex_.begin(), ws_.parent_vertex_.begin() + n_, -1);
    std::fill(ws_.parent_edge_.begin(), ws_.parent_edge_.begin() + n_, -1);
    std::fill(ws_.depth_.begin(), ws_.depth_.begin() + n_, -1);
    std::fill(ws_.component_.begin(), ws_.component_.begin() + n_, -1);
    std::fill(ws_.tree_head_.begin(), ws_.tree_head_.begin() + n_, -1);
    std::fill(ws_.is_source_.begin(), ws_.is_source_.begin() + m_, 0);
    std::fill(ws_.is_sink_.begin(), ws_.is_sink_.begin() + m_, 0);

    for (int e = 0; e < m_; ++e) {
      if (!ws_.on_[e]) continue;
      ws_.selected_[state.selected_count++] = e;
      ++ws_.color_count_[input_->edges[e].color];
    }

    int tree_arc_count = 0;
    auto add_tree_arc = [&](int u, int v, int edge) {
      const int slot = tree_arc_count++;
      ws_.tree_to_[slot] = v;
      ws_.tree_edge_[slot] = edge;
      ws_.tree_next_[slot] = ws_.tree_head_[u];
      ws_.tree_head_[u] = slot;
    };
    for (int i = 0; i < state.selected_count; ++i) {
      const Edge& edge = input_->edges[ws_.selected_[i]];
      add_tree_arc(edge.u, edge.v, ws_.selected_[i]);
      add_tree_arc(edge.v, edge.u, ws_.selected_[i]);
    }
    state.tree_edge_count = tree_arc_count;

    int stack_top = 0;
    for (int root = 0; root < n_; ++root) {
      if (ws_.depth_[root] != -1) continue;
      ws_.depth_[root] = 0;
      ws_.component_[root] = root;
      ws_.dfs_stack_[stack_top++] = root;
      while (stack_top > 0) {
        const int u = ws_.dfs_stack_[--stack_top];
        for (int slot = ws_.tree_head_[u]; slot != -1;
             slot = ws_.tree_next_[slot]) {
          const int v = ws_.tree_to_[slot];
          if (ws_.depth_[v] != -1) continue;
          ws_.depth_[v] = ws_.depth_[u] + 1;
          ws_.parent_vertex_[v] = u;
          ws_.parent_edge_[v] = ws_.tree_edge_[slot];
          ws_.component_[v] = root;
          ws_.dfs_stack_[stack_top++] = v;
        }
      }
    }

    for (int e = 0; e < m_; ++e) {
      if (ws_.on_[e]) continue;
      const Edge& edge = input_->edges[e];
      const int color = edge.color;
      ws_.next_out_[e] = ws_.color_head_[color];
      ws_.color_head_[color] = e;
      if (static_cast<i64>(ws_.color_count_[color]) < input_->quota[color]) {
        ws_.is_source_[e] = 1;
        ws_.source_list_[state.source_count++] = e;
      }
      if (edge.u != edge.v && ws_.component_[edge.u] != ws_.component_[edge.v]) {
        ws_.is_sink_[e] = 1;
        ++state.sink_count;
      }
    }
    return state;
  }

  PathResult find_path(const BuildState& state) {
    source_count_local_ = state.source_count;
    int direct = find_direct_edge();
    if (direct != -1) {
      ws_.potential_[direct] -= node_length(direct);
      PathResult result;
      result.found = true;
      result.length = 1;
      ws_.path_[0] = direct;
      result.cost = node_length(direct);
      return result;
    }

    ++dijkstra_count_;
    if (dijkstra_path()) return reconstruct_path();
    ++fallback_count_;
    if (spfa_path()) return reconstruct_path();
    return {};
  }

  int find_direct_edge() const {
    int maximum_edge = -1;
    for (int e = 0; e < m_; ++e) {
      if (ws_.on_[e]) continue;
      if (maximum_edge == -1 ||
          input_->edges[e].weight > input_->edges[maximum_edge].weight)
        maximum_edge = e;
    }
    if (maximum_edge == -1) return -1;
    const i64 maximum_weight = input_->edges[maximum_edge].weight;
    int direct = -1;
    for (int e = 0; e < m_; ++e) {
      if (ws_.on_[e] || input_->edges[e].weight != maximum_weight) continue;
      if (ws_.is_source_[e] && ws_.is_sink_[e] && (direct == -1 || e < direct))
        direct = e;
    }
    return direct;
  }

  bool dijkstra_path() {
    const i128 inf = (i128(1) << 120);
    std::fill(ws_.dijkstra_dist_.begin(),
              ws_.dijkstra_dist_.begin() + node_count_, inf);
    std::fill(ws_.parent_.begin(), ws_.parent_.begin() + node_count_, -2);
    std::fill(ws_.heap_position_.begin(),
              ws_.heap_position_.begin() + node_count_, -1);
    std::fill(ws_.in_queue_.begin(), ws_.in_queue_.begin() + node_count_, 0);
    heap_size_ = 0;
    ws_.dijkstra_dist_[source_aux_] = 0;
    ws_.parent_[source_aux_] = -1;
    heap_push(source_aux_);
    bool negative_reduced = false;

    auto relax = [&](int from, int to) {
      const i128 reduced = arc_cost(from, to) + ws_.potential_[from] -
                           ws_.potential_[to];
      if (reduced < 0) negative_reduced = true;
      const i128 candidate = ws_.dijkstra_dist_[from] + reduced;
      if (candidate < ws_.dijkstra_dist_[to]) {
        ws_.dijkstra_dist_[to] = candidate;
        ws_.parent_[to] = from;
        heap_push_or_decrease(to);
      }
    };

    while (heap_size_ > 0) {
      const int u = heap_pop_min();
      if (u == sink_aux_) continue;
      if (u == source_aux_) {
        for (int i = 0; i < source_count_local_; ++i)
          relax(source_aux_, ws_.source_list_[i]);
        continue;
      }
      if (u < m_) {
        if (ws_.is_sink_[u]) relax(u, sink_aux_);
        if (ws_.on_[u]) {
          const int color = input_->edges[u].color;
          if (input_->quota[color] > 0 &&
              static_cast<i64>(ws_.color_count_[color]) == input_->quota[color])
            relax(u, m_ + color);
        } else {
          relax_graphic_path(u, relax);
        }
      } else if (u >= m_ && u < source_aux_) {
        const int color = u - m_;
        for (int f = ws_.color_head_[color]; f != -1; f = ws_.next_out_[f])
          relax(u, f);
      }
    }

    if (negative_reduced || ws_.dijkstra_dist_[sink_aux_] == inf ||
        ws_.parent_[sink_aux_] == -2)
      return false;
    for (int v = 0; v < node_count_; ++v)
      if (ws_.dijkstra_dist_[v] != inf)
        ws_.potential_[v] += ws_.dijkstra_dist_[v];
    return true;
  }

  template <class Relax>
  void relax_graphic_path(int f, Relax& relax) {
    const Edge& edge = input_->edges[f];
    if (edge.u == edge.v) return;
    if (ws_.component_[edge.u] != ws_.component_[edge.v]) return;
    int u = edge.u, v = edge.v;
    while (ws_.depth_[u] > ws_.depth_[v]) {
      const int e = ws_.parent_edge_[u];
      relax(f, e);
      u = ws_.parent_vertex_[u];
    }
    while (ws_.depth_[v] > ws_.depth_[u]) {
      const int e = ws_.parent_edge_[v];
      relax(f, e);
      v = ws_.parent_vertex_[v];
    }
    while (u != v) {
      relax(f, ws_.parent_edge_[u]);
      u = ws_.parent_vertex_[u];
      relax(f, ws_.parent_edge_[v]);
      v = ws_.parent_vertex_[v];
    }
  }

  bool spfa_path() {
    const i128 inf = (i128(1) << 120);
    std::fill(ws_.spfa_dist_.begin(), ws_.spfa_dist_.begin() + node_count_, inf);
    std::fill(ws_.parent_.begin(), ws_.parent_.begin() + node_count_, -2);
    std::fill(ws_.in_queue_.begin(), ws_.in_queue_.begin() + node_count_, 0);
    int queue_head = 0, queue_tail = 0, queue_size = 0;
    auto enqueue = [&](int node) {
      if (ws_.in_queue_[node]) return;
      ws_.in_queue_[node] = 1;
      ws_.queue_nodes_[queue_tail] = node;
      queue_tail = (queue_tail + 1) % node_count_;
      ++queue_size;
    };
    ws_.spfa_dist_[source_aux_] = 0;
    ws_.parent_[source_aux_] = -1;
    enqueue(source_aux_);
    long long relaxations = 0;
    while (queue_size > 0) {
      const int u = ws_.queue_nodes_[queue_head];
      queue_head = (queue_head + 1) % node_count_;
      --queue_size;
      ws_.in_queue_[u] = 0;
      auto relax = [&](int from, int to) {
        const i128 candidate = ws_.spfa_dist_[from] + arc_cost(from, to);
        if (candidate >= ws_.spfa_dist_[to]) return;
        ws_.spfa_dist_[to] = candidate;
        ws_.parent_[to] = from;
        if (++relaxations > 500000000LL) return;
        enqueue(to);
      };
      if (u == source_aux_) {
        for (int i = 0; i < source_count_local_; ++i)
          relax(source_aux_, ws_.source_list_[i]);
      } else if (u == sink_aux_) {
        continue;
      } else if (u < m_) {
        if (ws_.is_sink_[u]) relax(u, sink_aux_);
        if (ws_.on_[u]) {
          const int color = input_->edges[u].color;
          if (input_->quota[color] > 0 &&
              static_cast<i64>(ws_.color_count_[color]) == input_->quota[color])
            relax(u, m_ + color);
        } else {
          relax_graphic_path(u, relax);
        }
      } else {
        const int color = u - m_;
        for (int f = ws_.color_head_[color]; f != -1; f = ws_.next_out_[f])
          relax(u, f);
      }
      if (relaxations > 500000000LL) return false;
    }
    if (ws_.spfa_dist_[sink_aux_] == inf || ws_.parent_[sink_aux_] == -2)
      return false;
    for (int v = 0; v < node_count_; ++v)
      if (ws_.spfa_dist_[v] != inf) ws_.potential_[v] = ws_.spfa_dist_[v];
    return true;
  }

  PathResult reconstruct_path() {
    PathResult result;
    int full_count = 0;
    int cur = sink_aux_;
    while (cur != -1) {
      if (cur < 0 || cur >= node_count_ || full_count >= node_count_) return {};
      if (cur < m_) ws_.path_[result.length++] = cur;
      ++full_count;
      if (cur == source_aux_) break;
      cur = ws_.parent_[cur];
    }
    if (cur != source_aux_ || result.length == 0) return {};
    std::reverse(ws_.path_.begin(), ws_.path_.begin() + result.length);
    for (int i = 0; i < result.length; ++i)
      result.cost += node_length(ws_.path_[i]);
    result.found = true;
    return result;
  }

  void heap_push(int node) {
    ws_.heap_position_[node] = heap_size_;
    ws_.heap_node_[heap_size_++] = node;
    sift_up(heap_size_ - 1);
  }

  void heap_push_or_decrease(int node) {
    if (ws_.heap_position_[node] == -1) {
      heap_push(node);
    } else {
      sift_up(ws_.heap_position_[node]);
    }
  }

  int heap_pop_min() {
    const int root = ws_.heap_node_[0];
    --heap_size_;
    if (heap_size_ > 0) {
      const int last = ws_.heap_node_[heap_size_];
      ws_.heap_node_[0] = last;
      ws_.heap_position_[last] = 0;
      sift_down(0);
    }
    ws_.heap_position_[root] = -1;
    return root;
  }

  bool heap_less(int a, int b) const {
    const i128 da = ws_.dijkstra_dist_[ws_.heap_node_[a]];
    const i128 db = ws_.dijkstra_dist_[ws_.heap_node_[b]];
    if (da != db) return da < db;
    return ws_.heap_node_[a] < ws_.heap_node_[b];
  }

  void sift_up(int index) {
    while (index > 0) {
      const int parent = (index - 1) / 2;
      if (!heap_less(index, parent)) break;
      swap_heap(index, parent);
      index = parent;
    }
  }

  void sift_down(int index) {
    while (true) {
      const int left = index * 2 + 1;
      const int right = left + 1;
      int best = index;
      if (left < heap_size_ && heap_less(left, best)) best = left;
      if (right < heap_size_ && heap_less(right, best)) best = right;
      if (best == index) break;
      swap_heap(index, best);
      index = best;
    }
  }

  void swap_heap(int a, int b) {
    const int node_a = ws_.heap_node_[a];
    const int node_b = ws_.heap_node_[b];
    ws_.heap_node_[a] = node_b;
    ws_.heap_node_[b] = node_a;
    ws_.heap_position_[node_a] = b;
    ws_.heap_position_[node_b] = a;
  }

  SolverWorkspace& ws_;
  const Input* input_ = nullptr;
  Options options_;
  int n_ = 0;
  int m_ = 0;
  int c_ = 0;
  int source_aux_ = 0;
  int sink_aux_ = 0;
  int node_count_ = 0;
  int heap_size_ = 0;
  int source_count_local_ = 0;
  int fallback_count_ = 0;
  int dijkstra_count_ = 0;
};

}  // namespace gsb
