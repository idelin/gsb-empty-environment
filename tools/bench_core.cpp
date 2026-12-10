// Standalone correctness + performance harness for gsb_core.h.
// Build (see build_bench.sh):
//   clang++ -std=c++17 -O3 -arch arm64 -arch x86_64 \
//     -I native tools/bench_core.cpp -o build/bench_core
#include <sys/resource.h>
#include <sys/time.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

#include "gsb_core.h"

using int64 = int64_t;

static double now_sec() {
  using namespace std::chrono;
  return duration_cast<duration<double>>(steady_clock::now().time_since_epoch()).count();
}

static long peak_rss_bytes() {
  struct rusage ru;
  getrusage(RUSAGE_SELF, &ru);
#if defined(__APPLE__)
  return ru.ru_maxrss;  // bytes on macOS
#else
  return ru.ru_maxrss * 1024L;  // KB on Linux
#endif
}

// Deterministic graph generator.
struct GraphData {
  int n = 0;
  std::vector<int> eu, ev;
  std::vector<int64> ew;
  std::vector<int64> vw;
};

static GraphData generate(int n, int E, uint64_t seed, const std::string &mode,
                          int k_comm, bool weighted_vertices) {
  GraphData g;
  g.n = n;
  std::mt19937_64 rng(seed);
  std::uniform_int_distribution<int> idist(0, n - 1);
  std::uniform_int_distribution<int> wdist(1, 100);

  int isolates = 0;
  if (mode == "stress") isolates = 3000;
  int main_n = n - isolates;

  auto add_edge = [&](int u, int v, int64 w) {
    if (u == v) return;
    g.eu.push_back(u);
    g.ev.push_back(v);
    g.ew.push_back(w);
  };

  if (mode == "community" || mode == "stress") {
    int comms = k_comm > 0 ? k_comm : 16;
    std::vector<int> comm(main_n);
    std::uniform_int_distribution<int> cdist(0, comms - 1);
    for (int v = 0; v < main_n; ++v) comm[v] = cdist(rng);
    // Disconnected components: carve out 60 small isolated components that have
    // no edges to the main graph.
    int comp_vertices = 0;
    std::vector<int> comp_start;
    if (mode == "stress") {
      int nc = 60;
      int per = 120;
      for (int c = 0; c < nc; ++c) {
        comp_start.push_back(main_n - comp_vertices - per);
        comp_vertices += per;
      }
    }
    int core_n = main_n - comp_vertices;
    int target = E;
    int guard = 0;
    while (static_cast<int>(g.eu.size()) < target && guard < E * 5) {
      ++guard;
      int r = rng() % 100;
      int u, v;
      if (r < 68) {
        int c = cdist(rng);
        // pick two vertices of the same community via rejection
        for (int t = 0; t < 8; ++t) {
          u = idist(rng) % core_n;
          if (comm[u] == c) break;
        }
        for (int t = 0; t < 8; ++t) {
          v = idist(rng) % core_n;
          if (comm[v] == c && v != u) break;
        }
      } else if (r < 92) {
        u = idist(rng) % core_n;
        v = idist(rng) % core_n;
      } else {
        // edges inside one of the detached components
        if (comp_start.empty()) { u = idist(rng) % core_n; v = idist(rng) % core_n; }
        else {
          int ci = rng() % comp_start.size();
          int s = comp_start[ci];
          u = s + (rng() % 120);
          v = s + (rng() % 120);
        }
      }
      add_edge(u, v, wdist(rng));
    }
    // Extreme skew-degree hubs inside the core.
    if (mode == "stress") {
      int hubs = 4;
      int hub_deg = 120000;
      for (int h = 0; h < hubs; ++h) {
        int hub = h * 1000 + 7;
        for (int i = 0; i < hub_deg; ++i) {
          int leaf = static_cast<int>(rng() % core_n);
          if (leaf != hub) add_edge(hub, leaf, 1 + (rng() % 5));
        }
      }
    }
  } else if (mode == "skew") {
    // Preferential-attachment-ish skew: endpoints biased by rank.
    auto biased = [&]() {
      double x = std::uniform_real_distribution<double>(0.0, 1.0)(rng);
      return static_cast<int>(n * (1.0 - x * x));  // quadratic bias
    };
    for (int e = 0; e < E; ++e) add_edge(biased(), biased(), wdist(rng));
    int hub = 0;
    for (int i = 0; i < 200000; ++i) add_edge(hub, 1 + (rng() % (n - 1)), 1);
  } else {  // random
    for (int e = 0; e < E; ++e) add_edge(idist(rng), idist(rng), wdist(rng));
  }

  g.vw.assign(n, 1);
  if (weighted_vertices) {
    for (int v = 0; v < n; ++v) g.vw[v] = 1 + (rng() % 3);
  }
  return g;
}

