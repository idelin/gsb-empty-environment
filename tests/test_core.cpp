// Correctness tests + randomized differential testing against a brute-force
// Bellman-Ford reference for the gsb graph module.
#include "gsb/engine.hpp"
#include "gsb/gsb_c.h"
#include "gsb/graph.hpp"
#include "gsb/io.hpp"

#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                          \
  do {                                                                       \
    ++g_checks;                                                             \
    if (!(cond)) {                                                          \
      ++g_failures;                                                         \
      std::cerr << "CHECK failed: " #cond " at " << __FILE__ << ':'         \
                << __LINE__ << '\n';                                         \
    }                                                                       \
  } while (0)

using namespace gsb;

Graph make_graph(int n, std::vector<Edge> edges) {
  Graph g;
  std::string err;
  bool ok = Graph::Create(n, std::move(edges), g, &err);
  if (!ok) {
    std::cerr << "Graph::Create failed: " << err << '\n';
    std::exit(1);
  }
  return g;
}

// Independent cycle checker used by tests (does not trust the engine).
bool independent_verify_cycle(const Graph& g, const NegativeCycle& c,
                             i128& sum) {
  if (!c.found || !c.verified) return false;
  const int k = static_cast<int>(c.vertices.size());
  if (k == 0 || static_cast<int>(c.edge_ids.size()) != k) return false;
  sum = 0;
  for (int i = 0; i < k; ++i) {
    const int a = c.vertices[i];
    const int b = c.vertices[(i + 1) % k];
    const int eid = c.edge_ids[i];
    if (eid < 0 || eid >= g.m()) return false;
    const Edge& e = g.edge(eid);
    if (e.from != a || e.to != b) return false;
    sum += (i128)e.weight;
  }
  return sum < 0;
}

// Brute-force reference: multi-source Bellman-Ford negative-cycle test.
bool reference_has_negative_cycle(const Graph& g) {
  const int n = g.n();
  std::vector<i128> d(n, 0);
  for (int round = 0; round < n; ++round) {
    bool changed = false;
    for (const Edge& e : g.edges()) {
      i128 nd = d[e.from] + (i128)e.weight;
      if (nd < d[e.to]) {
        d[e.to] = nd;
        changed = true;
      }
    }
    if (!changed) return false;
  }
  return true;  // changed on the n-th pass
}

// Reference shortest distances from one source on a graph without negative
// cycles (i128 exact). Returns status per vertex.
void reference_clean_row(const Graph& g, int source,
                         std::vector<i128>& dist,
                         std::vector<unsigned char>& reachable) {
  const int n = g.n();
  dist.assign(n, 0);
  reachable.assign(n, 0);
  dist[source] = 0;
  reachable[source] = 1;
  for (int round = 0; round < n - 1; ++round) {
    bool changed = false;
    for (const Edge& e : g.edges()) {
      if (!reachable[e.from]) continue;
      i128 nd = dist[e.from] + (i128)e.weight;
      if (!reachable[e.to] || nd < dist[e.to]) {
        reachable[e.to] = 1;
        dist[e.to] = nd;
        changed = true;
      }
    }
    if (!changed) break;
  }
}

// Reference classification for graphs that may contain negative cycles.
// For each target: Finite value, Unreachable, or NegInfinity.
struct RefRow {
  std::vector<DistStatus> status;
  std::vector<i64> value;
};

