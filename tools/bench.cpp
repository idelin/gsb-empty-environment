// Scale benchmark + independent reference cross-check for the gsb module.
//
// Scenarios (defaults match the task envelope):
//   clean-dag   : 150k vertices / 1.2M forward arcs, signed weights
//   clean-pot   : general directed graph whose weights are built from hidden
//                 potentials + non-negative slack (>=30% negative arcs,
//                 zero-weight rings, parallel arcs) -> no negative cycle
//   mixed       : clean potential main component + isolated negative ring
//   neg-random  : uniform signed random graph (typically has neg cycles)
//
// The headline number is Plan construction (negative-cycle analysis +
// Johnson/topology preparation) plus 2000 streamed source rows.
#include "gsb/engine.hpp"
#include "gsb/gsb_c.h"
#include "gsb/graph.hpp"
#include "gsb/io.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <queue>
#include <random>
#include <string>
#include <sys/resource.h>
#include <utility>
#include <vector>
#include <limits>
#include <thread>
#include <functional>

using namespace gsb;

namespace {

using Clock = std::chrono::steady_clock;

double ms_since(Clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::duration<double, std::milli>>(
             Clock::now() - start)
      .count();
}

long long max_rss_mb() {
  struct rusage usage;
  if (getrusage(RUSAGE_SELF, &usage) != 0) return -1;
#ifdef __APPLE__
  return static_cast<long long>(usage.ru_maxrss / (1024.0 * 1024.0 + 0.5));
#else
  return static_cast<long long>(usage.ru_maxrss / 1024);
#endif
}

double cpu_time_ms() {
  struct rusage usage;
  if (getrusage(RUSAGE_SELF, &usage) != 0) return -1.0;
  return static_cast<double>(usage.ru_utime.tv_sec) * 1000.0 +
         static_cast<double>(usage.ru_utime.tv_usec) / 1000.0 +
         static_cast<double>(usage.ru_stime.tv_sec) * 1000.0 +
         static_cast<double>(usage.ru_stime.tv_usec) / 1000.0;
}

void print_i128(i128 value) {
  if (value == 0) {
    std::printf("0");
    return;
  }
  bool neg = value < 0;
  if (neg) value = -value;
  char buffer[64];
  int pos = 0;
  while (value > 0) {
    buffer[pos++] = static_cast<char>('0' + value % 10);
    value /= 10;
  }
  if (neg) buffer[pos++] = '-';
  while (pos > 0) std::putchar(buffer[--pos]);
}

struct Args {
  std::string scenario = "all";
  int n = 150000;
  int m = 1200000;
  int sources = 2000;
  uint64_t seed = 20261210;
  int ref_check = 3;
  bool heap_ref = false;
  int weight_scale = 1000;
  int target_count = 0;  // 0 => all vertices
  std::string write_graph;
  std::string write_sources;
  std::string write_targets;
  bool write_only = false;
  bool naive_compare = false;
  int naive_n = 4000;
  int naive_m = 64000;
};

Args parse_args(int argc, char** argv) {
  Args args;
  for (int i = 1; i < argc; ++i) {
    std::string key = argv[i];
    auto next = [&]() -> std::string {
      if (++i >= argc) {
        std::fprintf(stderr, "missing value for %s\n", key.c_str());
        std::exit(2);
      }
      return argv[i];
    };
    if (key == "--scenario") args.scenario = next();
    else if (key == "--n") args.n = std::atoi(next().c_str());
    else if (key == "--m") args.m = std::atoi(next().c_str());
    else if (key == "--sources") args.sources = std::atoi(next().c_str());
    else if (key == "--seed") args.seed = std::strtoull(next().c_str(), nullptr, 10);
    else if (key == "--ref") args.ref_check = std::atoi(next().c_str());
    else if (key == "--heap-ref") args.heap_ref = true;
    else if (key == "--weight-scale") args.weight_scale = std::atoi(next().c_str());
    else if (key == "--target-count") args.target_count = std::atoi(next().c_str());
    else if (key == "--write-graph") args.write_graph = next();
    else if (key == "--write-sources") args.write_sources = next();
    else if (key == "--write-targets") args.write_targets = next();
    else if (key == "--write-only") args.write_only = true;
    else if (key == "--naive-compare") args.naive_compare = true;
    else if (key == "--naive-n") args.naive_n = std::atoi(next().c_str());
    else if (key == "--naive-m") args.naive_m = std::atoi(next().c_str());
    else if (key == "-h" || key == "--help") {
      std::printf("usage: gsb_bench [--scenario NAME] [--n N] [--m M] "
                  "[--sources S] [--seed S] [--ref K] [--heap-ref]\n");
      std::exit(0);
    } else {
      std::fprintf(stderr, "unknown argument %s\n", key.c_str());
      std::exit(2);
    }
  }
  return args;
}

std::vector<int> make_sources(int n, int count, uint64_t seed) {
  std::vector<int> sources;
  count = std::max(1, std::min(count, n));
  sources.reserve(count);
  std::vector<unsigned char> seen(n, 0);
  uint64_t x = seed ^ 0x9e3779b97f4a7c15ULL;
  while (static_cast<int>(sources.size()) < count) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    const int s = static_cast<int>(x % static_cast<uint64_t>(n));
    if (!seen[s]) {
      seen[s] = 1;
      sources.push_back(s);
    }
  }
  return sources;
}

