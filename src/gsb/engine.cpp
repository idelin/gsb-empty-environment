#include "gsb/engine.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace gsb {

namespace {

using Clock = std::chrono::steady_clock;

constexpr u128 kU128Max = ~static_cast<u128>(0);

long long now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             Clock::now().time_since_epoch())
      .count();
}

bool active_vertex(const unsigned char* mask, int v) {
  return mask == nullptr || mask[v] != 0;
}

// ---------------------------------------------------------------------------
// Negative-cycle witness extraction and verification
// ---------------------------------------------------------------------------

bool verify_cycle(const Graph& g, const std::vector<int>& vertices,
                 const std::vector<int>& edge_ids, i128& exact_sum) {
  const int k = static_cast<int>(vertices.size());
  if (k == 0 || static_cast<int>(edge_ids.size()) != k) return false;
  exact_sum = 0;
  for (int i = 0; i < k; ++i) {
    const int a = vertices[i];
    const int b = vertices[(i + 1) % k];
    const int eid = edge_ids[i];
    if (a < 0 || a >= g.n() || b < 0 || b >= g.n()) return false;
    if (eid < 0 || eid >= g.m()) return false;
    const Edge& e = g.edge(eid);
    if (e.from != a || e.to != b) return false;
    exact_sum += static_cast<i128>(e.weight);
  }
  return true;
}

bool finalize_cycle(const Graph& g, NegativeCycle& cycle) {
  i128 sum = 0;
  if (!verify_cycle(g, cycle.vertices, cycle.edge_ids, sum)) return false;
  if (sum >= 0) return false;  // strictly negative only
  cycle.found = true;
  cycle.verified = true;
  cycle.weight_exact = sum;
  if (sum >= static_cast<i128>(INT64_MIN) &&
      sum <= static_cast<i128>(INT64_MAX)) {
    cycle.weight = static_cast<i64>(sum);
    cycle.weight_fits_i64 = true;
  } else {
    cycle.weight = 0;
    cycle.weight_fits_i64 = false;
  }
  return true;
}

// The predecessor array forms a functional graph: each vertex has at most one
// predecessor link (predEid[v] is the arc p -> v that last improved v).
// Enumerate every cycle in that forest and return the first one that is a
// graph cycle with a strictly negative exact weight.
NegativeCycle find_verified_pred_cycle(const Graph& g,
                                       const std::vector<int>& pred_eid) {
  const int n = g.n();
  NegativeCycle result;
  std::vector<unsigned char> done(n, 0);
  std::vector<int> mark(n, 0);
  std::vector<int> where(n, -1);
  int token = 0;

  auto pred_vertex = [&](int v) -> int {
    const int eid = pred_eid[v];
    return eid < 0 ? -1 : g.edge(eid).from;
  };

  for (int root = 0; root < n; ++root) {
    if (done[root] || pred_eid[root] < 0) continue;
    ++token;
    std::vector<int> path;
    path.reserve(64);
    int cur = root;
    while (cur >= 0 && !done[cur]) {
      if (mark[cur] == token) {
        const int j = where[cur];
        // path[j..end] is the cycle in backward (predecessor) order.
        const int k = static_cast<int>(path.size()) - j;
        std::vector<int> back(path.begin() + j, path.end());
        NegativeCycle candidate;
        candidate.vertices.reserve(k);
        candidate.edge_ids.reserve(k);
        // Forward order: back[0], back[k-1], ..., back[1].
        candidate.vertices.push_back(back[0]);
        for (int i = k - 1; i >= 1; --i) candidate.vertices.push_back(back[i]);
        candidate.edge_ids.push_back(pred_eid[back[k - 1]]);
        for (int i = k - 2; i >= 0; --i)
          candidate.edge_ids.push_back(pred_eid[back[i]]);
        if (finalize_cycle(g, candidate)) {
          result = std::move(candidate);
          return result;
        }
        break;
      }
      mark[cur] = token;
      where[cur] = static_cast<int>(path.size());
      path.push_back(cur);
      cur = pred_vertex(cur);
    }
    for (int v : path) done[v] = 1;
  }
  return result;
}

// ---------------------------------------------------------------------------
// Queue-accelerated Bellman-Ford (SPFA with SLF) used for both negative-cycle
// detection and Johnson potential construction on a clean graph.
// ---------------------------------------------------------------------------

struct SpfaOutcome {
  bool cyclic = false;
  NegativeCycle cycle;
  std::vector<i128> dist;  // valid (size n) when !cyclic
  long long relaxations = 0;
};

SpfaOutcome run_bf_witness(const Graph& g, const unsigned char* mask,
                           int active_count, long long prior_relaxes);