RefRow reference_row_with_cycles(const Graph& g, int source) {
  const int n = g.n();
  std::vector<i128> d(n, 0);
  std::vector<unsigned char> reach(n, 0);
  reach[source] = 1;
  d[source] = 0;
  for (int round = 0; round < n; ++round) {
    for (const Edge& e : g.edges()) {
      if (!reach[e.from]) continue;
      i128 nd = d[e.from] + (i128)e.weight;
      if (!reach[e.to] || nd < d[e.to]) {
        reach[e.to] = 1;
        d[e.to] = nd;
      }
    }
  }
  // Nodes still improvable after n passes are downstream of a negative cycle
  // reachable from the source.  Propagate the -inf basin forward.
  std::vector<unsigned char> neg(n, 0);
  for (int pass = 0; pass < n; ++pass) {
    bool changed = false;
    for (const Edge& e : g.edges()) {
      if (!reach[e.from]) continue;
      i128 nd = d[e.from] + (i128)e.weight;
      if (nd < d[e.to]) {
        d[e.to] = nd;
        neg[e.to] = 1;
        changed = true;
      }
    }
    if (!changed) break;
  }
  std::vector<int> queue;
  for (int v = 0; v < n; ++v)
    if (neg[v]) queue.push_back(v);
  for (size_t head = 0; head < queue.size(); ++head) {
    int u = queue[head];
    for (const Edge& e : g.edges()) {
      if (e.from != u) continue;
      if (!neg[e.to]) {
        neg[e.to] = 1;
        queue.push_back(e.to);
      }
    }
  }
  RefRow row;
  row.status.assign(n, DistStatus::Unreachable);
  row.value.assign(n, 0);
  for (int t = 0; t < n; ++t) {
    if (neg[t]) {
      row.status[t] = DistStatus::NegInfinity;
    } else if (reach[t]) {
      row.status[t] = DistStatus::Finite;
      CHECK(d[t] >= static_cast<i128>(INT64_MIN) &&
            d[t] <= static_cast<i128>(INT64_MAX));
      row.value[t] = static_cast<i64>(d[t]);
    }
  }
  return row;
}

void test_basic_cases() {
  // Empty graph.
  {
    Graph g = make_graph(0, {});
    Plan plan(g);
    CHECK(!plan.has_negative_cycle());
    std::vector<Distance> out;
    plan.batch({0}, nullptr, [&](int, int, Distance d) { out.push_back(d); });
    CHECK(out.empty());
  }
  // Single isolated vertex.
  {
    Graph g = make_graph(1, {});
    Plan plan(g);
    CHECK(!plan.has_negative_cycle());
    std::vector<Distance> row;
    plan.batch({0}, nullptr,
               [&](int, int t, Distance d) { row.push_back(d); });
    CHECK(row.size() == 1);
    CHECK(row[0].status == DistStatus::Finite);
    CHECK(row[0].value == 0);
  }
  // Negative self loop is an immediate witness.
  {
    Graph g = make_graph(1, {{0, 0, -7}});
    NegativeCycle c = find_negative_cycle(g);
    i128 sum = 0;
    CHECK(independent_verify_cycle(g, c, sum));
    CHECK(c.vertices == std::vector<int>{0});
    CHECK(c.edge_ids == std::vector<int>{0});
    CHECK(c.weight == -7);
    Plan plan(g);
    CHECK(plan.has_negative_cycle());
    std::vector<Distance> row;
    plan.batch({0}, nullptr, [&](int, int, Distance d) { row.push_back(d); });
    CHECK(row[0].status == DistStatus::NegInfinity);
  }
  // Zero self loop is not strictly negative.
  {
    Graph g = make_graph(1, {{0, 0, 0}});
    CHECK(!find_negative_cycle(g).found);
    Plan plan(g);
    CHECK(!plan.has_negative_cycle());
    std::vector<Distance> row;
    plan.batch({0}, nullptr, [&](int, int, Distance d) { row.push_back(d); });
    CHECK(row[0].status == DistStatus::Finite);
    CHECK(row[0].value == 0);
  }
  // Positive self loop.
  {
    Graph g = make_graph(1, {{0, 0, 5}});
    CHECK(!find_negative_cycle(g).found);
  }
  // Classic negative triangle with parallel edges.
  {
    Graph g = make_graph(3,
                         {{0, 1, 1}, {1, 2, 1}, {2, 0, -4},
                          {0, 1, 100}, {1, 2, -10}});
    NegativeCycle c = find_negative_cycle(g);
    i128 sum = 0;
    CHECK(independent_verify_cycle(g, c, sum));
    CHECK(sum < 0);
  }
  // Clean DAG with many negative edges: exact distances.
  {
    Graph g = make_graph(4, {{0, 1, -5}, {0, 2, 10}, {1, 2, -3},
                             {1, 3, 2}, {2, 3, -1}, {0, 3, 100}});
    CHECK(!find_negative_cycle(g).found);
    Plan plan(g);
    CHECK(!plan.has_negative_cycle());
    std::vector<Distance> row;
    plan.batch({0}, nullptr, [&](int, int, Distance d) { row.push_back(d); });
    CHECK(row[0].value == 0 && row[0].status == DistStatus::Finite);
    CHECK(row[1].value == -5);
    CHECK(row[2].value == -8);  // 0->1->2 = -8 beats 10
    CHECK(row[3].value == -9);  // 0->1->2->3 = -9
  }
  // Disconnected: clean main component + isolated negative component.
  {
    Graph g = make_graph(6, {{0, 1, 1}, {1, 2, 1}, {2, 0, 0},
                              {3, 4, 2}, {4, 5, 3}, {5, 3, -10}});
    NegativeCycle c = find_negative_cycle(g);
    i128 sum = 0;
    CHECK(independent_verify_cycle(g, c, sum));
    // The reported cycle must live entirely in one component and be real.
    for (int v : c.vertices) CHECK(v >= 3);

    // Query the clean main component through a component mask.
    std::vector<unsigned char> mask(6, 0);
    mask[0] = mask[1] = mask[2] = 1;
    Plan clean(g, &mask);
    CHECK(!clean.has_negative_cycle());
    std::vector<Distance> row;
    clean.batch({0}, nullptr,
                [&](int, int t, Distance d) {
                  if (t < 3) row.push_back(d);
                });
    CHECK(row.size() == 3);
    CHECK(row[0].value == 0);
    CHECK(row[1].value == 1);
    CHECK(row[2].value == 2);  // 0->1->2 = 2; main ring sum is +2
  }
}