struct Dataset {
  Graph graph;
  std::vector<i64> true_potential;  // for potential scenario
  std::vector<i64> slack_by_eid;    // reduced weight under true potential
  int main_vertices = 0;
};

Dataset build_dag(const Args& args) {
  Dataset ds;
  ds.main_vertices = args.n;
  std::mt19937_64 rng(args.seed);
  std::uniform_int_distribution<int> wide(0, args.n - 1);
  std::uniform_int_distribution<int> weight(-args.weight_scale,
                                            args.weight_scale);
  std::vector<Edge> edges;
  edges.reserve(args.m);
  int guard = 0;
  while (static_cast<int>(edges.size()) < args.m && guard < args.m * 40 + 1000) {
    ++guard;
    int u = wide(rng);
    int v = wide(rng);
    if (u >= v) continue;  // strict forward orientation => DAG
    edges.push_back({u, v, static_cast<i64>(weight(rng))});
  }
  std::string error;
  if (!Graph::Create(args.n, std::move(edges), ds.graph, &error)) {
    std::fprintf(stderr, "build_dag failed: %s\n", error.c_str());
    std::exit(1);
  }
  return ds;
}

Dataset build_potential(const Args& args, int vertex_count, int edge_count,
                        uint64_t seed, bool add_isolated_bad) {
  Dataset ds;
  ds.main_vertices = vertex_count;
  std::mt19937_64 rng(seed);
  const int pot_range = std::max(100, args.weight_scale * 5);
  std::uniform_int_distribution<int> pot_dist(-pot_range, pot_range);
  std::uniform_int_distribution<int> noise_dist(0, args.weight_scale * 2);
  std::uniform_int_distribution<int> id(0, vertex_count - 1);
  std::vector<i64> potential(vertex_count);
  for (i64& p : potential) p = static_cast<i64>(pot_dist(rng));
  ds.true_potential = potential;

  std::vector<Edge> edges;
  std::vector<i64> slack;
  edges.reserve(edge_count);
  slack.reserve(edge_count);

  auto add_potential_edge = [&](int u, int v, i64 noise) {
    edges.push_back({u, v, potential[v] - potential[u] + noise});
    slack.push_back(noise);
  };

  for (int i = 0; i < edge_count; ++i) {
    add_potential_edge(id(rng), id(rng),
                       static_cast<i64>(noise_dist(rng)));
  }
  // Nested zero-weight rings and parallel zero arcs.
  for (int ring = 0; ring < 40; ++ring) {
    const int len = 2 + static_cast<int>(rng() % 6);
    std::vector<int> cycle(len);
    for (int& v : cycle) v = id(rng);
    for (int i = 0; i < len; ++i) {
      const int u = cycle[i];
      const int v = cycle[(i + 1) % len];
      add_potential_edge(u, v, 0);
      if (rng() % 2 == 0) add_potential_edge(u, v, 0);  // parallel
    }
  }

  if (add_isolated_bad) {
    // Isolated component [vertex_count, vertex_count + bad_n) with a strict
    // negative ring; disconnected from the main potential graph.
    const int bad_n = 2000;
    const int base = vertex_count;
    for (int i = 0; i < bad_n; ++i) {
      const int u = base + i;
      const int v = base + (i + 1) % bad_n;
      // One heavy negative arc closes a strictly negative cycle with the
      // remaining unit arcs.
      const i64 w = (i == 0) ? -static_cast<i64>(bad_n) - 100 : 1;
      edges.push_back({u, v, w});
      slack.push_back(0);
    }
    ds.main_vertices = vertex_count;
    // Graph vertex count is caller-provided total.
  }

  std::string error;
  if (!Graph::Create(add_isolated_bad ? vertex_count + 2000 : vertex_count,
                      std::move(edges), ds.graph, &error)) {
    std::fprintf(stderr, "build_potential failed: %s\n", error.c_str());
    std::exit(1);
  }
  ds.slack_by_eid = std::move(slack);
  return ds;
}

