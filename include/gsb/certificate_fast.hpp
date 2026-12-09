#pragma once

#include "color_forest.hpp"

#include <deque>
#include <vector>

namespace gsb {

struct FastCertificateBuildResult {
  bool ok = false;
  std::string error;
  std::vector<i128> graph_split;
  std::vector<i128> color_split;
};

inline FastCertificateBuildResult build_strict_certificate_fast(
    const Input& input, std::span<const int> selected,
    bool fixed_cardinality = false) {
  FastCertificateBuildResult out;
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
  std::vector<int> selected_edges;
  selected_edges.reserve(static_cast<int>(selected.size()));
  for (int id : selected) {
    if (id < 0 || id >= m) {
      out.error = "selected id out of range";
      return out;
    }
    is_selected[id] = 1;
    selected_edges.push_back(id);
    ++color_count[input.edges[id].color];
  }

  std::vector<std::vector<std::pair<int, int>>> tree(n);
  for (int e : selected_edges) {
    const Edge& edge = input.edges[e];
    if (edge.u == edge.v) {
      out.error = "self-loop selected";
      return out;
    }
    tree[edge.u].push_back({edge.v, e});
    tree[edge.v].push_back({edge.u, e});
  }

  std::vector<int> parent_vertex(n, -1), parent_edge(n, -1), depth(n, -1),
      component(n, -1), order;
  order.reserve(n);
  std::vector<int> stack;
  stack.reserve(n);
  for (int root = 0; root < n; ++root) {
    if (depth[root] != -1) continue;
    depth[root] = 0;
    component[root] = root;
    stack.push_back(root);
    while (!stack.empty()) {
      int u = stack.back();
      stack.pop_back();
      order.push_back(u);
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

  std::vector<int> subtree_size(n, 1), heavy_child(n, -1);
  for (int i = static_cast<int>(order.size()) - 1; i >= 0; --i) {
    int u = order[i];
    int best_size = 0;
    for (auto [v, edge_id] : tree[u]) {
      if (parent_vertex[v] != u) continue;
      subtree_size[u] += subtree_size[v];
      if (subtree_size[v] > best_size) {
        best_size = subtree_size[v];
        heavy_child[u] = v;
      }
    }
  }

  std::vector<int> head(n, -1), position(n, -1), edge_child(m, -1);
  int position_count = 0;
  std::vector<std::pair<int, int>> chain_stack;
  chain_stack.reserve(n);
  for (int root = 0; root < n; ++root) {
    if (parent_vertex[root] != -1) continue;
    chain_stack.push_back({root, root});
    while (!chain_stack.empty()) {
      auto [chain_root, chain_head] = chain_stack.back();
      chain_stack.pop_back();
      for (int u = chain_root; u != -1; u = heavy_child[u]) {
        head[u] = chain_head;
        position[u] = position_count++;
        for (auto [v, edge_id] : tree[u]) {
          if (parent_vertex[v] == u && v != heavy_child[u])
            chain_stack.push_back({v, v});
        }
      }
    }
  }
  for (int e : selected_edges) {
    const Edge& edge = input.edges[e];
    if (parent_edge[edge.u] == e) edge_child[e] = edge.u;
    else if (parent_edge[edge.v] == e) edge_child[e] = edge.v;
  }

  int segment_base_size = 1;
  while (segment_base_size < std::max(1, n)) segment_base_size <<= 1;
  const int zero_node = m;
  const int global_graph_helper = m + 1;
  const int color_helper_base = m + 2;
  const int cardinality_global_helper = color_helper_base + colors;
  const int segment_base = cardinality_global_helper + 1;
  const int node_count = segment_base + 2 * segment_base_size;

  struct Arc {
    int to;
    i128 cost;
  };
  std::vector<std::vector<Arc>> graph(node_count);
  auto add_arc = [&](int from, int to, i128 cost) {
    graph[from].push_back({to, cost});
  };

  for (int e : selected_edges) {
    const i128 w = static_cast<i128>(input.edges[e].weight);
    if (!fixed_cardinality) {
      add_arc(e, zero_node, 0);
      add_arc(zero_node, e, w);
    }
    add_arc(e, global_graph_helper, 0);
    const int child = edge_child[e];
    if (child >= 0 && position[child] >= 0) {
      const int leaf = segment_base + segment_base_size + position[child];
      add_arc(e, leaf, 0);
    }
  }
  for (int index = segment_base_size - 1; index >= 1; --index) {
    add_arc(segment_base + 2 * index, segment_base + index, 0);
    add_arc(segment_base + 2 * index + 1, segment_base + index, 0);
  }

  auto add_path_constraints = [&](int u, int v, int outside_edge) {
    while (head[u] != head[v]) {
      if (depth[head[u]] < depth[head[v]]) std::swap(u, v);
      int left = position[head[u]] + segment_base_size;
      int right = position[u] + segment_base_size;
      while (left <= right) {
        if (left & 1) {
          add_arc(segment_base + left, outside_edge, 0);
          ++left;
        }
        if (!(right & 1)) {
          add_arc(segment_base + right, outside_edge, 0);
          --right;
        }
        left >>= 1;
        right >>= 1;
      }
      u = parent_vertex[head[u]];
    }
    if (depth[u] > depth[v]) std::swap(u, v);
    int left = position[u] + 1 + segment_base_size;
    int right = position[v] + segment_base_size;
    while (left <= right) {
      if (left & 1) {
        add_arc(segment_base + left, outside_edge, 0);
        ++left;
      }
      if (!(right & 1)) {
        add_arc(segment_base + right, outside_edge, 0);
        --right;
      }
      left >>= 1;
      right >>= 1;
    }
  };

  for (int f = 0; f < m; ++f) {
    if (is_selected[f]) continue;
    const Edge& edge = input.edges[f];
    if (edge.u == edge.v) continue;
    if (component[edge.u] != component[edge.v]) {
      if (!fixed_cardinality) add_arc(zero_node, f, 0);
      add_arc(global_graph_helper, f, 0);
    } else {
      add_path_constraints(edge.u, edge.v, f);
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
    const int color_helper = color_helper_base + c;
    if (static_cast<i64>(k) < quota) {
      if (fixed_cardinality) {
        for (int f : outside_by_color[c])
          add_arc(f, cardinality_global_helper,
                  -static_cast<i128>(input.edges[f].weight));
      } else {
        for (int f : outside_by_color[c])
          add_arc(f, zero_node, -static_cast<i128>(input.edges[f].weight));
      }
    } else {
      for (int f : outside_by_color[c])
        add_arc(f, color_helper, -static_cast<i128>(input.edges[f].weight));
      for (int e : selected_by_color[c])
        add_arc(color_helper, e, static_cast<i128>(input.edges[e].weight));
    }
  }
  if (fixed_cardinality) {
    for (int e : selected_edges)
      add_arc(cardinality_global_helper, e,
              static_cast<i128>(input.edges[e].weight));
  }

  std::vector<i128> distance(node_count, 0);
  std::vector<unsigned char> in_queue(node_count, 1);
  std::deque<int> queue;
  for (int node = 0; node < node_count; ++node) queue.push_back(node);
  long long relaxations = 0;
  while (!queue.empty()) {
    int u = queue.front();
    queue.pop_front();
    in_queue[u] = 0;
    for (const Arc& arc : graph[u]) {
      const i128 candidate = distance[u] + arc.cost;
      if (candidate >= distance[arc.to]) continue;
      distance[arc.to] = candidate;
      if (++relaxations > 500000000LL) {
        out.error = "certificate constraint relaxation limit";
        return out;
      }
      if (!in_queue[arc.to]) {
        in_queue[arc.to] = 1;
        queue.push_back(arc.to);
      }
    }
  }

  const i128 shift = fixed_cardinality ? i128(0) : distance[zero_node];
  out.graph_split.resize(m);
  out.color_split.resize(m);
  for (int e = 0; e < m; ++e) {
    out.graph_split[e] = distance[e] - shift;
    out.color_split[e] = static_cast<i128>(input.edges[e].weight) - out.graph_split[e];
  }
  out.ok = true;
  return out;
}

}  // namespace gsb