// A C++ port of a plausible pure-script multi-round heuristic baseline:
// random balanced start, repeated shuffled best-move greedy rounds, restarts.
static std::vector<int> naive_partition(const GraphData &g, int k, uint64_t seed,
                                        int restarts, int rounds, double tol) {
  int n = g.n;
  // Build CSR.
  std::vector<int> deg(n, 0);
  for (size_t e = 0; e < g.eu.size(); ++e) { ++deg[g.eu[e]]; ++deg[g.ev[e]]; }
  std::vector<int> off(n + 1, 0);
  for (int i = 0; i < n; ++i) off[i + 1] = off[i] + deg[i];
  std::vector<int> cur = off, to(2 * g.eu.size());
  std::vector<int64> w(2 * g.eu.size());
  for (size_t e = 0; e < g.eu.size(); ++e) {
    int u = g.eu[e], v = g.ev[e];
    int iu = cur[u]++, iv = cur[v]++;
    to[iu] = v; w[iu] = g.ew[e];
    to[iv] = u; w[iv] = g.ew[e];
  }
  int64 total = 0;
  for (int64 x : g.vw) total += x;
  int tp = gsb::tol_permille(tol);

  std::vector<int> best_label;
  int64 best_cut = std::numeric_limits<int64>::max();
  std::mt19937_64 rng(seed);
  for (int rs = 0; rs < restarts; ++rs) {
    std::vector<int> label(n);
    std::vector<int64> pw(k, 0);
    std::vector<int> ord(n);
    for (int i = 0; i < n; ++i) ord[i] = i;
    std::shuffle(ord.begin(), ord.end(), rng);
    for (int v : ord) {
      int q = static_cast<int>(rng() % k);
      // capacity-aware fallback
      for (int t = 0; t < k; ++t) {
        int c = (q + t) % k;
        if (gsb::in_band(pw[c] + g.vw[v], total, k, tp) || t == k - 1) { q = c; break; }
      }
      label[v] = q; pw[q] += g.vw[v];
    }
    std::vector<int64> acc(k);
    for (int rd = 0; rd < rounds; ++rd) {
      std::shuffle(ord.begin(), ord.end(), rng);
      bool moved = false;
      for (int v : ord) {
        int p = label[v];
        std::fill(acc.begin(), acc.end(), 0);
        for (int e = off[v]; e < off[v + 1]; ++e) {
          int u = to[e];
          if (u == v) continue;
          acc[label[u]] += w[e];
        }
        int bq = -1; int64 bg = 0;
        for (int q = 0; q < k; ++q) {
          if (q == p) continue;
          if (!gsb::move_legal(pw, p, q, g.vw[v], total, k, tp)) continue;
          int64 gain = acc[q] - acc[p];
          if (gain > bg) { bg = gain; bq = q; }
        }
        if (bq >= 0) {
          label[v] = bq; pw[p] -= g.vw[v]; pw[bq] += g.vw[v]; moved = true;
        }
      }
      if (!moved) break;
    }
    int64 cut = gsb::cut_from_edges((int)g.eu.size(),
        gsb::AnyArray::typed<int>(g.eu.data(), (int)g.eu.size()),
        gsb::AnyArray::typed<int>(g.ev.data(), (int)g.ev.size()),
        gsb::AnyArray::i64(g.ew.data(), (int)g.ew.size()), label);
    if (cut < best_cut) { best_cut = cut; best_label = label; }
  }
  return best_label;
}