Dataset build_neg_random(const Args& args) {
  Dataset ds;
  ds.main_vertices = args.n;
  std::mt19937_64 rng(args.seed ^ 0x517cc1b727220a95ULL);
  std::uniform_int_distribution<int> id(0, args.n - 1);
  std::uniform_int_distribution<int> weight(-args.weight_scale,
                                          args.weight_scale);
  std::vector<Edge> edges;
  edges.reserve(args.m);
  for (int i = 0; i < args.m; ++i)
    edges.push_back({id(rng), id(rng), static_cast<i64>(weight(rng))});
  std::string error;
  if (!Graph::Create(args.n, std::move(edges), ds.graph, &error)) {
    std::fprintf(stderr, "build_neg_random failed: %s\n", error.c_str());
    std::exit(1);
  }
  return ds;
}

// Independent reference Dijkstra on non-negative reduced weights (binary heap).
std::vector<i64> ref_dijkstra_reduced(const Graph& g,
                                      const std::vector<i64>& reduced_by_eid,
                                      int source) {
  const int n = g.n();
  const i64 INF = std::numeric_limits<i64>::max() / 4;
  std::vector<i64> dist(n, INF);
  using Node = std::pair<i64, int>;
  std::priority_queue<Node, std::vector<Node>, std::greater<Node>> pq;
  dist[source] = 0;
  pq.push({0, source});
  while (!pq.empty()) {
    auto [d, u] = pq.top();
    pq.pop();
    if (d != dist[u]) continue;
    for (int slot = g.out_offset()[u]; slot < g.out_offset()[u + 1]; ++slot) {
      const int v = g.out_to()[slot];
      const int eid = g.out_edge_id()[slot];
      const i64 nd = d + reduced_by_eid[eid];
      if (nd < dist[v]) {
        dist[v] = nd;
        pq.push({nd, v});
      }
    }
  }
  return dist;
}

// Independent O(n+m) DAG sweep for the forward-edge generator (id order).
std::vector<i64> ref_dag_sweep(const Graph& g, int source) {
  const int n = g.n();
  const i64 INF = std::numeric_limits<i64>::max() / 4;
  std::vector<i64> dist(n, INF);
  dist[source] = 0;
  for (int u = source; u < n; ++u) {
    if (dist[u] == INF) continue;
    for (int slot = g.out_offset()[u]; slot < g.out_offset()[u + 1]; ++slot) {
      const int v = g.out_to()[slot];
      const i128 nd = static_cast<i128>(dist[u]) + g.out_weight()[slot];
      if (nd < static_cast<i128>(dist[v])) dist[v] = static_cast<i64>(nd);
    }
  }
  return dist;
}