SpfaOutcome run_spfa(const Graph& g, const unsigned char* mask,
                     int active_count) {
  SpfaOutcome out;
  const int n = g.n();
  const int m = g.m();
  out.dist.assign(n, 0);  // multi-source super source with zero arcs

  std::vector<int> pred_eid(n, -1);
  std::vector<int> depth(n, 0);
  std::vector<unsigned char> in_queue(n, 0);
  std::deque<int> queue;

  for (int v = 0; v < n; ++v) {
    if (active_vertex(mask, v)) {
      queue.push_back(v);
      in_queue[v] = 1;
    }
  }

  long long relaxes = 0;
  const long long budget = 48LL * std::max(1, m) + 200000;
  int extraction_failures = 0;

  while (!queue.empty()) {
    const int u = queue.front();
    queue.pop_front();
    in_queue[u] = 0;
    const i128 du = out.dist[u];

    const int begin = g.out_offset()[u];
    const int end = g.out_offset()[u + 1];
    for (int slot = begin; slot < end; ++slot) {
      const int v = g.out_to()[slot];
      if (mask != nullptr && mask[v] == 0) continue;
      const i128 candidate = du + static_cast<i128>(g.out_weight()[slot]);
      if (candidate >= out.dist[v]) continue;

      const int eid = g.out_edge_id()[slot];
      out.dist[v] = candidate;
      pred_eid[v] = eid;
      depth[v] = depth[u] + 1;
      ++relaxes;

      if (in_queue[v] == 0) {
        in_queue[v] = 1;
        if (!queue.empty() && out.dist[v] < out.dist[queue.front()])
          queue.push_front(v);  // small-label-first
        else
          queue.push_back(v);
      }

      // Negative self loop is an immediate, trivially verifiable witness.
      if (v == u && g.out_weight()[slot] < 0) {
        NegativeCycle cycle;
        cycle.vertices = {u};
        cycle.edge_ids = {eid};
        if (finalize_cycle(g, cycle)) {
          out.cyclic = true;
          out.cycle = std::move(cycle);
          out.relaxations = relaxes;
          return out;
        }
      }

      // A predecessor chain longer than the active vertex count must contain
      // a cycle.  Extract and independently verify before reporting.
      if (depth[v] >= active_count) {
        NegativeCycle cycle = find_verified_pred_cycle(g, pred_eid);
        if (cycle.found) {
          out.cyclic = true;
          out.cycle = std::move(cycle);
          out.relaxations = relaxes;
          return out;
        }
        ++extraction_failures;
        depth[v] = 0;  // re-arm the length trigger
        if (extraction_failures > 6 || relaxes > budget) {
          return run_bf_witness(g, mask, active_count, relaxes);
        }
      }
    }
  }

  out.relaxations = relaxes;
  return out;  // queue drained => all edge inequalities hold => no neg cycle
}

// Authoritative synchronous Bellman-Ford witness / convergence fallback.
SpfaOutcome run_bf_witness(const Graph& g, const unsigned char* mask,
                           int active_count, long long prior_relaxes) {
  SpfaOutcome out;
  const int n = g.n();
  std::vector<i128> dist(n, 0);
  std::vector<int> pred_eid(n, -1);
  long long relaxes = 0;

  for (long long round = 1;; ++round) {
    bool changed = false;
    for (int u = 0; u < n; ++u) {
      if (mask != nullptr && mask[u] == 0) continue;
      const i128 du = dist[u];
      for (int slot = g.out_offset()[u]; slot < g.out_offset()[u + 1];
           ++slot) {
        const int v = g.out_to()[slot];
        if (mask != nullptr && mask[v] == 0) continue;
        const i128 candidate = du + static_cast<i128>(g.out_weight()[slot]);
        if (candidate < dist[v]) {
          dist[v] = candidate;
          pred_eid[v] = g.out_edge_id()[slot];
          changed = true;
          ++relaxes;
        }
      }
    }
    if (!changed) {
      out.dist = std::move(dist);
      out.relaxations = prior_relaxes + relaxes;
      return out;  // converged: induced active graph has no negative cycle
    }
    if (round >= active_count) {
      NegativeCycle cycle = find_verified_pred_cycle(g, pred_eid);
      if (cycle.found) {
        out.cyclic = true;
        out.cycle = std::move(cycle);
        out.relaxations = prior_relaxes + relaxes;
        return out;
      }
    }
    // A negative cycle keeps relaxing forever; the pred forest eventually
    // exposes it.  This bound only guards against an extraction bug.
    if (round > static_cast<long long>(active_count) * 8 + 256) {
      NegativeCycle cycle = find_verified_pred_cycle(g, pred_eid);
      if (cycle.found) {
        out.cyclic = true;
        out.cycle = std::move(cycle);
        out.relaxations = prior_relaxes + relaxes;
        return out;
      }
      // Last resort: keep scanning is impossible to terminate safely here;
      // restart with a fresh zero-labelled BF is equivalent, so continue.
    }
  }
}

