// High-performance directed graph storage for the GSB negative-cycle /
// batch shortest-path module.
//
// The graph is stored as two CSR views (outgoing and incoming).  Every arc
// keeps its original input edge id, which is used to report a fully
// independently verifiable cycle sequence (vertex + edge ids + weights).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace gsb {

using i64 = std::int64_t;
using i128 = __int128_t;
using u128 = __uint128_t;

// One directed arc u -> v with a signed 64-bit weight.
struct Edge {
  int from = 0;
  int to = 0;
  i64 weight = 0;
};

// Immutable CSR graph.  Vertex ids are always in [0, n).  Parallel edges and
// self loops are represented faithfully.
class Graph {
 public:
  Graph() = default;

  // Validates ids and builds the CSR views.  Returns false and fills `error`
  // (when non-null) on malformed input.  On success the returned graph is
  // usable; `edges` may be moved from.
  static bool Create(int vertex_count, std::vector<Edge> edges, Graph& out,
                     std::string* error = nullptr);

  int n() const noexcept { return vertex_count_; }
  int m() const noexcept { return static_cast<int>(edges_.size()); }
  bool empty() const noexcept { return vertex_count_ == 0; }

  const std::vector<Edge>& edges() const noexcept { return edges_; }
  const Edge& edge(int id) const noexcept { return edges_[id]; }

  // Outgoing CSR: arc slot indices in [out_offset_[v], out_offset_[v + 1]).
  const std::vector<int>& out_offset() const noexcept { return out_offset_; }
  const std::vector<int>& out_to() const noexcept { return out_to_; }
  const std::vector<i64>& out_weight() const noexcept { return out_weight_; }
  const std::vector<int>& out_edge_id() const noexcept { return out_edge_id_; }

  // Incoming CSR (used by SCC / basin traversals).
  const std::vector<int>& in_offset() const noexcept { return in_offset_; }
  const std::vector<int>& in_from() const noexcept { return in_from_; }
  const std::vector<int>& in_edge_id() const noexcept { return in_edge_id_; }

  bool valid_vertex(int v) const noexcept {
    return v >= 0 && v < vertex_count_;
  }

 private:
  int vertex_count_ = 0;
  std::vector<Edge> edges_;
  std::vector<int> out_offset_;
  std::vector<int> out_to_;
  std::vector<i64> out_weight_;
  std::vector<int> out_edge_id_;
  std::vector<int> in_offset_;
  std::vector<int> in_from_;
  std::vector<int> in_edge_id_;
};

// Checked addition of two signed 64-bit values with an __int128 intermediate.
// Returns false when the exact sum is outside the int64 range.
inline bool checked_add_i64(i64 a, i64 b, i64& result) noexcept {
  const i128 exact = static_cast<i128>(a) + static_cast<i128>(b);
  if (exact < static_cast<i128>(INT64_MIN) ||
      exact > static_cast<i128>(INT64_MAX)) {
    return false;
  }
  result = static_cast<i64>(exact);
  return true;
}

}  // namespace gsb