int cross_check_rows(const Dataset& ds, const Plan& plan,
                     const std::vector<int>& sources, int count,
                     bool potential,
                     const unsigned char* mask = nullptr) {
  int mismatches = 0;
  const int k = std::min(count, static_cast<int>(sources.size()));
  std::vector<i64> values(ds.graph.n());
  std::vector<DistStatus> status(ds.graph.n());
  for (int i = 0; i < k; ++i) {
    const int s = sources[i];
    plan.compute_row(s, nullptr, values.data(), status.data());
    if (potential) {
      std::vector<i64> red = ref_dijkstra_reduced(
          ds.graph, ds.slack_by_eid, s);
      for (int t = 0; t < ds.graph.n(); ++t) {
        if (mask != nullptr && mask[t] == 0) {
          if (status[t] != DistStatus::Unreachable) ++mismatches;
          continue;
        }
        const i64 INF = std::numeric_limits<i64>::max() / 4;
        if (red[t] == INF) {
          if (status[t] != DistStatus::Unreachable) {
            if (mismatches < 10)
              std::fprintf(stderr,
                           "  MISMATCH pot-unreach s=%d t=%d got=%d\n", s, t,
                           static_cast<int>(status[t]));
            ++mismatches;
          }
          continue;
        }
        const i64 expected = red[t] + ds.true_potential[t] -
                             ds.true_potential[s];
        if (status[t] != DistStatus::Finite || values[t] != expected) {
          if (mismatches < 10)
            std::fprintf(stderr,
                         "  MISMATCH pot s=%d t=%d got status=%d val=%lld "
                         "expected=%lld status=%d\n",
                         s, t, static_cast<int>(status[t]),
                         static_cast<long long>(values[t]),
                         static_cast<long long>(expected),
                         static_cast<int>(status[t]));
          ++mismatches;
        }
      }
    } else {
      std::vector<i64> expected = ref_dag_sweep(ds.graph, s);
      for (int t = 0; t < ds.graph.n(); ++t) {
        if (mask != nullptr && mask[t] == 0) {
          if (status[t] != DistStatus::Unreachable) ++mismatches;
          continue;
        }
        const i64 INF = std::numeric_limits<i64>::max() / 4;
        if (expected[t] == INF) {
          if (status[t] != DistStatus::Unreachable) {
            if (mismatches < 10)
              std::fprintf(stderr, "  MISMATCH dag s=%d t=%d expected U got "
                                   "status=%d\n",
                           s, t, static_cast<int>(status[t]));
            ++mismatches;
          }
        } else if (status[t] != DistStatus::Finite ||
                   values[t] != expected[t]) {
          if (mismatches < 10)
            std::fprintf(stderr,
                         "  MISMATCH dag s=%d t=%d got=%lld/%d expected=%lld\n",
                         s, t, static_cast<long long>(values[t]),
                         static_cast<int>(status[t]),
                         static_cast<long long>(expected[t]));
          ++mismatches;
        }
      }
    }
  }
  std::printf("  cross-check %d source(s) x %d vertices: %s (%d mismatches)\n",
              k, ds.graph.n(), mismatches == 0 ? "OK" : "FAILED", mismatches);
  return mismatches;
}

// Conventional binary-heap batch reference on reduced weights (timed).
double heap_reference_batch(const Dataset& ds, const std::vector<int>& sources) {
  const auto t0 = Clock::now();
  i128 sink = 0;
  for (int s : sources) {
    std::vector<i64> dist = ref_dijkstra_reduced(ds.graph, ds.slack_by_eid, s);
    for (i64 d : dist)
      if (d != std::numeric_limits<i64>::max() / 4) sink += d;
  }
  if (sink == 123456789) std::printf("  (ref sink)\n");
  return ms_since(t0);
}