static int run_case(const GraphData &g, int k, uint64_t seed,
                    gsb::Options opt, bool compare_naive,
                    bool require_balance = true) {
  opt.k = k;
  gsb::AnyArray eu = gsb::AnyArray::typed<int>(g.eu.data(), (int)g.eu.size());
  gsb::AnyArray ev = gsb::AnyArray::typed<int>(g.ev.data(), (int)g.ev.size());
  gsb::AnyArray ew = gsb::AnyArray::i64(g.ew.data(), (int)g.ew.size());
  gsb::AnyArray vw = gsb::AnyArray::i64(g.vw.data(), g.n);

  double t0 = now_sec();
  gsb::Result r = gsb::partition_edges(g.n, (int)g.eu.size(), eu, ev, ew, vw, opt);
  double dt = now_sec() - t0;

  int failures = 0;
  if (static_cast<int>(r.label.size()) != g.n) { printf("  FAIL label size\n"); ++failures; }
  for (int x : r.label) if (x < 0 || x >= k) { printf("  FAIL bad label %d\n", x); ++failures; break; }
  if (require_balance && !r.balanced) {
    printf("  FAIL balance maxdev=%.4f pw=[", r.max_deviation);
    for (int64 x : r.part_weight) printf("%lld ", (long long)x);
    printf("]\n");
    ++failures;
  }
  int64 recomputed = gsb::cut_from_edges((int)g.eu.size(), eu, ev, ew, r.label);
  if (recomputed != r.cut_weight) {
    printf("  FAIL cut mismatch %lld vs %lld\n", (long long)recomputed,
           (long long)r.cut_weight);
    ++failures;
  }
  printf("  n=%d E=%zu k=%d cut=%lld maxdev=%.4f balanced=%d time=%.3fs levels=%d%s\n",
         g.n, g.eu.size(), k, (long long)r.cut_weight, r.max_deviation,
         (int)r.balanced, dt, r.levels, require_balance ? "" : " (balance not required)");
  printf("  part weights:");
  for (int64 x : r.part_weight) printf(" %lld", (long long)x);
  printf("\n");

  if (compare_naive) {
    auto nl = naive_partition(g, k, seed ^ 0x5555, 3, 6, 0.03);
    int64 ncut = gsb::cut_from_edges((int)g.eu.size(), eu, ev, ew, nl);
    printf("  naive-baseline cut=%lld  our/naive=%.4f  %s\n", (long long)ncut,
           double(r.cut_weight) / double(ncut > 0 ? ncut : 1),
           r.cut_weight <= ncut ? "OK no-worse" : "WORSE");
    if (r.cut_weight > ncut) ++failures;
  }
  return failures;
}

