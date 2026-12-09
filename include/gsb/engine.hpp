#pragma once

#include "gsb/graph.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace gsb {

// State of a shortest-path query.  The four states are intentionally distinct:
// a finite exact 64-bit distance, no path, a path into a reachable negative
// cycle (distance is -infinity), or an exact intermediate result that does not
// fit in int64 (the library never wraps).
enum class DistStatus : unsigned char {
  Finite = 0,
  Unreachable = 1,
  NegInfinity = 2,
  Overflow = 3,
};

struct Distance {
  i64 value = 0;
  DistStatus status = DistStatus::Unreachable;
};

// A concrete, independently checkable negative directed cycle.
//
// vertices[k] -> vertices[(k+1) % len] is the k-th cycle arc and that arc is
// graph edge edge_ids[k].  The reported sequence is always re-verified against
// the graph before it is returned (endpoints match and the exact weight sum is
// strictly negative).
struct NegativeCycle {
  bool found = false;
  bool verified = false;
  i128 weight_exact = 0;
  i64 weight = 0;
  bool weight_fits_i64 = true;
  std::vector<int> vertices;
  std::vector<int> edge_ids;
};

const char* status_name(DistStatus status) noexcept;
std::string format_cycle(const NegativeCycle& cycle);

// Fast negative-cycle search over the whole graph or an optional active mask.
// Returns a verified witness with found==true, or found==false when the
// analyzed (sub)graph has no strictly negative directed cycle.
NegativeCycle find_negative_cycle(
    const Graph& graph,
    const std::vector<unsigned char>* active_mask = nullptr);

// A compiled analysis plan for one graph and an optional active-vertex mask.
//
// Constructing a Plan performs negative-cycle analysis (and, on a clean graph,
// builds Johnson potentials / a topological order).  `compute_row` then answers
// one source against either all vertices or an explicit target list.  Plans are
// single-threaded; the batch helper streams results through a caller callback so
// that 2000 sources x 150k targets never materializes a giant result matrix.
class Plan {
 public:
  // `active_mask` is optional; when non-null it must point to n bytes, where
  // nonzero marks vertices belonging to the requested sub-component/subgraph.
  explicit Plan(const Graph& graph,
                const std::vector<unsigned char>* active_mask = nullptr);
  ~Plan();

  Plan(const Plan&) = delete;
  Plan& operator=(const Plan&) = delete;

  const Graph& graph() const noexcept;
  bool restricted() const noexcept;
  bool has_negative_cycle() const noexcept;
  const NegativeCycle& negative_cycle() const noexcept;
  long long relaxation_count() const noexcept;
  long long elapsed_ns() const noexcept;

  // Computes one source row.  `values`/`status` must hold at least
  // `targets ? targets->size() : graph.n()` entries.  Output order matches
  // `targets` (or vertex id order when targets is null).
  void compute_row(int source, const std::vector<int>* targets, i64* values,
                   DistStatus* status) const;

  // Streams (source, target, distance) triples in deterministic order.
  template <class Emit>
  void batch(const std::vector<int>& sources,
             const std::vector<int>* targets, Emit&& emit) const {
    const int width =
        targets ? static_cast<int>(targets->size()) : graph().n();
    std::vector<i64> values(width);
    std::vector<DistStatus> status(width);
    for (int source : sources) {
      compute_row(source, targets, values.data(), status.data());
      if (targets != nullptr) {
        for (int i = 0; i < width; ++i) {
          emit(source, (*targets)[i],
               Distance{values[i], status[i]});
        }
      } else {
        for (int target = 0; target < width; ++target) {
          emit(source, target, Distance{values[target], status[target]});
        }
      }
    }
  }

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Owns the graph and creates plans.
class Engine {
 public:
  explicit Engine(Graph graph) : graph_(std::move(graph)) {}

  const Graph& graph() const noexcept { return graph_; }
  std::unique_ptr<Plan> make_plan(
      const std::vector<unsigned char>* active_mask = nullptr) const {
    return std::make_unique<Plan>(graph_, active_mask);
  }

 private:
  Graph graph_;
};

// Weakly-connected component id per vertex (undirected connectivity over the
// directed arcs).  Returns the number of components; ids are dense in [0, count).
std::vector<int> weak_components(const Graph& graph,
                                 const std::vector<unsigned char>* mask = nullptr,
                                 int* component_count = nullptr);

// Builds an active mask containing the weak component that includes `vertex`.
// Returns an empty vector (and false) when `vertex` is out of range or masked
// out.
bool component_mask(const Graph& graph, int vertex,
                    std::vector<unsigned char>& mask);

}  // namespace gsb