int run_clean_scenario(const Args& args, const std::string& name,
                       Dataset ds, bool potential,
                       const std::vector<unsigned char>* main_mask) {
  const int n = ds.graph.n();
  const int m = ds.graph.m();
  std::printf("\n=== scenario %s: n=%d m=%d sources=%d ===\n", name.c_str(),
              n, m, args.sources);
  std::printf("  peak rss after build: %lld MB\n", max_rss_mb());

  std::vector<int> sources = make_sources(
      main_mask ? ds.main_vertices : n, args.sources, args.seed);
  if (main_mask != nullptr) {
    // Keep sources inside the masked main component.
    sources = make_sources(ds.main_vertices, args.sources, args.seed);
  }
  std::vector<int> targets;
  const std::vector<int>* targets_ptr = nullptr;
  if (args.target_count > 0) {
    const int target_range = main_mask ? ds.main_vertices : n;
    targets = make_sources(target_range,
                           std::min(args.target_count, target_range),
                           args.seed ^ 0xABCDEF1234567890ULL);
    targets_ptr = &targets;
    std::printf("  query shape: %d sources x %d explicit targets\n",
                static_cast<int>(sources.size()),
                static_cast<int>(targets.size()));
  }
  if (args.write_only || !args.write_graph.empty()) {
    std::string error;
    if (!args.write_graph.empty() &&
        !write_graph_text(ds.graph, args.write_graph, &error)) {
      std::fprintf(stderr, "write graph failed: %s\n", error.c_str());
      return 1;
    }
    auto write_int_list = [](const std::string& path,
                             const std::vector<int>& values) {
      if (path.empty()) return;
      FILE* file = std::fopen(path.c_str(), "wb");
      if (file == nullptr) {
        std::fprintf(stderr, "cannot write %s\n", path.c_str());
        return;
      }
      for (int v : values) std::fprintf(file, "%d\n", v);
      std::fclose(file);
    };
    write_int_list(args.write_sources, sources);
    if (targets_ptr != nullptr) write_int_list(args.write_targets, targets);
    std::printf("  wrote graph=%s sources=%s%s%s\n", args.write_graph.c_str(),
                args.write_sources.c_str(),
                args.write_targets.empty() ? "" : " targets=",
                args.write_targets.empty() ? "" : args.write_targets.c_str());
    if (args.write_only) return 0;
  }

  const auto plan_start = Clock::now();
  const double cpu_before_plan = cpu_time_ms();
  Plan plan(ds.graph, main_mask);
  const double plan_ms = ms_since(plan_start);
  const double plan_cpu_ms = cpu_time_ms() - cpu_before_plan;
  std::printf("  plan/analysis: %.3f ms (internal %.3f ms, relax=%lld, "
              "cycle=%d)\n",
              plan_ms, plan.elapsed_ns() / 1e6, plan.relaxation_count(),
              plan.has_negative_cycle() ? 1 : 0);
  std::printf("  plan cpu time: %.3f ms (wall %.3f)\n", plan_cpu_ms, plan_ms);
  if (plan.has_negative_cycle()) {
    std::printf("  UNEXPECTED negative cycle in clean scenario\n");
    return 1;
  }

  long long finite = 0, unreach = 0, neg = 0, overflow = 0;
  i128 checksum = 0;
  const auto batch_start = Clock::now();
  const double cpu_before_batch = cpu_time_ms();
  plan.batch(sources, targets_ptr, [&](int, int, Distance d) {
    switch (d.status) {
      case DistStatus::Finite:
        ++finite;
        checksum += static_cast<i128>(d.value);
        break;
      case DistStatus::Unreachable:
        ++unreach;
        break;
      case DistStatus::NegInfinity:
        ++neg;
        break;
      case DistStatus::Overflow:
        ++overflow;
        break;
    }
  });
  const double batch_ms = ms_since(batch_start);
  const double batch_cpu_ms = cpu_time_ms() - cpu_before_batch;
  const double total_ms = plan_ms + batch_ms;
  const long long target_width =
      targets_ptr != nullptr ? static_cast<long long>(targets.size()) : n;
  const long long pairs = static_cast<long long>(sources.size()) * target_width;
  std::printf("  batch wall=%.3f ms cpu=%.3f ms | total wall=%.3f ms "
              "(plan cpu %.3f + batch cpu %.3f) | "
              "%llu pairs | %.1f Mpair/s(wall)\n",
              batch_ms, batch_cpu_ms, total_ms, plan_cpu_ms, batch_cpu_ms,
              static_cast<unsigned long long>(pairs),
              pairs / batch_ms / 1e3);
  std::printf("  status: finite=%lld unreachable=%lld neginf=%lld overflow=%lld\n",
              finite, unreach, neg, overflow);
  std::printf("  checksum=");
  print_i128(checksum);
  std::printf("\n  peak rss: %lld MB (limit 320 MB)\n", max_rss_mb());

  int rc = cross_check_rows(
      ds, plan, sources, args.ref_check, potential,
      main_mask != nullptr ? main_mask->data() : nullptr);

  if (args.heap_ref && potential) {
    const double ref_ms = heap_reference_batch(ds, sources);
    std::printf("  conventional binary-heap batch (same reduced weights): "
                "%.1f ms -> radix speedup %.2fx\n",
                ref_ms, ref_ms / batch_ms);
  }
  std::printf("  TARGET 650 ms total: %s\n", total_ms <= 650.0 ? "MET" : "NOT MET");
  return rc == 0 ? 0 : 1;
}