void test_mixed_topology_correct() {
  // Main component is a clean potential-consistent cycle with zero rings;
  // an isolated component contains the negative cycle.
  std::vector<Edge> edges;
  // Main: vertices 0..4, zero-weight ring 0->1->2->0 plus negative-ish edges
  // whose weights are exactly p[v]-p[u]+r with potentials
  // p = [0,0,0,-2,-5] and slack r >= 0, so every main cycle sum is >= 0.
  edges.push_back({0, 1, 0});
  edges.push_back({1, 2, 0});
  edges.push_back({2, 0, 0});
  edges.push_back({0, 3, -2});
  edges.push_back({3, 2, 2});  // path 0->3->2 sum 0
  edges.push_back({1, 4, -5});
  edges.push_back({4, 2, 5});  // path 1->4->2 sum 0 vs 1->2 = 0
  edges.push_back({3, 4, -1});  // p4-p3=-3 plus slack 2
  edges.push_back({4, 3, 3});   // p3-p4 = 3
  // Isolated bad component: vertices 5..7.
  edges.push_back({5, 6, 1});
  edges.push_back({6, 7, 1});
  edges.push_back({7, 5, -4});
  Graph g = make_graph(8, edges);

  NegativeCycle c = find_negative_cycle(g);
  i128 sum = 0;
  CHECK(independent_verify_cycle(g, c, sum));
  for (int v : c.vertices) CHECK(v >= 5);

  std::vector<unsigned char> main_mask(8, 0);
  for (int v = 0; v < 5; ++v) main_mask[v] = 1;
  Plan main_plan(g, &main_mask);
  CHECK(!main_plan.has_negative_cycle());
  std::vector<Distance> row;
  main_plan.batch({0}, nullptr, [&](int, int t, Distance d) {
    if (t < 5) row.push_back(d);
  });
  CHECK(row.size() == 5);
  // Distances from 0 in the clean main component.
  CHECK(row[0].status == DistStatus::Finite && row[0].value == 0);
  CHECK(row[1].status == DistStatus::Finite && row[1].value == 0);
  CHECK(row[2].status == DistStatus::Finite && row[2].value == 0);
  CHECK(row[3].status == DistStatus::Finite && row[3].value == -2);
  CHECK(row[4].status == DistStatus::Finite && row[4].value == -5);
  // Vertices outside the mask are not emitted by the masked plan when using
  // all targets? Plan width = n but mask restricts traversal; outputs for
  // masked-out targets are Unreachable.
  std::vector<Distance> all;
  main_plan.batch({0}, nullptr,
                  [&](int, int t, Distance d) { all.push_back(d); });
  CHECK(all.size() == 8);
  CHECK(all[5].status == DistStatus::Unreachable);
  CHECK(all[7].status == DistStatus::Unreachable);

  // Unrestricted plan must classify the bad basin as NegInfinity for sources
  // that can reach it and keep main distances finite.
  Plan full(g);
  CHECK(full.has_negative_cycle());
  std::vector<Distance> from_main;
  full.batch({0}, nullptr,
             [&](int, int t, Distance d) { from_main.push_back(d); });
  CHECK(from_main[0].status == DistStatus::Finite);
  CHECK(from_main[3].value == -2);
  CHECK(from_main[4].value == -5);
  CHECK(from_main[5].status == DistStatus::Unreachable);
  CHECK(from_main[7].status == DistStatus::Unreachable);

  std::vector<Distance> from_bad;
  full.batch({5}, nullptr,
             [&](int, int t, Distance d) { from_bad.push_back(d); });
  CHECK(from_bad[5].status == DistStatus::NegInfinity);
  CHECK(from_bad[6].status == DistStatus::NegInfinity);
  CHECK(from_bad[7].status == DistStatus::NegInfinity);
  CHECK(from_bad[0].status == DistStatus::Unreachable);
}