static int selftest() {
  int fails = 0;
  gsb::Options opt;
  opt.root_trials = 6;

  printf("[selftest] n=1 single vertex\n");
  {
    GraphData g; g.n = 1; g.vw = {1};
    fails += run_case(g, 1, 1, opt, false);
  }
  printf("[selftest] all isolated n=200 k=4\n");
  {
    GraphData g; g.n = 200; g.vw.assign(200, 1);
    fails += run_case(g, 4, 2, opt, true);
  }
  printf("[selftest] path n=500 k=3\n");
  {
    GraphData g; g.n = 500; g.vw.assign(500, 1);
    for (int i = 0; i + 1 < 500; ++i) { g.eu.push_back(i); g.ev.push_back(i + 1); g.ew.push_back(1); }
    fails += run_case(g, 3, 3, opt, false);
  }
  printf("[selftest] star n=2000 k=4 (skew degree)\n");
  {
    GraphData g; g.n = 2000; g.vw.assign(2000, 1);
    for (int i = 1; i < 2000; ++i) { g.eu.push_back(0); g.ev.push_back(i); g.ew.push_back(1 + (i % 7)); }
    fails += run_case(g, 4, 4, opt, true);
  }
  printf("[selftest] two disconnected cliques n=400 k=2\n");
  {
    GraphData g; g.n = 400; g.vw.assign(400, 1);
    for (int c = 0; c < 2; ++c)
      for (int i = 0; i < 200; ++i)
        for (int j = i + 1; j < 200; ++j) {
          int u = c * 200 + i, v = c * 200 + j;
          g.eu.push_back(u); g.ev.push_back(v); g.ew.push_back(1);
        }
    fails += run_case(g, 2, 5, opt, false);
  }
  printf("[selftest] duplicate + self-loop edges n=51 k=3 (feasible 17/17/17)\n");
  {
    GraphData g; g.n = 51; g.vw.assign(51, 1);
    for (int i = 0; i < 200; ++i) {
      int u = i % 51, v = (i * 7 + 3) % 51;
      g.eu.push_back(u); g.ev.push_back(v); g.ew.push_back(1);
      g.eu.push_back(u); g.ev.push_back(v); g.ew.push_back(2);  // duplicate
    }
    g.eu.push_back(5); g.ev.push_back(5); g.ew.push_back(9);  // self loop
    fails += run_case(g, 3, 6, opt, false);
  }
  printf("[selftest] weighted vertices 1..5 n=1000 k=5\n");
  {
    GraphData g = generate(1000, 20000, 7, "random", 0, true);
    fails += run_case(g, 5, 7, opt, true);
  }
  printf("[selftest] k larger than n n=5 k=8 (unit weights, labels only)\n");
  {
    GraphData g; g.n = 5; g.vw = {1, 1, 1, 1, 1};
    g.eu = {0, 1, 2}; g.ev = {1, 2, 3}; g.ew = {1, 1, 1};
    fails += run_case(g, 8, 8, opt, false, false);
  }
  printf("[selftest] community graph n=20000 E=200000 k=8\n");
  {
    GraphData g = generate(20000, 200000, 11, "community", 8, false);
    fails += run_case(g, 8, 11, opt, true);
  }
  printf("[selftest] skew graph n=20000 E=300000 k=8\n");
  {
    GraphData g = generate(20000, 300000, 12, "skew", 0, false);
    fails += run_case(g, 8, 12, opt, true);
  }
  printf("SELFTEST %s (%d failures)\n", fails == 0 ? "PASS" : "FAIL", fails);
  return fails;
}

int main(int argc, char **argv) {
  if (argc >= 2 && std::string(argv[1]) == "--selftest") return selftest() ? 1 : 0;

  int n = 500000;
  int E = 5000000;
  int k = 16;
  uint64_t seed = 20261211ULL;
  std::string mode = "stress";
  int trials = 1;
  bool naive = true;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--n" && i + 1 < argc) n = atoi(argv[++i]);
    else if (a == "--E" && i + 1 < argc) E = atoi(argv[++i]);
    else if (a == "--k" && i + 1 < argc) k = atoi(argv[++i]);
    else if (a == "--seed" && i + 1 < argc) seed = strtoull(argv[++i], nullptr, 10);
    else if (a == "--mode" && i + 1 < argc) mode = argv[++i];
    else if (a == "--trials" && i + 1 < argc) trials = atoi(argv[++i]);
    else if (a == "--no-naive") naive = false;
  }

  printf("Generating %s graph n=%d E=%d k=%d seed=%llu ...\n", mode.c_str(), n, E,
         k, (unsigned long long)seed);
  double tg0 = now_sec();
  GraphData g = generate(n, E, seed, mode, k > 0 ? k : 16, false);
  g.eu.shrink_to_fit();
  g.ev.shrink_to_fit();
  g.ew.shrink_to_fit();
  g.vw.shrink_to_fit();
  printf("Generated %zu edge records in %.3fs; peak RSS now %ld MB\n", g.eu.size(),
         now_sec() - tg0, peak_rss_bytes() / (1024 * 1024));

  gsb::Options opt;
  opt.k = k;
  opt.seed = seed;
  opt.pipeline_trials = trials;
  opt.root_trials = 12;
  opt.verbose = true;

  int fails = run_case(g, k, seed, opt, naive && n <= 200000);
  printf("Peak RSS: %ld MB\n", peak_rss_bytes() / (1024 * 1024));
  printf("RESULT %s\n", fails == 0 ? "PASS" : "FAIL");
  return fails ? 1 : 0;
}