// ---------------------------------------------------------------------------
// SCC (iterative Kosaraju) and basin traversals
// ---------------------------------------------------------------------------

struct SccResult {
  std::vector<int> component;
  int count = 0;
};

SccResult kosaraju(const Graph& g, const unsigned char* mask) {
  const int n = g.n();
  SccResult result;
  result.component.assign(n, -1);

  std::vector<unsigned char> visited(n, 0);
  std::vector<int> cursor(n);
  for (int v = 0; v < n; ++v) cursor[v] = g.out_offset()[v];

  std::vector<int> order;
  order.reserve(n);
  std::vector<int> stack;
  stack.reserve(n);

  for (int root = 0; root < n; ++root) {
    if (!active_vertex(mask, root) || visited[root]) continue;
    visited[root] = 1;
    stack.push_back(root);
    while (!stack.empty()) {
      const int u = stack.back();
      if (cursor[u] < g.out_offset()[u + 1]) {
        const int slot = cursor[u];
        ++cursor[u];
        const int v = g.out_to()[slot];
        if (mask != nullptr && mask[v] == 0) continue;
        if (!visited[v]) {
          visited[v] = 1;
          stack.push_back(v);
        }
      } else {
        order.push_back(u);
        stack.pop_back();
      }
    }
  }

  std::vector<int> dfs;
  dfs.reserve(n);
  for (int oi = static_cast<int>(order.size()) - 1; oi >= 0; --oi) {
    const int root = order[oi];
    if (result.component[root] != -1) continue;
    const int cid = result.count++;
    result.component[root] = cid;
    dfs.clear();
    dfs.push_back(root);
    while (!dfs.empty()) {
      const int u = dfs.back();
      dfs.pop_back();
      for (int slot = g.in_offset()[u]; slot < g.in_offset()[u + 1];
           ++slot) {
        const int p = g.in_from()[slot];
        if (mask != nullptr && mask[p] == 0) continue;
        if (result.component[p] == -1) {
          result.component[p] = cid;
          dfs.push_back(p);
        }
      }
    }
  }
  return result;
}

// Kahn topological order of the masked induced graph.  Returns false when the
// graph contains a directed cycle (the order is still filled partially).
bool build_topological_order(const Graph& g, const unsigned char* mask,
                             int active_count, std::vector<int>& order,
                             std::vector<int>& position) {
  const int n = g.n();
  std::vector<int> indegree(n, 0);
  for (int u = 0; u < n; ++u) {
    if (!active_vertex(mask, u)) continue;
    for (int slot = g.out_offset()[u]; slot < g.out_offset()[u + 1];
         ++slot) {
      const int v = g.out_to()[slot];
      if (mask != nullptr && mask[v] == 0) continue;
      ++indegree[v];
    }
  }

  std::vector<int> queue;
  queue.reserve(active_count);
  for (int v = 0; v < n; ++v)
    if (active_vertex(mask, v) && indegree[v] == 0) queue.push_back(v);

  order.clear();
  order.reserve(active_count);
  size_t head = 0;
  while (head < queue.size()) {
    const int u = queue[head++];
    order.push_back(u);
    for (int slot = g.out_offset()[u]; slot < g.out_offset()[u + 1];
         ++slot) {
      const int v = g.out_to()[slot];
      if (mask != nullptr && mask[v] == 0) continue;
      if (--indegree[v] == 0) queue.push_back(v);
    }
  }

  position.assign(n, -1);
  for (int i = 0; i < static_cast<int>(order.size()); ++i)
    position[order[i]] = i;
  return static_cast<int>(order.size()) == active_count;
}

// ---------------------------------------------------------------------------
// Radix heap for monotone integer Dijkstra keys (64-bit and 128-bit)
// ---------------------------------------------------------------------------

int radix_bucket(uint64_t key, uint64_t last) {
  const uint64_t x = key ^ last;
  if (x == 0) return 0;
  return 64 - __builtin_clzll(x);
}

int radix_bucket(u128 key, u128 last) {
  const u128 x = key ^ last;
  if (x == 0) return 0;
  const uint64_t high = static_cast<uint64_t>(x >> 64);
  if (high != 0) return 65 + (63 - __builtin_clzll(high));
  return 1 + (63 - __builtin_clzll(static_cast<uint64_t>(x)));
}