void test_overflow_safety() {
  // Extreme weights on short paths must not wrap.
  {
    Graph g = make_graph(3,
                         {{0, 1, INT64_MAX}, {1, 2, INT64_MAX},
                          {0, 2, INT64_MIN}});
    Plan plan(g);
    std::vector<Distance> row;
    plan.batch({0}, nullptr, [&](int, int, Distance d) { row.push_back(d); });
    // Direct INT64_MIN edge is the exact shortest to 2.
    CHECK(row[2].status == DistStatus::Finite);
    CHECK(row[2].value == INT64_MIN);
    // 0->1 = INT64_MAX fits.
    CHECK(row[1].status == DistStatus::Finite);
    CHECK(row[1].value == INT64_MAX);
  }
  {
    // Two huge same-sign edges produce a sum outside int64: the module must
    // report Overflow rather than wrap (or a wide exact result path).
    Graph g = make_graph(2, {{0, 1, INT64_MAX}, {1, 0, INT64_MAX}});
    // This 2-cycle has weight 2*(INT64_MAX) > 0, no negative cycle.
    Plan plan(g);
    CHECK(!plan.has_negative_cycle());
    std::vector<Distance> row;
    plan.batch({0}, nullptr, [&](int, int, Distance d) { row.push_back(d); });
    CHECK(row[1].status == DistStatus::Finite && row[1].value == INT64_MAX);
  }
  {
    // Checked add helper.
    i64 out = 0;
    CHECK(!checked_add_i64(INT64_MAX, 1, out));
    CHECK(!checked_add_i64(INT64_MIN, -1, out));
    CHECK(checked_add_i64(INT64_MAX, -1, out) && out == INT64_MAX - 1);
  }
  // Out-of-range endpoints are rejected at construction.
  {
    std::string err;
    Graph bad;
    bool ok = Graph::Create(3, {{0, 4, 0}}, bad, &err);
    CHECK(!ok && !err.empty());
    Graph bad2;
    CHECK(!Graph::Create(3, {{-1, 0, 0}}, bad2, nullptr));
  }
}

