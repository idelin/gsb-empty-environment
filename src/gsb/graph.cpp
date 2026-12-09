#include "gsb/graph.hpp"

#include <algorithm>

namespace gsb {

bool Graph::Create(int vertex_count, std::vector<Edge> edges, Graph& out,
                   std::string* error) {
  if (vertex_count < 0) {
    if (error) *error = "vertex count must be non-negative";
    return false;
  }
  for (int i = 0; i < static_cast<int>(edges.size()); ++i) {
    const Edge& e = edges[i];
    if (e.from < 0 || e.from >= vertex_count || e.to < 0 ||
        e.to >= vertex_count) {
      if (error) {
        *error = "edge " + std::to_string(i) + " has out-of-range endpoint (" +
                 std::to_string(e.from) + " -> " + std::to_string(e.to) +
                 "), vertex count=" + std::to_string(vertex_count);
      }
      return false;
    }
  }

  Graph g;
  g.vertex_count_ = vertex_count;
  g.edges_ = std::move(edges);
  const int n = g.vertex_count_;
  const int m = static_cast<int>(g.edges_.size());

  g.out_offset_.assign(n + 1, 0);
  g.in_offset_.assign(n + 1, 0);
  for (const Edge& e : g.edges_) {
    ++g.out_offset_[e.from + 1];
    ++g.in_offset_[e.to + 1];
  }
  for (int v = 0; v < n; ++v) {
    g.out_offset_[v + 1] += g.out_offset_[v];
    g.in_offset_[v + 1] += g.in_offset_[v];
  }

  g.out_to_.resize(m);
  g.out_weight_.resize(m);
  g.out_edge_id_.resize(m);
  g.in_from_.resize(m);
  g.in_edge_id_.resize(m);

  std::vector<int> out_cursor = g.out_offset_;
  std::vector<int> in_cursor = g.in_offset_;
  for (int eid = 0; eid < m; ++eid) {
    const Edge& e = g.edges_[eid];
    const int op = out_cursor[e.from]++;
    g.out_to_[op] = e.to;
    g.out_weight_[op] = e.weight;
    g.out_edge_id_[op] = eid;

    const int ip = in_cursor[e.to]++;
    g.in_from_[ip] = e.from;
    g.in_edge_id_[ip] = eid;
  }

  out = std::move(g);
  return true;
}

}  // namespace gsb