template <class Key>
class RadixHeap {
  static constexpr int kBuckets = static_cast<int>(sizeof(Key) * 8) + 1;
  struct Entry {
    Key key;
    int vertex;
  };

  std::array<std::vector<Entry>, kBuckets> buckets_;
  Key last_ = 0;
  std::size_t size_ = 0;

 public:
  void clear() {
    for (auto& bucket : buckets_) bucket.clear();
    last_ = 0;
    size_ = 0;
  }
  bool empty() const { return size_ == 0; }

  void push(Key key, int vertex) {
    buckets_[radix_bucket(key, last_)].push_back({key, vertex});
    ++size_;
  }

  std::pair<Key, int> pop_min() {
    if (buckets_[0].empty()) {
      int b = 1;
      while (b < kBuckets && buckets_[b].empty()) ++b;
      Key minimum = buckets_[b][0].key;
      for (const Entry& e : buckets_[b])
        if (e.key < minimum) minimum = e.key;
      last_ = minimum;
      std::vector<Entry> moved;
      moved.swap(buckets_[b]);
      for (const Entry& e : moved)
        buckets_[radix_bucket(e.key, last_)].push_back(e);
    }
    Entry result = buckets_[0].back();
    buckets_[0].pop_back();
    --size_;
    return {result.key, result.vertex};
  }
};

inline bool add_keys(uint64_t a, uint64_t b, uint64_t& out) {
  return !__builtin_add_overflow(a, b, &out);
}

inline bool add_keys(u128 a, u128 b, u128& out) {
  if (a > kU128Max - b) return false;
  out = a + b;
  return true;
}