// Random differential tests.
void test_random_dag_matches_reference(uint64_t seed, int n, int m) {
  std::mt19937_64 rng(seed);
  std::uniform_int_distribution<int> id(0, n - 1);
  std::uniform_int_distribution<int> weight(-20, 20);
  std::vector<Edge> edges;
  for (int i = 0; i < m; ++i) {
    int u = id(rng);
    int v = id(rng);
    if (u == v) v = (v + 1) % n;
    if (u > v) std::swap(u, v);  // acyclic orientation
    if (u == v) continue;
    edges.push_back({u, v, weight(rng)});
  }
  Graph g = make_graph(n, edges);
  CHECK(!reference_has_negative_cycle(g));
  Plan plan(g);
  CHECK(!plan.has_negative_cycle());

  std::vector<int> sources;
  for (int s = 0; s < std::min(n, 12); ++s) sources.push_back(s);
  for (int source : sources) {
    std::vector<i128> ref_d;
    std::vector<unsigned char> ref_reach;
    reference_clean_row(g, source, ref_d, ref_reach);
    std::vector<Distance> got;
    plan.batch({source}, nullptr,
               [&](int, int, Distance d) { got.push_back(d); });
    CHECK(static_cast<int>(got.size()) == n);
    for (int t = 0; t < n; ++t) {
      if (!ref_reach[t]) {
        CHECK(got[t].status == DistStatus::Unreachable);
      } else {
        CHECK(got[t].status == DistStatus::Finite);
        CHECK((i128)got[t].value == ref_d[t]);
      }
    }
  }
}

// Potential-consistent general graph (may contain zero/positive cycles and
// parallel edges, but no strictly negative cycle).
void test_random_potential_graph(uint64_t seed, int n, int m) {
  std::mt19937_64 rng(seed);
  std::uniform_int_distribution<int> pot_dist(-50, 50);
  std::uniform_int_distribution<int> noise_dist(0, 30);
  std::uniform_int_distribution<int> id(0, n - 1);
  std::vector<i64> pot(n);
  for (i64& p : pot) p = pot_dist(rng);
  std::vector<Edge> edges;
  for (int i = 0; i < m; ++i) {
    int u = id(rng), v = id(rng);
    int noise = noise_dist(rng);
    i64 w = pot[v] - pot[u] + noise;
    edges.push_back({u, v, w});
  }
  // Deliberate zero-weight cycles (noise=0 consistent with potentials).
  for (int c = 0; c < 20; ++c) {
    int a = id(rng), b = id(rng), cc = id(rng);
    edges.push_back({a, b, pot[b] - pot[a]});
    edges.push_back({b, cc, pot[cc] - pot[b]});
    edges.push_back({cc, a, pot[a] - pot[cc]});
  }
  Graph g = make_graph(n, edges);
  CHECK(!reference_has_negative_cycle(g));
  Plan plan(g);
  CHECK(!plan.has_negative_cycle());

  std::vector<int> sources = {0, 1, n / 2, n - 1, 7};
  for (int source : sources) {
    std::vector<i128> ref_d;
    std::vector<unsigned char> ref_reach;
    reference_clean_row(g, source, ref_d, ref_reach);
    std::vector<Distance> got;
    plan.batch({source}, nullptr,
               [&](int, int, Distance d) { got.push_back(d); });
    for (int t = 0; t < n; ++t) {
      if (!ref_reach[t]) {
        CHECK(got[t].status == DistStatus::Unreachable);
      } else {
        CHECK(got[t].status == DistStatus::Finite);
        CHECK((i128)got[t].value == ref_d[t]);
      }
    }
  }
}

void test_random_cyclic_classification(uint64_t seed, int n, int m) {
  std::mt19937_64 rng(seed);
  std::uniform_int_distribution<int> id(0, n - 1);
  std::uniform_int_distribution<int> weight(-15, 15);
  std::vector<Edge> edges;
  for (int i = 0; i < m; ++i)
    edges.push_back({id(rng), id(rng), weight(rng)});
  Graph g = make_graph(n, edges);
  const bool ref_cycle = reference_has_negative_cycle(g);
  NegativeCycle c = find_negative_cycle(g);
  CHECK(c.found == ref_cycle);
  if (c.found) {
    i128 sum = 0;
    CHECK(independent_verify_cycle(g, c, sum));
  }
  Plan plan(g);
  CHECK(plan.has_negative_cycle() == ref_cycle);

  for (int source : {0, 1, n / 2}) {
    RefRow ref = reference_row_with_cycles(g, source);
    std::vector<Distance> got;
    plan.batch({source}, nullptr,
               [&](int, int, Distance d) { got.push_back(d); });
    CHECK(static_cast<int>(got.size()) == n);
    for (int t = 0; t < n; ++t) {
      CHECK(static_cast<int>(got[t].status) ==
            static_cast<int>(ref.status[t]));
      if (ref.status[t] == DistStatus::Finite)
        CHECK(got[t].value == ref.value[t]);
    }
  }
}