int run_cycle_scenario(const Args& args, const std::string& name,
                      const Dataset& ds) {
  std::printf("\n=== scenario %s: n=%d m=%d ===\n", name.c_str(),
              ds.graph.n(), ds.graph.m());
  const auto t0 = Clock::now();
  NegativeCycle cycle = find_negative_cycle(ds.graph);
  const double ms = ms_since(t0);
  if (!cycle.found) {
    std::printf("  no negative cycle found (unexpected for this scenario)\n");
    return 1;
  }
  i128 sum = 0;
  bool ok = true;
  const int k = static_cast<int>(cycle.vertices.size());
  for (int i = 0; i < k; ++i) {
    const Edge& e = ds.graph.edge(cycle.edge_ids[i]);
    if (e.from != cycle.vertices[i] ||
        e.to != cycle.vertices[(i + 1) % k])
      ok = false;
    sum += e.weight;
  }
  ok = ok && sum < 0 && cycle.verified;
  std::printf("  negative cycle in %.3f ms: len=%d sum=", ms, k);
  print_i128(sum);
  std::printf(" verified=%s\n", ok ? "YES" : "NO");
  std::printf("  first vertices:");
  for (int i = 0; i < std::min(k, 12); ++i)
    std::printf(" %d", cycle.vertices[i]);
  std::printf("%s\n", k > 12 ? " ..." : "");
  std::printf("  peak rss: %lld MB\n", max_rss_mb());
  return ok ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  Args args = parse_args(argc, argv);
  std::printf("gsb_bench version=%s cpus=%u scenario=%s n=%d m=%d "
              "sources=%d seed=%llu\n",
              gsb_version(), std::thread::hardware_concurrency(),
              args.scenario.c_str(), args.n, args.m, args.sources,
              static_cast<unsigned long long>(args.seed));

  if (args.naive_compare) {
    Args small = args;
    small.n = args.naive_n;
    small.m = args.naive_m;
    Dataset ds = build_neg_random(small);
    bool ref_cycle = false;
    const double cpu0 = cpu_time_ms();
    const auto t0 = Clock::now();
    NegativeCycle ours = find_negative_cycle(ds.graph);
    const double ours_wall = ms_since(t0);
    const double ours_cpu = cpu_time_ms() - cpu0;

    const int n = ds.graph.n();
    std::vector<i64> dist(n, 0);
    const double cpu1 = cpu_time_ms();
    const auto t1 = Clock::now();
    bool changed = false;
    for (int round = 0; round < n; ++round) {
      changed = false;
      for (const Edge& e : ds.graph.edges()) {
        const i64 candidate = dist[e.from] + e.weight;
        if (candidate < dist[e.to]) {
          dist[e.to] = candidate;
          changed = true;
        }
      }
      if (!changed) break;
    }
    const double naive_wall = ms_since(t1);
    const double naive_cpu = cpu_time_ms() - cpu1;
    ref_cycle = changed;
    std::printf("\n=== naive Bellman-Ford reference vs gsb (n=%d m=%d) ===\n",
                n, ds.graph.m());
    std::printf("  gsb detect : wall %.3f ms cpu %.3f ms cycle=%d len=%d\n",
                ours_wall, ours_cpu, ours.found ? 1 : 0,
                static_cast<int>(ours.vertices.size()));
    std::printf("  naive BF   : wall %.1f ms cpu %.1f ms cycle=%d "
                "(up to %d passes)\n",
                naive_wall, naive_cpu, ref_cycle ? 1 : 0, n);
    std::printf("  speedup    : wall %.1fx  cpu %.1fx\n",
                naive_wall / std::max(1e-9, ours_wall),
                naive_cpu / std::max(1e-9, ours_cpu));
    return ours.found == ref_cycle ? 0 : 1;
  }

  int rc = 0;
  const std::string& sc = args.scenario;
  if (sc == "all" || sc == "clean-dag") {
    Dataset ds = build_dag(args);
    rc |= run_clean_scenario(args, "clean-dag", std::move(ds), false, nullptr);
  }
  if (sc == "all" || sc == "clean-pot") {
    Dataset ds = build_potential(args, args.n, args.m, args.seed ^ 1, false);
    rc |= run_clean_scenario(args, "clean-pot", std::move(ds), true, nullptr);
  }
  if (sc == "all" || sc == "mixed") {
    const int main_n = args.n - 2000;
    const int main_m = std::max(1000, args.m - 20000);
    Dataset ds = build_potential(args, main_n, main_m, args.seed ^ 2, true);
    std::vector<unsigned char> mask(main_n + 2000, 0);
    for (int v = 0; v < main_n; ++v) mask[v] = 1;
    rc |= run_cycle_scenario(args, "mixed-cycle-detection", ds);
    rc |= run_clean_scenario(args, "mixed-main-component", std::move(ds),
                             true, &mask);
  }
  if (sc == "all" || sc == "neg-random") {
    Dataset ds = build_neg_random(args);
    rc |= run_cycle_scenario(args, "neg-random", std::move(ds));
  }
  return rc;
}