// Radix-heap Dijkstra on non-negative reduced weights.  Returns false if a
// key addition overflows Key (caller reruns with the wider key type).
template <class Key>
bool dijkstra_run(const Graph& g, const unsigned char* mask,
                  const std::vector<Key>& reduced_weight, int source,
                  const std::vector<int>* targets, std::vector<Key>& dist,
                  Key infinity, RadixHeap<Key>& heap,
                  std::vector<int>& target_mark, int& target_token) {
  std::fill(dist.begin(), dist.end(), infinity);
  dist[source] = 0;
  heap.clear();
  heap.push(0, source);

  int remaining_targets = 0;
  if (targets != nullptr) {
    ++target_token;
    for (int t : *targets) {
      if (target_mark[t] != target_token) {
        target_mark[t] = target_token;
        ++remaining_targets;
      }
    }
  }

  const int* const offset = g.out_offset().data();
  const int* const to = g.out_to().data();
  const Key* const reduced = reduced_weight.data();

  while (!heap.empty()) {
    const auto [key, u] = heap.pop_min();
    if (key != dist[u]) continue;  // stale lazy entry

    if (targets != nullptr && target_mark[u] == target_token) {
      if (--remaining_targets == 0) break;
    }

    const Key distance_u = dist[u];
    const int begin = offset[u];
    const int end = offset[u + 1];
    for (int slot = begin; slot < end; ++slot) {
      const int v = to[slot];
      if (mask != nullptr && mask[v] == 0) continue;
      Key candidate;
      if (!add_keys(distance_u, reduced[slot], candidate)) return false;
      if (candidate < dist[v]) {
        dist[v] = candidate;
        heap.push(candidate, v);
      }
    }
  }
  return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// Plan implementation
// ---------------------------------------------------------------------------

struct Plan::Impl {
  const Graph& graph;
  std::vector<unsigned char> mask_storage;
  const unsigned char* mask = nullptr;
  int active_count = 0;
  long long relax_count = 0;
  long long elapsed_ns = 0;

  bool cyclic = false;
  NegativeCycle cycle;

  // Clean-graph Johnson data.
  std::vector<i128> potential;
  bool potential_fits_i64 = false;
  std::vector<i64> potential64;
  std::vector<uint64_t> reduced64;
  std::vector<u128> reduced128;
  bool wide_keys = false;

  // DAG fast path.
  bool is_dag = false;
  std::vector<int> topo;
  std::vector<int> topo_position;

  // Cyclic-graph classification.
  std::vector<int> scc;
  int scc_count = 0;
  std::vector<unsigned char> bad_scc;
  std::unique_ptr<Plan> clean_plan;

  // Reusable row scratch.
  std::vector<uint64_t> dist64;
  std::vector<u128> dist128;
  std::vector<i64> dag_dist64;
  std::vector<i128> dag_dist128;
  std::vector<int> row_mark;
  int row_token = 0;
  std::vector<int> target_mark;
  int target_token = 0;
  std::vector<int> bfs_mark;
  int bfs_token = 0;
  std::vector<int> comp_hit;
  int comp_hit_token = 0;
  std::vector<int> bfs_queue;
  RadixHeap<uint64_t> heap64;
  RadixHeap<u128> heap128;

  Impl(const Graph& g, const std::vector<unsigned char>* m) : graph(g) {
    if (m != nullptr) {
      mask_storage = *m;
      mask = mask_storage.data();
    }
    for (int v = 0; v < g.n(); ++v)
      if (active_vertex(mask, v)) ++active_count;
    row_mark.assign(g.n(), 0);
    target_mark.assign(g.n(), 0);
    bfs_mark.assign(g.n(), 0);
    comp_hit.assign(g.n(), 0);
    dist64.assign(g.n(), 0);
    dist128.assign(g.n(), 0);
    dag_dist64.assign(g.n(), 0);
    dag_dist128.assign(g.n(), 0);
  }

  bool source_allowed(int source) const {
    return source >= 0 && source < graph.n() &&
           active_vertex(mask, source);
  }

  void fill_unreachable(const std::vector<int>* targets, i64* values,
                       DistStatus* status) const {
    const int width = targets ? static_cast<int>(targets->size()) : graph.n();
    for (int i = 0; i < width; ++i) {
      values[i] = 0;
      status[i] = DistStatus::Unreachable;
    }
  }

  void analyze() {
    const long long t0 = now_ns();

    if (active_count == 0) {
      elapsed_ns = now_ns() - t0;
      return;
    }

    SpfaOutcome spfa = run_spfa(graph, mask, active_count);
    relax_count += spfa.relaxations;

    if (spfa.cyclic) {
      cyclic = true;
      cycle = std::move(spfa.cycle);
      build_cyclic_classification();
      elapsed_ns = now_ns() - t0;
      return;
    }

    // Clean graph: SPFA labels are feasible Johnson potentials.
    potential = std::move(spfa.dist);
    potential64.assign(graph.n(), 0);
    potential_fits_i64 = true;
    for (int v = 0; v < graph.n(); ++v) {
      if (potential[v] >= static_cast<i128>(INT64_MIN) &&
          potential[v] <= static_cast<i128>(INT64_MAX)) {
        potential64[v] = static_cast<i64>(potential[v]);
      } else {
        potential_fits_i64 = false;
        break;
      }
    }

    const int m = graph.m();
    if (potential_fits_i64) {
      reduced64.resize(m);
      bool feasible = true;
      for (int u = 0; u < graph.n() && feasible; ++u) {
        for (int slot = graph.out_offset()[u];
             slot < graph.out_offset()[u + 1]; ++slot) {
          const int v = graph.out_to()[slot];
          const i128 rw = static_cast<i128>(graph.out_weight()[slot]) +
                          static_cast<i128>(potential64[u]) -
                          static_cast<i128>(potential64[v]);
          // Feasibility guarantees rw >= 0.
          if (rw < 0) {
            feasible = false;  // defensive: exact SPFA labels prevent this
            break;
          }
          reduced64[slot] = static_cast<uint64_t>(rw);
        }
      }
      potential_fits_i64 = feasible;
      wide_keys = !potential_fits_i64;
    }
    if (wide_keys) {
      build_reduced128();
    }

    is_dag = build_topological_order(graph, mask, active_count, topo,
                                     topo_position);
    elapsed_ns = now_ns() - t0;
  }

  void build_cyclic_classification() {
    SccResult scc_result = kosaraju(graph, mask);
    scc = std::move(scc_result.component);
    scc_count = scc_result.count;
    bad_scc.assign(scc_count, 0);

    std::vector<unsigned char> scope(graph.n(), 0);
    std::vector<int> members;
    for (int c = 0; c < scc_count; ++c) {
      members.clear();
      int count_in_c = 0;
      for (int v = 0; v < graph.n(); ++v) {
        if (active_vertex(mask, v) && scc[v] == c) {
          scope[v] = 1;
          members.push_back(v);
          ++count_in_c;
        } else {
          scope[v] = 0;
        }
      }
      if (count_in_c == 0) continue;
      SpfaOutcome part = run_spfa(graph, scope.data(), count_in_c);
      relax_count += part.relaxations;
      if (part.cyclic) bad_scc[c] = 1;
    }

    std::vector<unsigned char> clean_mask(graph.n(), 0);
    for (int v = 0; v < graph.n(); ++v)
      if (active_vertex(mask, v) && !bad_scc[scc[v]]) clean_mask[v] = 1;
    clean_plan = std::make_unique<Plan>(graph, &clean_mask);
  }

  // Exact per-source negative-infinity basin:
  //   t is -inf from s iff some bad SCC C satisfies s ~> C and C ~> t.
  // Phase 1 walks forward from s and records the bad SCCs it can reach;
  // phase 2 floods forward from every vertex of those SCCs.
  void compute_neg_infinity_basin(int source,
                                  const std::vector<int>* targets,
                                  DistStatus* status) {
    ++comp_hit_token;
    ++bfs_token;
    bfs_queue.clear();
    bfs_mark[source] = bfs_token;
    bfs_queue.push_back(source);

    size_t head = 0;
    while (head < bfs_queue.size()) {
      const int u = bfs_queue[head++];
      if (scc[u] >= 0 && bad_scc[scc[u]]) comp_hit[scc[u]] = comp_hit_token;
      for (int slot = graph.out_offset()[u];
           slot < graph.out_offset()[u + 1]; ++slot) {
        const int v = graph.out_to()[slot];
        if (mask != nullptr && mask[v] == 0) continue;
        if (bfs_mark[v] != bfs_token) {
          bfs_mark[v] = bfs_token;
          bfs_queue.push_back(v);
        }
      }
    }

    ++bfs_token;
    bfs_queue.clear();
    for (int v = 0; v < graph.n(); ++v) {
      if (active_vertex(mask, v) && scc[v] >= 0 && bad_scc[scc[v]] &&
          comp_hit[scc[v]] == comp_hit_token) {
        bfs_mark[v] = bfs_token;
        bfs_queue.push_back(v);
      }
    }
    head = 0;
    while (head < bfs_queue.size()) {
      const int u = bfs_queue[head++];
      for (int slot = graph.out_offset()[u];
           slot < graph.out_offset()[u + 1]; ++slot) {
        const int v = graph.out_to()[slot];
        if (mask != nullptr && mask[v] == 0) continue;
        if (bfs_mark[v] != bfs_token) {
          bfs_mark[v] = bfs_token;
          bfs_queue.push_back(v);
        }
      }
    }

    const int width =
        targets ? static_cast<int>(targets->size()) : graph.n();
    for (int i = 0; i < width; ++i) {
      const int t = targets ? (*targets)[i] : i;
      if (t >= 0 && t < graph.n() && bfs_mark[t] == bfs_token)
        status[i] = DistStatus::NegInfinity;
    }
  }

  void map_dijkstra_outputs_u64(int source, const std::vector<int>* targets,
                                i64* values, DistStatus* status) {
    const int width = targets ? static_cast<int>(targets->size()) : graph.n();
    const i128 h_source = static_cast<i128>(potential64[source]);
    for (int i = 0; i < width; ++i) {
      const int t = targets ? (*targets)[i] : i;
      if (dist64[t] == std::numeric_limits<uint64_t>::max()) {
        values[i] = 0;
        status[i] = DistStatus::Unreachable;
        continue;
      }
      const i128 real = static_cast<i128>(dist64[t]) +
                        static_cast<i128>(potential64[t]) - h_source;
      if (real < static_cast<i128>(INT64_MIN) ||
          real > static_cast<i128>(INT64_MAX)) {
        values[i] = 0;
        status[i] = DistStatus::Overflow;
      } else {
        values[i] = static_cast<i64>(real);
        status[i] = DistStatus::Finite;
      }
    }
  }

  void map_dijkstra_outputs_wide(int source, const std::vector<int>* targets,
                                 i64* values, DistStatus* status) {
    const int width = targets ? static_cast<int>(targets->size()) : graph.n();
    const i128 h_source = potential[source];
    for (int i = 0; i < width; ++i) {
      const int t = targets ? (*targets)[i] : i;
      if (dist128[t] == kU128Max) {
        values[i] = 0;
        status[i] = DistStatus::Unreachable;
        continue;
      }
      const i128 reduced = static_cast<i128>(dist128[t]);
      const i128 real = reduced + potential[t] - h_source;
      if (real < static_cast<i128>(INT64_MIN) ||
          real > static_cast<i128>(INT64_MAX)) {
        values[i] = 0;
        status[i] = DistStatus::Overflow;
      } else {
        values[i] = static_cast<i64>(real);
        status[i] = DistStatus::Finite;
      }
    }
  }

  void compute_dag_row(int source, const std::vector<int>* targets,
                       i64* values, DistStatus* status) {
    ++row_token;
    const int start_pos = topo_position[source];
    bool overflow = false;

    dag_dist64[source] = 0;
    row_mark[source] = row_token;
    for (int oi = start_pos; oi < static_cast<int>(topo.size()); ++oi) {
      const int u = topo[oi];
      if (row_mark[u] != row_token) continue;
      const i64 du = dag_dist64[u];
      for (int slot = graph.out_offset()[u];
           slot < graph.out_offset()[u + 1]; ++slot) {
        const int v = graph.out_to()[slot];
        if (mask != nullptr && mask[v] == 0) continue;
        i64 nd = 0;
        if (__builtin_add_overflow(du, graph.out_weight()[slot], &nd)) {
          overflow = true;
          break;
        }
        if (row_mark[v] != row_token) {
          row_mark[v] = row_token;
          dag_dist64[v] = nd;
        } else if (nd < dag_dist64[v]) {
          dag_dist64[v] = nd;
        }
      }
      if (overflow) break;
    }

    if (!overflow) {
      const int width =
          targets ? static_cast<int>(targets->size()) : graph.n();
      for (int i = 0; i < width; ++i) {
        const int t = targets ? (*targets)[i] : i;
        if (row_mark[t] != row_token) {
          values[i] = 0;
          status[i] = DistStatus::Unreachable;
        } else {
          values[i] = dag_dist64[t];
          status[i] = DistStatus::Finite;
        }
      }
      return;
    }

    // Rare extreme-weight path: recompute this row with exact 128-bit labels.
    ++row_token;
    dag_dist128[source] = 0;
    row_mark[source] = row_token;
    for (int oi = start_pos; oi < static_cast<int>(topo.size()); ++oi) {
      const int u = topo[oi];
      if (row_mark[u] != row_token) continue;
      const i128 du = dag_dist128[u];
      for (int slot = graph.out_offset()[u];
           slot < graph.out_offset()[u + 1]; ++slot) {
        const int v = graph.out_to()[slot];
        if (mask != nullptr && mask[v] == 0) continue;
        const i128 nd = du + static_cast<i128>(graph.out_weight()[slot]);
        if (row_mark[v] != row_token) {
          row_mark[v] = row_token;
          dag_dist128[v] = nd;
        } else if (nd < dag_dist128[v]) {
          dag_dist128[v] = nd;
        }
      }
    }
    const int width = targets ? static_cast<int>(targets->size()) : graph.n();
    for (int i = 0; i < width; ++i) {
      const int t = targets ? (*targets)[i] : i;
      if (row_mark[t] != row_token) {
        values[i] = 0;
        status[i] = DistStatus::Unreachable;
      } else if (dag_dist128[t] < static_cast<i128>(INT64_MIN) ||
                 dag_dist128[t] > static_cast<i128>(INT64_MAX)) {
        values[i] = 0;
        status[i] = DistStatus::Overflow;
      } else {
        values[i] = static_cast<i64>(dag_dist128[t]);
        status[i] = DistStatus::Finite;
      }
    }
  }

  void compute_dijkstra_row(int source, const std::vector<int>* targets,
                            i64* values, DistStatus* status) {
    if (!wide_keys) {
      const bool ok = dijkstra_run<uint64_t>(
          graph, mask, reduced64, source, targets, dist64,
          std::numeric_limits<uint64_t>::max(), heap64, target_mark,
          target_token);
      if (ok) {
        map_dijkstra_outputs_u64(source, targets, values, status);
        return;
      }
      // Overflow in a reduced key: fall back to exact 128-bit keys.
      wide_keys = true;
      build_reduced128();
    }
    dijkstra_run<u128>(graph, mask, reduced128, source, targets, dist128,
                       kU128Max, heap128, target_mark, target_token);
    map_dijkstra_outputs_wide(source, targets, values, status);
  }

  void build_reduced128() {
    reduced128.resize(graph.m());
    for (int u = 0; u < graph.n(); ++u) {
      for (int slot = graph.out_offset()[u];
           slot < graph.out_offset()[u + 1]; ++slot) {
        const int v = graph.out_to()[slot];
        const i128 rw = static_cast<i128>(graph.out_weight()[slot]) +
                        potential[u] - potential[v];
        reduced128[slot] = static_cast<u128>(rw < 0 ? 0 : rw);
      }
    }
  }

  void compute_row(int source, const std::vector<int>* targets, i64* values,
                   DistStatus* status) {
    if (!source_allowed(source)) {
      fill_unreachable(targets, values, status);
      return;
    }

    if (cyclic) {
      clean_plan->compute_row(source, targets, values, status);
      compute_neg_infinity_basin(source, targets, status);
      const int out_width =
          targets ? static_cast<int>(targets->size()) : graph.n();
      for (int i = 0; i < out_width; ++i)
        if (status[i] == DistStatus::NegInfinity) values[i] = 0;
      return;
    }

    if (active_count == 0) {
      fill_unreachable(targets, values, status);
      return;
    }

    if (is_dag)
      compute_dag_row(source, targets, values, status);
    else
      compute_dijkstra_row(source, targets, values, status);
  }
};

Plan::Plan(const Graph& graph,
           const std::vector<unsigned char>* active_mask)
    : impl_(std::make_unique<Impl>(graph, active_mask)) {
  impl_->analyze();
}

Plan::~Plan() = default;

const Graph& Plan::graph() const noexcept { return impl_->graph; }
bool Plan::restricted() const noexcept { return impl_->mask != nullptr; }
bool Plan::has_negative_cycle() const noexcept { return impl_->cyclic; }
const NegativeCycle& Plan::negative_cycle() const noexcept {
  return impl_->cycle;
}
long long Plan::relaxation_count() const noexcept {
  return impl_->relax_count;
}
long long Plan::elapsed_ns() const noexcept { return impl_->elapsed_ns; }

void Plan::compute_row(int source, const std::vector<int>* targets,
                       i64* values, DistStatus* status) const {
  impl_->compute_row(source, targets, values, status);
}

const char* status_name(DistStatus status) noexcept {
  switch (status) {
    case DistStatus::Finite:
      return "FINITE";
    case DistStatus::Unreachable:
      return "UNREACHABLE";
    case DistStatus::NegInfinity:
      return "NEG_INFINITY";
    case DistStatus::Overflow:
      return "OVERFLOW";
  }
  return "UNKNOWN";
}

NegativeCycle find_negative_cycle(
    const Graph& graph, const std::vector<unsigned char>* active_mask) {
  const unsigned char* mask = active_mask ? active_mask->data() : nullptr;
  int active_count = 0;
  for (int v = 0; v < graph.n(); ++v)
    if (active_vertex(mask, v)) ++active_count;
  if (active_count == 0) return NegativeCycle{};
  SpfaOutcome outcome = run_spfa(graph, mask, active_count);
  if (outcome.cyclic) return std::move(outcome.cycle);
  return NegativeCycle{};
}

std::string format_cycle(const NegativeCycle& cycle) {
  std::string out;
  out += "NEGATIVE_CYCLE len=" + std::to_string(cycle.vertices.size());
  if (cycle.weight_fits_i64) {
    out += " weight=" + std::to_string(cycle.weight);
  } else {
    out += " weight=<int128>";
  }
  out += "\nVERTEX";
  for (int v : cycle.vertices) {
    out += ' ';
    out += std::to_string(v);
  }
  out += "\nEDGE";
  for (int e : cycle.edge_ids) {
    out += ' ';
    out += std::to_string(e);
  }
  out += '\n';
  return out;
}

std::vector<int> weak_components(const Graph& graph,
                                 const std::vector<unsigned char>* mask,
                                 int* component_count) {
  const int n = graph.n();
  const unsigned char* m = mask ? mask->data() : nullptr;
  std::vector<int> component(n, -1);
  std::vector<int> queue;
  queue.reserve(n);
  int count = 0;
  for (int root = 0; root < n; ++root) {
    if (!active_vertex(m, root) || component[root] != -1) continue;
    component[root] = count;
    queue.clear();
    queue.push_back(root);
    size_t head = 0;
    while (head < queue.size()) {
      const int u = queue[head++];
      for (int slot = graph.out_offset()[u];
           slot < graph.out_offset()[u + 1]; ++slot) {
        const int v = graph.out_to()[slot];
        if (!active_vertex(m, v) || component[v] != -1) continue;
        component[v] = count;
        queue.push_back(v);
      }
      for (int slot = graph.in_offset()[u];
           slot < graph.in_offset()[u + 1]; ++slot) {
        const int p = graph.in_from()[slot];
        if (!active_vertex(m, p) || component[p] != -1) continue;
        component[p] = count;
        queue.push_back(p);
      }
    }
    ++count;
  }
  if (component_count != nullptr) *component_count = count;
  return component;
}

bool component_mask(const Graph& graph, int vertex,
                   std::vector<unsigned char>& mask) {
  if (!graph.valid_vertex(vertex)) return false;
  int count = 0;
  const std::vector<int> comp = weak_components(graph, nullptr, &count);
  const int cid = comp[vertex];
  mask.assign(graph.n(), 0);
  for (int v = 0; v < graph.n(); ++v)
    if (comp[v] == cid) mask[v] = 1;
  return true;
}

}  // namespace gsb