void test_target_subset_and_c_abi() {
  Graph g = make_graph(5, {{0, 1, 2}, {1, 2, -1}, {2, 3, 4},
                            {3, 4, -2}, {0, 4, 100}});
  Plan plan(g);
  std::vector<int> targets = {4, 2, 0};
  std::vector<Distance> got;
  plan.batch({0}, &targets,
             [&](int, int t, Distance d) { got.push_back(d); });
  CHECK(got.size() == 3);
  CHECK(got[0].status == DistStatus::Finite && got[0].value == 3);  // 0-1-2-3-4 = 3
  CHECK(got[1].value == 1);   // 0->1->2 = 1
  CHECK(got[2].value == 0);

  // C ABI smoke + batch row-major.
  gsb_graph* h = gsb_graph_new(5);
  CHECK(h != nullptr);
  const Edge edges[] = {{0, 1, 2}, {1, 2, -1}, {2, 3, 4}, {3, 4, -2},
                        {0, 4, 100}};
  for (const Edge& e : edges)
    CHECK(gsb_graph_add_edge(h, e.from, e.to, e.weight) == GSB_OK);
  CHECK(gsb_graph_build(h) == GSB_OK);
  gsb_cycle cycle;
  CHECK(gsb_find_negative_cycle(h, &cycle) == GSB_OK);
  CHECK(cycle.found == 0);
  gsb_cycle_free(&cycle);

  gsb_plan* p = gsb_plan_new(h, nullptr);
  CHECK(p != nullptr);
  CHECK(gsb_plan_has_negative_cycle(p) == 0);
  const int sources[] = {0, 4};
  gsb_batch_result result;
  CHECK(gsb_batch(p, sources, 2, nullptr, 0, &result) == GSB_OK);
  CHECK(result.source_count == 2 && result.target_count == 5);
  CHECK(result.rows[0 * 5 + 4].status == GSB_FINITE);
  CHECK(result.rows[0 * 5 + 4].value == 3);
  // Source 4 has no outgoing arc: only itself is reachable at distance 0.
  CHECK(result.rows[1 * 5 + 4].status == GSB_FINITE);
  CHECK(result.rows[1 * 5 + 4].value == 0);
  CHECK(result.rows[1 * 5 + 0].status == GSB_UNREACHABLE);
  gsb_batch_result_free(&result);
  gsb_plan_free(p);

  // Out of range source is rejected by C API.
  gsb_plan* p2 = gsb_plan_new(h, nullptr);
  const int bad_sources[] = {9};
  gsb_batch_result r2;
  CHECK(gsb_batch(p2, bad_sources, 1, nullptr, 0, &r2) ==
        GSB_ERR_OUT_OF_RANGE);
  gsb_plan_free(p2);
  gsb_graph_free(h);
}

void test_io_roundtrip_and_cli_format() {
  const std::string path =
      std::string(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : ".") +
      "/gsb_test_graph.txt";
  Graph g = make_graph(3, {{0, 1, -3}, {1, 2, 2}, {2, 0, -1}});
  std::string err;
  CHECK(write_graph_text(g, path, &err));
  LoadedGraph loaded = load_graph_text(path);
  CHECK(loaded.ok);
  CHECK(loaded.graph.n() == 3 && loaded.graph.m() == 3);
  NegativeCycle c = find_negative_cycle(loaded.graph);
  i128 sum = 0;
  CHECK(independent_verify_cycle(loaded.graph, c, sum));
  CHECK(sum == -2);  // -3 + 2 - 1
}

void test_adversarial_structures() {
  // Nested / overlapping zero-weight rings with one deep negative ring.
  {
    std::vector<Edge> edges;
    const int rings = 8;
    int next_id = 0;
    for (int r = 0; r < rings; ++r) {
      const int len = 3 + r;
      const int base = next_id;
      next_id += len;
      for (int i = 0; i < len; ++i) {
        const int u = base + i;
        const int v = base + (i + 1) % len;
        edges.push_back({u, v, 0});  // zero ring
        if (i == 0) edges.push_back({u, v, 0});  // parallel zero arc
      }
    }
    // Deep negative ring inside the last ring's vertices: add a parallel
    // heavy-negative closing arc on the final ring.
    const int last_base = next_id - (3 + rings - 1);
    edges.push_back({last_base, last_base + 1, -100000});
    Graph g = make_graph(next_id, edges);
    NegativeCycle c = find_negative_cycle(g);
    i128 sum = 0;
    CHECK(independent_verify_cycle(g, c, sum));
    CHECK(sum < 0);
    Plan plan(g);
    CHECK(plan.has_negative_cycle());
    // Source inside the bad ring sees its own vertices as NegInfinity.
    std::vector<Distance> row;
    plan.batch({last_base}, nullptr,
               [&](int, int t, Distance d) {
                 if (t >= last_base && t < next_id) row.push_back(d);
               });
    CHECK(static_cast<int>(row.size()) == next_id - last_base);
    for (const Distance& d : row)
      CHECK(d.status == DistStatus::NegInfinity);
  }

  // Long signed chain oriented opposite to id order (queue wave stress),
  // no cycles: exact distances must match a simple reference.
  {
    const int n = 20000;
    std::vector<Edge> edges;
    for (int i = 0; i + 1 < n; ++i)
      edges.push_back({n - 1 - i, n - 2 - i, -1});  // high ids -> low ids
    Graph g = make_graph(n, edges);
    CHECK(!find_negative_cycle(g).found);
    Plan plan(g);
    CHECK(!plan.has_negative_cycle());
    for (int source : {0, 1, n / 2, n - 1}) {
      std::vector<Distance> got;
      plan.batch({source}, nullptr,
                 [&](int, int, Distance d) { got.push_back(d); });
      for (int t = 0; t < n; ++t) {
        if (t <= source) {
          // Chain edges go from higher id to lower id, so from `source` all
          // vertices t <= source are reachable at distance t - source? Edge
          // direction: id k -> k-1 weight -1, so distance(source,t) =
          // -(source - t) for t <= source.
          CHECK(got[t].status == DistStatus::Finite);
          CHECK(got[t].value == static_cast<i64>(t - source));
        } else {
          CHECK(got[t].status == DistStatus::Unreachable);
        }
      }
    }
  }

  // Massive parallel edges between two vertices; best edge wins and no cycle.
  {
    std::vector<Edge> edges;
    for (int i = 0; i < 100000; ++i)
      edges.push_back({0, 1, static_cast<i64>((i % 7) - 3)});  // min -3
    edges.push_back({1, 0, 5});
    Graph g = make_graph(2, edges);
    Plan plan(g);
    CHECK(!plan.has_negative_cycle());
    std::vector<Distance> row;
    plan.batch({0}, nullptr, [&](int, int, Distance d) { row.push_back(d); });
    CHECK(row[1].status == DistStatus::Finite && row[1].value == -3);
    std::vector<Distance> row2;
    plan.batch({1}, nullptr, [&](int, int, Distance d) { row2.push_back(d); });
    CHECK(row2[0].status == DistStatus::Finite && row2[0].value == 5);
  }
}

}  // namespace

int main() {
  test_basic_cases();
  test_mixed_topology_correct();
  test_overflow_safety();
  test_target_subset_and_c_abi();
  test_io_roundtrip_and_cli_format();
  test_adversarial_structures();
  for (uint64_t seed = 1; seed <= 24; ++seed)
    test_random_dag_matches_reference(seed * 1009 + 1, 40, 120);
  for (uint64_t seed = 1; seed <= 24; ++seed)
    test_random_potential_graph(seed * 7919 + 7, 40, 160);
  for (uint64_t seed = 1; seed <= 32; ++seed)
    test_random_cyclic_classification(seed * 104729 + 3, 25, 80);

  std::cout << "gsb tests: " << g_checks << " checks, " << g_failures
            << " failures\n";
  return g_failures == 0 ? 0 : 1;
}
