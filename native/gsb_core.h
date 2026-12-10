// gsb_core.h - self-contained high-performance balanced K-way graph partitioner.
//
// Algorithm: memory-bounded multilevel-style pipeline:
//   1. Build a compact symmetric CSR from undirected weighted edge records.
//   2. Heavy-edge random matching + compact parallel-edge merging to a small
//      coarse graph (only the current/next level are resident; the fine CSR is
//      rebuilt for the final refinement).
//   3. Multi-trial balanced coarse initialisation (LPT / random capacity /
//      graph growing) with greedy sweeps + FM-style rollback refinement.
//   4. Project the coarse labels to every fine vertex through the contraction
//      map chain.
//   5. Strong top-level refinement: repeated shuffled best-move greedy sweeps
//      plus FM rollback passes, all moves guarded by a tightened 2.8% weight
//      band (hard requirement is 3%).
//   6. Batched balance repair (greedy best-impact moves, swap fallback).
//
// The core only depends on the C++ standard library and is deterministic for
// a given seed.
#ifndef GSB_CORE_H
#define GSB_CORE_H

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <limits>
#include <queue>
#include <cstdio>
#if defined(__APPLE__) || defined(__linux__)
#include <sys/resource.h>
#endif
#include <string>
#include <vector>

namespace gsb {

using int64 = std::int64_t;
using i128 = __int128_t;

struct Options {
  int k = 4;                 // number of partitions
  std::uint64_t seed = 0x9e3779b97f4a7c15ULL;
  double imbalance = 0.03;    // hard balance tolerance (fraction of ideal weight)
  double move_tol = 0.028;   // tightened band used while refining
  int root_trials = 12;      // coarse initialisation restarts (small root)
  int fine_sweeps = 4;       // max greedy sweeps per refinement phase
  int fm_passes = 1;         // FM rollback passes per refinement phase
  int pipeline_trials = 1;   // whole pipeline restarts, keep best cut
  int coarsen_stop = 0;      // 0 => auto (max(256, 32*k))
  bool verbose = false;      // print diagnostics to stderr
};

struct Result {
  std::vector<int> label;     // length n, values in [0, k)
  int64 cut_weight = 0;       // recomputed from the input edge records
  std::vector<int64> part_weight;  // length k
  double max_deviation = 0.0;     // max |W_p - W/K| / (W/K)
  bool balanced = false;           // passes the exact 3% rational check
  int levels = 0;
  int pipeline_runs = 1;
  double solve_seconds = 0.0;
  std::string note;
};

// Type-erased integer array view. Readers are function pointers so the hot
// path stays zero-copy for numpy / array.array buffers while Python lists are
// materialised into int64 storage by the binding.
struct AnyArray {
  const void *ptr = nullptr;
  int len = 0;
  bool has = false;
  int64 (*reader)(const AnyArray &, int) = nullptr;

  int size() const { return len; }
  int64 operator[](int i) const { return reader(*this, i); }

  template <class T>
  static int64 read_typed(const AnyArray &a, int i) {
    return static_cast<int64>((static_cast<const T *>(a.ptr))[i]);
  }
  static int64 read_i64(const AnyArray &a, int i) {
    return (static_cast<const int64 *>(a.ptr))[i];
  }
  static int64 read_one(const AnyArray &, int) { return 1; }

  template <class T>
  static AnyArray typed(const T *p, int n) {
    AnyArray a;
    a.ptr = p;
    a.len = n;
    a.has = true;
    a.reader = &read_typed<T>;
    return a;
  }
  static AnyArray i64(const int64 *p, int n) {
    AnyArray a;
    a.ptr = p;
    a.len = n;
    a.has = true;
    a.reader = &read_i64;
    return a;
  }
  static AnyArray ones(int n) {
    AnyArray a;
    a.len = n;
    a.has = false;
    a.reader = &read_one;
    return a;
  }
};

class Rng {
public:
  explicit Rng(std::uint64_t seed) : state_(seed ? seed : 0x123456789abcdefULL) {}

  std::uint64_t next_u64() {
    std::uint64_t z = (state_ += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
  }

  int uniform_int(int n) {
    if (n <= 1) return 0;
    return static_cast<int>(next_u64() % static_cast<std::uint64_t>(n));
  }

  template <class T>
  void shuffle(std::vector<T> &v) {
    for (int i = static_cast<int>(v.size()) - 1; i > 0; --i) {
      int j = uniform_int(i + 1);
      T tmp = v[i];
      v[i] = v[j];
      v[j] = tmp;
    }
  }

private:
  std::uint64_t state_;
};

inline double gsb_now_seconds() {
  using namespace std::chrono;
  return duration_cast<duration<double>>(steady_clock::now().time_since_epoch()).count();
}

inline long long gsb_peak_rss_mb() {
#if defined(__APPLE__)
  struct rusage ru;
  if (getrusage(RUSAGE_SELF, &ru) == 0) return ru.ru_maxrss / (1024 * 1024);  // bytes
#elif defined(__linux__)
  struct rusage ru;
  if (getrusage(RUSAGE_SELF, &ru) == 0) return ru.ru_maxrss / 1024;            // KB
#endif
  return -1;
}

template <class W>
struct Graph {
  int n = 0;
  std::vector<int> off;       // n+1 CSR offsets into to/w
  std::vector<int> to;        // 2*arcs directed neighbour ids
  std::vector<W> w;           // 2*arcs directed weights (symmetric)
  std::vector<int64> vw;      // n vertex weights

  int arc_count() const { return static_cast<int>(to.size()); }
  int64 total_vertex_weight() const {
    int64 s = 0;
    for (int64 x : vw) s += x;
    return s;
  }
};

inline int tol_permille(double tol) {
  int t = static_cast<int>(tol * 1000.0 + 0.5);
  if (t < 0) t = 0;
  if (t > 1000) t = 1000;
  return t;
}

// Exact rational band test: |pw - total/k| <= tol * total/k.
inline bool in_band(int64 pw, int64 total, int k, int tol_perm) {
  if (k <= 0) return true;
  if (total <= 0) return true;
  i128 lhs = static_cast<i128>(pw) * 1000 * k;
  i128 lo = static_cast<i128>(1000 - tol_perm) * total;
  i128 hi = static_cast<i128>(1000 + tol_perm) * total;
  return lhs >= lo && lhs <= hi;
}

// Precomputed integer [lo, hi] weight band equivalent to in_band, so hot
// refinement loops only need 64-bit comparisons.
struct Band {
  int64 lo = 0;
  int64 hi = 0;
  bool wide = true;

  static Band make(int64 total, int k, int tol_perm) {
    Band b;
    if (k <= 0 || total <= 0) {
      b.wide = true;
      b.lo = std::numeric_limits<int64>::min();
      b.hi = std::numeric_limits<int64>::max();
      return b;
    }
    b.wide = false;
    i128 den = static_cast<i128>(1000) * k;
    i128 numer_lo = static_cast<i128>(1000 - tol_perm) * total;
    i128 numer_hi = static_cast<i128>(1000 + tol_perm) * total;
    b.lo = static_cast<int64>((numer_lo + den - 1) / den);  // ceil
    b.hi = static_cast<int64>(numer_hi / den);              // floor
    return b;
  }

  bool contains(int64 pw) const { return wide || (pw >= lo && pw <= hi); }
};

inline bool move_legal(const std::vector<int64> &pw, int p, int q, int64 wv,
                       int64 total, int k, int tol_perm) {
  int64 new_p = pw[p] - wv;
  int64 new_q = pw[q] + wv;
  return in_band(new_p, total, k, tol_perm) && in_band(new_q, total, k, tol_perm);
}

inline double max_deviation(const std::vector<int64> &pw, int64 total, int k) {
  if (k <= 0 || total <= 0) return 0.0;
  double avg = static_cast<double>(total) / static_cast<double>(k);
  double worst = 0.0;
  for (int64 x : pw) {
    double d = std::abs(static_cast<double>(x) - avg) / avg;
    if (d > worst) worst = d;
  }
  return worst;
}

template <class W, class EU, class EV, class EW, class VW>
Graph<W> build_graph(int n, int E, const EU &eu, const EV &ev, const EW &ew,
                      const VW &vw) {
  Graph<W> g;
  g.n = n;
  g.vw.resize(n);
  if (vw.size() == n && vw.has) {
    for (int i = 0; i < n; ++i) g.vw[i] = vw[i];
  } else {
    for (int i = 0; i < n; ++i) g.vw[i] = 1;
  }

  std::vector<int> deg(n, 0);
  for (int e = 0; e < E; ++e) {
    int u = static_cast<int>(eu[e]);
    int v = static_cast<int>(ev[e]);
    ++deg[u];
    ++deg[v];
  }

  g.off.assign(n + 1, 0);
  for (int i = 0; i < n; ++i) g.off[i + 1] = g.off[i] + deg[i];
  g.to.resize(static_cast<size_t>(2) * E);
  g.w.resize(static_cast<size_t>(2) * E);

  std::vector<int> cursor(g.off.begin(), g.off.end());
  for (int e = 0; e < E; ++e) {
    int u = static_cast<int>(eu[e]);
    int v = static_cast<int>(ev[e]);
    W wt = static_cast<W>(ew[e]);
    int iu = cursor[u]++;
    int iv = cursor[v]++;
    g.to[iu] = v;
    g.w[iu] = wt;
    g.to[iv] = u;
    g.w[iv] = wt;
  }
  return g;
}

// Cut of a CSR graph; each undirected edge is counted once via the u < nb
// arc convention (our CSR is symmetric).
template <class W>
int64 cut_graph(const Graph<W> &g, const std::vector<int> &label, int k) {
  (void)k;
  int64 cut = 0;
  for (int u = 0; u < g.n; ++u) {
    int lu = label[u];
    for (int e = g.off[u]; e < g.off[u + 1]; ++e) {
      int v = g.to[e];
      if (v > u && label[v] != lu) cut += static_cast<int64>(g.w[e]);
    }
  }
  return cut;
}

template <class EU, class EV, class EW>
int64 cut_from_edges(int E, const EU &eu, const EV &ev, const EW &ew,
                     const std::vector<int> &label) {
  int64 cut = 0;
  for (int e = 0; e < E; ++e) {
    int u = static_cast<int>(eu[e]);
    int v = static_cast<int>(ev[e]);
    if (label[u] != label[v]) cut += ew[e];
  }
  return cut;
}

// Compute, for vertex v, the weight of edges from v into every part.
template <class W>
void part_accumulators(const Graph<W> &g, int v,
                       const std::vector<int> &label, int k,
                       std::vector<int64> &acc) {
  std::fill(acc.begin(), acc.end(), int64(0));
  int p = label[v];
  for (int e = g.off[v]; e < g.off[v + 1]; ++e) {
    int u = g.to[e];
    if (u == v) continue;  // self loop never affects a move
    acc[label[u]] += static_cast<int64>(g.w[e]);
  }
  (void)p;
}

// Best legal move for v: maximises cut reduction acc[q]-acc[p].
template <class W>
int best_legal_move(const Graph<W> &g, int v,
                    const std::vector<int> &label,
                     const std::vector<int64> &pw, int k, const Band &band,
                     std::vector<int64> &acc, int &best_q,
                    int64 &best_gain) {
  part_accumulators(g, v, label, k, acc);
  int p = label[v];
  int64 to_p = acc[p];
  best_q = -1;
  best_gain = std::numeric_limits<int64>::min();
  int64 wv = g.vw[v];
  bool source_ok = band.contains(pw[p] - wv);
  for (int q = 0; q < k; ++q) {
    if (q == p) continue;
    if (!source_ok) continue;
    if (!band.contains(pw[q] + wv)) continue;
    int64 gain = acc[q] - to_p;
    if (gain > best_gain || (gain == best_gain && (best_q < 0 || q < best_q))) {
      best_gain = gain;
      best_q = q;
    }
  }
  return p;
}

// Repeated shuffled best-improvement sweeps with immediate moves.
template <class W>
void greedy_sweeps(const Graph<W> &g, std::vector<int> &label, Options &opt,
                   Rng &rng, int max_sweeps) {
  int k = opt.k;
  int n = g.n;
  int64 total = g.total_vertex_weight();
  int tol = tol_permille(opt.move_tol);
  Band band = Band::make(total, k, tol);
  std::vector<int64> pw(k, 0);
  for (int v = 0; v < n; ++v) pw[label[v]] += g.vw[v];
  std::vector<int> order(n);
  for (int i = 0; i < n; ++i) order[i] = i;
  std::vector<int64> acc(k);

  int used_sweeps = 0;
  int64 total_moves = 0;
  for (int sweep = 0; sweep < max_sweeps; ++sweep) {
    ++used_sweeps;
    // Natural id order keeps CSR adjacency segments streaming for the hardware
    // prefetcher; sweep diversity is provided by the FM/swap phases and the
    // coarse initialisation.
    (void)rng;
    bool moved = false;
    for (int idx = 0; idx < n; ++idx) {
      int v = order[idx];
      int q;
      int64 gain;
      int p = best_legal_move(g, v, label, pw, k, band, acc, q, gain);
      if (q < 0 || gain <= 0) continue;
      int64 wv = g.vw[v];
      label[v] = q;
      pw[p] -= wv;
      pw[q] += wv;
      moved = true;
      ++total_moves;
    }
    if (!moved) break;
  }
  if (opt.verbose && g.n >= 20000)
    std::fprintf(stderr, "  [gsb] greedy n=%d cap=%d used=%d moves=%lld\n",
                 g.n, max_sweeps, used_sweeps, (long long)total_moves);
}

struct FmMove {
  int v;
  int old_p;
  int new_p;
  int64 wv;
};

// One FM-style pass: each vertex is moved at most once (its current best legal
// move is recomputed), and the pass rolls back to the best visited prefix.
// When gain_ordered is true the walk order is sorted by initial best gain
// (extra scan + sort, used on small coarse graphs); otherwise natural id order
// is used (cache friendly, used on the fine graph). Returns true if a prefix
// was accepted (state changed).
template <class W>
bool fm_pass(const Graph<W> &g, std::vector<int> &label, Options &opt, Rng &rng,
             bool gain_ordered = true) {
  (void)rng;
  int k = opt.k;
  int n = g.n;
  int64 total = g.total_vertex_weight();
  int tol = tol_permille(opt.move_tol);
  Band band = Band::make(total, k, tol);
  std::vector<int64> pw(k, 0);
  for (int v = 0; v < n; ++v) pw[label[v]] += g.vw[v];

  std::vector<int> order(n);
  std::vector<int64> acc(k);
  for (int v = 0; v < n; ++v) order[v] = v;
  if (gain_ordered) {
    std::vector<int64> gain(n, 0);
    for (int v = 0; v < n; ++v) {
      part_accumulators(g, v, label, k, acc);
      int p = label[v];
      int64 best = std::numeric_limits<int64>::min();
      for (int q = 0; q < k; ++q) {
        if (q == p) continue;
        best = std::max(best, acc[q] - acc[p]);
      }
      gain[v] = (best == std::numeric_limits<int64>::min()) ? 0 : best;
    }
    std::sort(order.begin(), order.end(), [&](int a, int b) {
      if (gain[a] != gain[b]) return gain[a] > gain[b];
      return a < b;
    });
  }

  std::vector<char> locked(n, 0);
  std::vector<FmMove> log;
  log.reserve(n);
  int64 cur_cut = cut_graph(g, label, k);
  int64 best_cut = cur_cut;
  size_t best_len = 0;

  for (int v : order) {
    if (locked[v]) continue;
    int q;
    int64 gcur;
    int p = best_legal_move(g, v, label, pw, k, band, acc, q, gcur);
    if (q < 0) {
      locked[v] = 1;
      continue;
    }
    int64 wv = g.vw[v];
    label[v] = q;
    pw[p] -= wv;
    pw[q] += wv;
    locked[v] = 1;
    log.push_back({v, p, q, wv});
    cur_cut -= gcur;
    if (cur_cut < best_cut) {
      best_cut = cur_cut;
      best_len = log.size();
    }
  }

  for (size_t i = log.size(); i > best_len; --i) {
    const FmMove &m = log[i - 1];
    label[m.v] = m.old_p;
    pw[m.old_p] += m.wv;
    pw[m.new_p] -= m.wv;
  }
  return best_len > 0;
}

template <class W>
void refine(const Graph<W> &g, std::vector<int> &label, Options &opt, Rng &rng,
            int sweep_cap, int fm_count, bool fast = false) {
  const double t0 = gsb_now_seconds();
  greedy_sweeps(g, label, opt, rng, sweep_cap);
  double t_greedy = gsb_now_seconds();
  for (int f = 0; f < fm_count; ++f) {
    bool changed = fm_pass(g, label, opt, rng, !fast);
    greedy_sweeps(g, label, opt, rng, fast ? 2 : 3);
    if (!changed) break;
  }
  double t_fm = gsb_now_seconds();
  if (!fast) greedy_sweeps(g, label, opt, rng, 4);
  long long swap_budget =
      fast ? std::min<long long>(20'000LL,
                                  std::max<long long>(2'000LL,
                                                      static_cast<long long>(g.n)))
           : std::min<long long>(80'000LL,
                                 std::max<long long>(6'000LL,
                                                     static_cast<long long>(g.n) * 2));
  swap_polish(g, label, opt, rng, swap_budget);
  greedy_sweeps(g, label, opt, rng, 1);
  if (opt.verbose && g.n >= 20000) {
    std::fprintf(stderr,
                 "  [gsb] refine n=%d arcs=%d greedy=%.3f fm=%.3f swap+settle=%.3f\n",
                 g.n, g.arc_count(), t_greedy - t0, t_fm - t_greedy,
                 gsb_now_seconds() - t_fm);
  }
}

// Exact weight of the edge between v and u (0 when absent).
template <class W>
int64 edge_weight_between(const Graph<W> &g, int v, int u) {
  for (int e = g.off[v]; e < g.off[v + 1]; ++e) {
    if (g.to[e] == u) return static_cast<int64>(g.w[e]);
  }
  return 0;
}

// Randomised pairwise-exchange polish. A swap preserves (or, for non-uniform
// vertex weights, is checked against) the balance band and can escape the
// single-move local optimum (e.g. exchanging a heavy leaf with a light leaf
// around a skew hub). Proposals are evaluated exactly.
template <class W>
void swap_polish(const Graph<W> &g, std::vector<int> &label, Options &opt,
                 Rng &rng, long long budget) {
  int k = opt.k;
  int n = g.n;
  if (k < 2 || n < 2 || budget <= 0) return;
  int64 total = g.total_vertex_weight();
  int tol = tol_permille(opt.move_tol);
  Band band = Band::make(total, k, tol);
  std::vector<int64> pw(k, 0);
  for (int v = 0; v < n; ++v) pw[label[v]] += g.vw[v];
  std::vector<std::vector<int>> members(k);
  std::vector<int64> acc_v(k), acc_u(k);

  long long used = 0;
  for (int round = 0; round < 6 && used < budget; ++round) {
    for (int p = 0; p < k; ++p) members[p].clear();
    for (int v = 0; v < n; ++v) members[label[v]].push_back(v);
    bool any = false;
    long long round_budget = (budget - used) / (6 - round) + 1;
    for (long long it = 0; it < round_budget && used < budget; ++it, ++used) {
      int v = rng.uniform_int(n);
      int p = label[v];
      int q = rng.uniform_int(k);
      if (q == p || members[q].empty()) continue;
      int u = members[q][rng.uniform_int(static_cast<int>(members[q].size()))];
      if (label[u] != q || u == v) continue;

      std::fill(acc_v.begin(), acc_v.end(), int64(0));
      int64 w_vu = 0;
      for (int e = g.off[v]; e < g.off[v + 1]; ++e) {
        int x = g.to[e];
        if (x == v) continue;
        acc_v[label[x]] += static_cast<int64>(g.w[e]);
        if (x == u) w_vu += static_cast<int64>(g.w[e]);
      }
      part_accumulators(g, u, label, k, acc_u);
      int64 gain = (acc_v[q] - acc_v[p]) + (acc_u[p] - acc_u[q]) - 2 * w_vu;
      if (gain <= 0) continue;

      int64 wv = g.vw[v];
      int64 wu = g.vw[u];
      int64 np = pw[p] - wv + wu;
      int64 nq = pw[q] - wu + wv;
      if (!band.contains(np) || !band.contains(nq)) continue;

      label[v] = q;
      label[u] = p;
      pw[p] = np;
      pw[q] = nq;
      any = true;
    }
    if (!any) break;
  }
}

// Guarantee the final hard band. Normally a no-op because every refinement
// move already respects the tighter move_tol. Batched best-move repair with a
// swap fallback for blocking weight configurations.
template <class W>
bool balance_repair(const Graph<W> &g, std::vector<int> &label, Options &opt,
                    double tol_fraction) {
  int k = opt.k;
  int n = g.n;
  int64 total = g.total_vertex_weight();
  int tol = tol_permille(tol_fraction);
  std::vector<int64> pw(k, 0);
  for (int v = 0; v < n; ++v) pw[label[v]] += g.vw[v];
  if (total <= 0) return true;

  auto balanced_now = [&]() {
    for (int p = 0; p < k; ++p)
      if (!in_band(pw[p], total, k, tol)) return false;
    return true;
  };
  if (balanced_now()) return true;

  std::vector<int64> acc(k);
  Band repair_band = Band::make(total, k, tol);
  for (int round = 0; round < 6; ++round) {
    if (balanced_now()) return true;
    if (opt.verbose) {
      int64 mn = pw[0], mx = pw[0];
      for (int p = 1; p < k; ++p) { mn = std::min(mn, pw[p]); mx = std::max(mx, pw[p]); }
      std::fprintf(stderr, "  [repair] round %d tol=%d pw range [%lld,%lld] avg=%.1f\n",
                   round, tol, (long long)mn, (long long)mx,
                   double(total) / k);
    }
    std::vector<std::vector<int>> members(k);
    for (int v = 0; v < n; ++v) members[label[v]].push_back(v);

    struct Cand {
      int64 gain;
      int v, p, q;
    };
    std::vector<Cand> cands;
    cands.reserve(n);
    for (int p = 0; p < k; ++p) {
      for (int v : members[p]) {
        int q;
        int64 gain;
        best_legal_move(g, v, label, pw, k, repair_band, acc, q, gain);
        if (q >= 0) cands.push_back({gain, v, p, q});
      }
    }
    std::sort(cands.begin(), cands.end(), [](const Cand &a, const Cand &b) {
      if (a.gain != b.gain) return a.gain > b.gain;
      if (a.v != b.v) return a.v < b.v;
      return a.q < b.q;
    });
    bool applied = false;
    for (const Cand &c : cands) {
      if (label[c.v] != c.p) continue;
      if (!move_legal(pw, c.p, c.q, g.vw[c.v], total, k, tol)) continue;
      label[c.v] = c.q;
      pw[c.p] -= g.vw[c.v];
      pw[c.q] += g.vw[c.v];
      applied = true;
    }
    if (opt.verbose)
      std::fprintf(stderr, "  [repair] candidates=%zu applied_batch=%d\n", cands.size(),
                   (int)applied);
    if (applied) continue;

    // Swap fallback between an overweight and an underweight part.
    bool swapped = false;
    for (int p = 0; p < k && !swapped; ++p) {
      if (in_band(pw[p], total, k, tol)) continue;
      for (int q = 0; q < k && !swapped; ++q) {
        if (q == p || in_band(pw[q], total, k, tol)) continue;
        // p and q are both outside the band; only consider opposing signs.
        double avg = static_cast<double>(total) / k;
        bool p_over = static_cast<double>(pw[p]) > avg;
        bool q_under = static_cast<double>(pw[q]) < avg;
        if (!(p_over && q_under)) continue;
        const auto &mp = members[p];
        const auto &mq = members[q];
        int budget = 200000;
        for (int vi = 0; vi < static_cast<int>(mp.size()) && budget > 0 && !swapped; ++vi) {
          int v = mp[vi];
          int64 wv = g.vw[v];
          for (int ui = 0; ui < static_cast<int>(mq.size()) && budget > 0; ++ui, --budget) {
            int u = mq[ui];
            int64 wu = g.vw[u];
            int64 np = pw[p] - wv + wu;
            int64 nq = pw[q] - wu + wv;
            if (in_band(np, total, k, tol) && in_band(nq, total, k, tol)) {
              label[v] = q;
              label[u] = p;
              pw[p] = np;
              pw[q] = nq;
              swapped = true;
              break;
            }
          }
        }
      }
    }
    if (!swapped) break;
  }
  return balanced_now();
}

// Violation-driven balance bootstrap. Unlike band-gated refinement moves,
// these moves are allowed while the state is still far from the band (e.g. a
// projection of a skewed coarse partition). Each round scans the vertices of
// overweight parts once, keeps the best cut-gain move per vertex, and applies
// the sorted batch only while source stays above and destination below the
// ideal weight. Converges in a handful of rounds for fine-grained weights.
template <class W>
bool balance_bootstrap(const Graph<W> &g, std::vector<int> &label, Options &opt,
                       Rng &rng, double target_tol) {
  (void)rng;
  int k = opt.k;
  int n = g.n;
  int64 total = g.total_vertex_weight();
  if (total <= 0 || k <= 1) return true;
  int target_tp = tol_permille(target_tol);
  double avg = static_cast<double>(total) / static_cast<double>(k);

  std::vector<int64> pw(k, 0);
  for (int v = 0; v < n; ++v) pw[label[v]] += g.vw[v];
  std::vector<int64> acc(k);

  for (int round = 0; round < 64; ++round) {
    if (round > 0 &&
        [&]() {
          for (int p = 0; p < k; ++p)
            if (!in_band(pw[p], total, k, target_tp)) return false;
          return true;
        }()) {
      return true;
    }

    std::vector<int> over, under;
    for (int p = 0; p < k; ++p) {
      if (static_cast<double>(pw[p]) > avg) over.push_back(p);
      else if (static_cast<double>(pw[p]) < avg) under.push_back(p);
    }
    if (over.empty() || under.empty()) {
      // Only possible when weights are extremely coarse; relax to the hard band.
      bool ok = true;
      for (int p = 0; p < k; ++p)
        if (!in_band(pw[p], total, k, tol_permille(opt.imbalance))) ok = false;
      return ok;
    }

    std::vector<std::vector<int>> members(k);
    for (int v = 0; v < n; ++v) members[label[v]].push_back(v);

    struct Cand {
      int64 gain;
      int v, p, q;
    };
    std::vector<Cand> cands;
    cands.reserve(n);
    for (int p : over) {
      for (int v : members[p]) {
        part_accumulators(g, v, label, k, acc);
        int64 to_p = acc[p];
        int best_q = -1;
        int64 best_gain = std::numeric_limits<int64>::min();
        for (int q : under) {
          int64 gain = acc[q] - to_p;
          if (gain > best_gain) { best_gain = gain; best_q = q; }
        }
        if (best_q >= 0) cands.push_back({best_gain, v, p, best_q});
      }
    }
    std::sort(cands.begin(), cands.end(), [](const Cand &a, const Cand &b) {
      if (a.gain != b.gain) return a.gain > b.gain;
      if (a.v != b.v) return a.v < b.v;
      return a.q < b.q;
    });

    bool applied = false;
    for (const Cand &c : cands) {
      if (label[c.v] != c.p) continue;
      if (static_cast<double>(pw[c.p]) <= avg) continue;
      if (static_cast<double>(pw[c.q]) >= avg) continue;
      label[c.v] = c.q;
      pw[c.p] -= g.vw[c.v];
      pw[c.q] += g.vw[c.v];
      applied = true;
    }
    if (!applied) break;
  }

  for (int p = 0; p < k; ++p)
    if (!in_band(pw[p], total, k, target_tp)) return false;
  return true;
}

// ---------- Coarsening ----------

template <class W, class CW = int64>
struct CoarseResult {
  Graph<CW> g;
  std::vector<int> map;  // fine vertex -> coarse vertex
};

// Heavy-edge matching followed by compact coarse CSR construction with
// parallel-edge merging (weights summed).
template <class W, class CW = int64>
CoarseResult<W, CW> coarsen(const Graph<W> &g, Rng &rng) {
  int n = g.n;
  (void)rng;  // natural-order heavy matching is cache-friendly and deterministic

  std::vector<int> mate(n, -1);
  for (int v = 0; v < n; ++v) {
    if (mate[v] != -1) continue;
    int best_u = -1;
    int64 best_w = -1;
    for (int e = g.off[v]; e < g.off[v + 1]; ++e) {
      int u = g.to[e];
      if (u == v || mate[u] != -1) continue;
      int64 wt = static_cast<int64>(g.w[e]);
      if (wt > best_w || (wt == best_w && (best_u < 0 || u < best_u))) {
        best_w = wt;
        best_u = u;
      }
    }
    if (best_u >= 0) {
      mate[v] = best_u;
      mate[best_u] = v;
    }
  }

  std::vector<int> cid(n, -1);
  int nc = 0;
  for (int v = 0; v < n; ++v) {
    if (cid[v] != -1) continue;
    cid[v] = nc;
    if (mate[v] != -1) cid[mate[v]] = nc;
    ++nc;
  }

  std::vector<int> head(nc, -1);
  std::vector<int> nxt(n);
  for (int v = 0; v < n; ++v) {
    int c = cid[v];
    nxt[v] = head[c];
    head[c] = v;
  }

  Graph<CW> c;
  c.n = nc;
  c.vw.assign(nc, 0);
  for (int v = 0; v < n; ++v) c.vw[cid[v]] += g.vw[v];

  std::vector<int> mark(nc, 0);
  int tag = 0;
  std::vector<int> deg_c(nc, 0);
  for (int cc = 0; cc < nc; ++cc) {
    ++tag;
    for (int v = head[cc]; v != -1; v = nxt[v]) {
      for (int e = g.off[v]; e < g.off[v + 1]; ++e) {
        int d = cid[g.to[e]];
        if (d == cc) continue;
        if (mark[d] != tag) {
          mark[d] = tag;
          ++deg_c[cc];
        }
      }
    }
  }

  c.off.assign(nc + 1, 0);
  for (int i = 0; i < nc; ++i) c.off[i + 1] = c.off[i] + deg_c[i];
  int arcs = c.off[nc];
  c.to.resize(arcs);
  c.w.resize(arcs);

  std::vector<int> cursor(c.off.begin(), c.off.end());
  std::vector<int> loc(nc, -1);
  std::fill(mark.begin(), mark.end(), 0);
  tag = 0;
  for (int cc = 0; cc < nc; ++cc) {
    ++tag;
    for (int v = head[cc]; v != -1; v = nxt[v]) {
      for (int e = g.off[v]; e < g.off[v + 1]; ++e) {
        int d = cid[g.to[e]];
        if (d == cc) continue;
        if (mark[d] != tag) {
          mark[d] = tag;
          int idx = cursor[cc]++;
          c.to[idx] = d;
          c.w[idx] = 0;
          loc[d] = idx;
        }
        int64 merged = static_cast<int64>(c.w[loc[d]]) +
                        static_cast<int64>(g.w[e]);
        c.w[loc[d]] = static_cast<CW>(merged);
      }
    }
  }

  CoarseResult<W, CW> out;
  out.g = std::move(c);
  out.map = std::move(cid);
  return out;
}

// ---------- Coarse initial partition ----------

template <class W>
std::vector<int> init_lpt(const Graph<W> &g, int k, Rng &rng) {
  (void)rng;
  int n = g.n;
  std::vector<int> ord(n);
  for (int i = 0; i < n; ++i) ord[i] = i;
  std::sort(ord.begin(), ord.end(), [&](int a, int b) {
    if (g.vw[a] != g.vw[b]) return g.vw[a] > g.vw[b];
    return a < b;
  });
  std::vector<int> label(n, 0);
  std::vector<int64> pw(k, 0);
  for (int v : ord) {
    int q = 0;
    for (int p = 1; p < k; ++p)
      if (pw[p] < pw[q]) q = p;
    label[v] = q;
    pw[q] += g.vw[v];
  }
  return label;
}

template <class W>
std::vector<int> init_random_balanced(const Graph<W> &g, int k,
                                      double move_tol, Rng &rng) {
  int n = g.n;
  int64 total = g.total_vertex_weight();
  int tol = tol_permille(move_tol);
  std::vector<int> ord(n);
  for (int i = 0; i < n; ++i) ord[i] = i;
  rng.shuffle(ord);
  std::vector<int> label(n, 0);
  std::vector<int64> pw(k, 0);
  for (int v : ord) {
    int64 wv = g.vw[v];
    int best = -1;
    int64 best_pw = std::numeric_limits<int64>::max();
    for (int q = 0; q < k; ++q) {
      if (in_band(pw[q] + wv, total, k, tol) && pw[q] < best_pw) {
        best_pw = pw[q];
        best = q;
      }
    }
    if (best < 0) {
      for (int q = 0; q < k; ++q)
        if (pw[q] < best_pw) { best_pw = pw[q]; best = q; }
    }
    label[v] = best;
    pw[best] += wv;
  }
  return label;
}

template <class W>
std::vector<int> init_growing(const Graph<W> &g, int k, double move_tol,
                              Rng &rng) {
  int n = g.n;
  int64 total = g.total_vertex_weight();
  int tol = tol_permille(move_tol);
  // Construction is incremental from an empty part: gate only the upper
  // capacity so growth can climb from zero toward the ideal weight. Requiring
  // every intermediate state to already lie inside the narrow band would
  // deadlock growth (especially with coarse/integer weights).
  int64 cap_hi = Band::make(total, k, tol).hi;
  std::vector<int> ord(n);
  for (int i = 0; i < n; ++i) ord[i] = i;
  rng.shuffle(ord);

  std::vector<int> label(n, -1);
  std::vector<char> assigned(n, 0);
  std::vector<int64> pw(k, 0);
  std::vector<int64> conn(n, 0);

  struct Node {
    int64 w;
    int v;
    bool operator<(const Node &o) const {
      if (w != o.w) return w < o.w;  // max heap by w
      return v < o.v;                 // tie: larger v first
    }
  };

  for (int p = 0; p < k; ++p) {
    int seed = -1;
    for (int v : ord) {
      if (!assigned[v]) { seed = v; break; }
    }
    if (seed < 0) break;

    std::priority_queue<Node> heap;
    std::fill(conn.begin(), conn.end(), int64(0));
    label[seed] = p;
    assigned[seed] = 1;
    pw[p] += g.vw[seed];
    for (int e = g.off[seed]; e < g.off[seed + 1]; ++e) {
      int u = g.to[e];
      if (!assigned[u]) {
        conn[u] += static_cast<int64>(g.w[e]);
        heap.push({conn[u], u});
      }
    }

    while (!heap.empty()) {
      Node cur = heap.top();
      heap.pop();
      int v = cur.v;
      if (assigned[v] || cur.w < conn[v]) continue;
      int64 wv = g.vw[v];
      if (pw[p] + wv > cap_hi) continue;
      label[v] = p;
      assigned[v] = 1;
      pw[p] += wv;
      if (pw[p] * k >= total) break;
      for (int e = g.off[v]; e < g.off[v + 1]; ++e) {
        int u = g.to[e];
        if (!assigned[u]) {
          conn[u] += static_cast<int64>(g.w[e]);
          heap.push({conn[u], u});
        }
      }
    }
  }

  // Assign leftovers to the currently lightest part.
  for (int v = 0; v < n; ++v) {
    if (label[v] >= 0) continue;
    int q = 0;
    for (int p = 1; p < k; ++p)
      if (pw[p] < pw[q]) q = p;
    label[v] = q;
    pw[q] += g.vw[v];
  }
  return label;
}

template <class W>
std::vector<int> partition_root(const Graph<W> &g, Options &opt, Rng &base_rng,
                                int64 &best_cut_out) {
  int k = opt.k;
  int n = g.n;
  int trials = opt.root_trials;
  if (n > 8000) trials = std::min(trials, 2);
  int sweep_cap = (n <= 4000) ? 12 : 5;
  int fm_count = (n <= 4000) ? 3 : 1;

  std::vector<int> best;
  int64 best_cut = std::numeric_limits<int64>::max();
  for (int t = 0; t < trials; ++t) {
    Rng rng(base_rng.next_u64() ^ static_cast<std::uint64_t>(t * 0x9e3779b1ULL));
    std::vector<int> label;
    int kind = t % 3;
    if (kind == 0) label = init_lpt(g, k, rng);
    else if (kind == 1) label = init_random_balanced(g, k, opt.move_tol, rng);
    else label = init_growing(g, k, opt.move_tol, rng);

    refine(g, label, opt, rng, sweep_cap, fm_count);
    balance_repair(g, label, opt, opt.imbalance);
    int64 cut = cut_graph(g, label, k);
    if (cut < best_cut) {
      best_cut = cut;
      best = label;
    }
  }
  best_cut_out = best_cut;
  return best;
}

// One full pipeline run for a fixed fine-graph weight type.
template <class FW, class CW, class EU, class EV, class EW, class VW>
Result pipeline_once(int n, int E, const EU &eu, const EV &ev, const EW &ew,
                      const VW &vw, const Options &opt, std::uint64_t seed) {
  Result res;
  Rng rng(seed);
  const double t_all = gsb_now_seconds();
  double t_stage = t_all;
  auto stage_log = [&](const char *name) {
    if (opt.verbose) {
      double now = gsb_now_seconds();
      std::fprintf(stderr,
                   "  [gsb] %-18s %7.3fs (total %7.3fs) rss=%lldMB\n", name,
                   now - t_stage, now - t_all, gsb_peak_rss_mb());
      t_stage = now;
    }
  };

  Graph<FW> g0 = build_graph<FW>(n, E, eu, ev, ew, vw);
  stage_log("build_csr");
  int stop_n = opt.coarsen_stop > 0 ? opt.coarsen_stop
                                    : std::max(256, 32 * opt.k);

  std::vector<std::vector<int>> maps;
  std::vector<int> label;
  Graph<FW> direct_holder;
  Graph<CW> root_holder;
  const Graph<CW> *root = nullptr;

  CoarseResult<FW, CW> c1 = coarsen<FW, CW>(g0, rng);
  if (opt.verbose)
    std::fprintf(stderr, "  [gsb] coarsen L0 n=%d arcs=%d -> n=%d arcs=%d\n",
                 g0.n, g0.arc_count(), c1.g.n, c1.g.arc_count());
  stage_log("coarsen L0");
  bool ineffective = c1.g.n >= static_cast<int>(static_cast<double>(n) * 0.985);
  if (ineffective) {
    direct_holder = std::move(g0);
    int64 root_cut;
    label = partition_root(direct_holder, const_cast<Options &>(opt), rng,
                           root_cut);
    stage_log("root_partition(direct)");
    {
      Rng br(rng.next_u64() ^ 0x123456789abcdef0ULL);
      balance_bootstrap(direct_holder, label, const_cast<Options &>(opt), br, 0.01);
    }
    greedy_sweeps(direct_holder, label, const_cast<Options &>(opt), rng, 3);
    balance_repair(direct_holder, label, const_cast<Options &>(opt), 0.029);
    stage_log("direct balance+refine");
    res.levels = 1;
  } else {
    maps.push_back(std::move(c1.map));
    root_holder = std::move(c1.g);
    g0 = Graph<FW>();  // release the fine CSR while the coarse chain runs

    int level = 1;
    while (root_holder.n > stop_n) {
      Rng cr(rng.next_u64());
      CoarseResult<CW, CW> cn = coarsen<CW, CW>(root_holder, cr);
      if (opt.verbose)
        std::fprintf(stderr,
                     "  [gsb] coarsen L%d n=%d arcs=%d -> n=%d arcs=%d\n", level,
                     root_holder.n, root_holder.arc_count(), cn.g.n,
                     cn.g.arc_count());
      ++level;
      if (cn.g.n >= static_cast<int>(
              static_cast<double>(root_holder.n) * 0.985)) {
        break;  // contraction stalled; current graph is the root
      }
      maps.push_back(std::move(cn.map));
      root_holder = std::move(cn.g);
    }
    stage_log("coarsen chain");
    root = &root_holder;
    res.levels = static_cast<int>(maps.size()) + 1;

    int64 root_cut;
    label = partition_root(*root, const_cast<Options &>(opt), rng, root_cut);
    stage_log("root partition");

    // Compose the contraction map chain: fine vertex -> root vertex.
    std::vector<int> fine_label(n);
    for (int v = 0; v < n; ++v) {
      int c = v;
      for (const auto &m : maps) c = m[c];
      fine_label[v] = label[c];
    }

    Graph<FW> gfine = build_graph<FW>(n, E, eu, ev, ew, vw);
    stage_log("rebuild fine csr");
    {
      Rng br(rng.next_u64() ^ 0x123456789abcdef0ULL);
      balance_bootstrap(gfine, fine_label, const_cast<Options &>(opt), br, 0.01);
    }
    stage_log("balance bootstrap");
    Rng fr(rng.next_u64() ^ 0xabcdef123456789ULL);
    refine(gfine, fine_label, const_cast<Options &>(opt), fr,
           opt.fine_sweeps, opt.fm_passes, /*fast=*/true);
    stage_log("fine refine");
    if (opt.verbose) {
      std::vector<int64> dbg_pw(opt.k, 0);
      for (int v = 0; v < n; ++v) dbg_pw[fine_label[v]] += gfine.vw[v];
      int64 dmn = dbg_pw[0], dmx = dbg_pw[0];
      for (int p = 1; p < opt.k; ++p) { dmn = std::min(dmn, dbg_pw[p]); dmx = std::max(dmx, dbg_pw[p]); }
      std::fprintf(stderr, "  [gsb] post-refine pw range [%lld,%lld]\n",
                   (long long)dmn, (long long)dmx);
    }
    balance_repair(gfine, fine_label, const_cast<Options &>(opt), 0.029);
    stage_log("final repair");
    if (opt.verbose) {
      std::vector<int64> dbg_pw(opt.k, 0);
      for (int v = 0; v < n; ++v) dbg_pw[fine_label[v]] += gfine.vw[v];
      int64 dmn = dbg_pw[0], dmx = dbg_pw[0];
      for (int p = 1; p < opt.k; ++p) { dmn = std::min(dmn, dbg_pw[p]); dmx = std::max(dmx, dbg_pw[p]); }
      std::fprintf(stderr, "  [gsb] post-repair pw range [%lld,%lld]\n",
                   (long long)dmn, (long long)dmx);
    }
    label = std::move(fine_label);
  }
  res.solve_seconds = gsb_now_seconds() - t_all;

  res.label = std::move(label);
  res.cut_weight = cut_from_edges(E, eu, ev, ew, res.label);
  res.part_weight.assign(opt.k, 0);
  const auto &vwref = vw;
  for (int v = 0; v < n; ++v) {
    int p = res.label[v];
    int64 w = (vw.size() == n && vw.has) ? vwref[v] : int64(1);
    if (p >= 0 && p < opt.k) res.part_weight[p] += w;
  }
  int64 total = 0;
  for (int64 w : res.part_weight) total += w;
  res.max_deviation = max_deviation(res.part_weight, total, opt.k);
  int tol30 = tol_permille(0.03);
  res.balanced = true;
  for (int p = 0; p < opt.k; ++p)
    if (!in_band(res.part_weight[p], total, opt.k, tol30)) res.balanced = false;
  return res;
}

// Public entry: scans weight range to pick the compact CSR weight type, then
// runs one or more pipeline trials and keeps the best feasible result.
inline Result partition_edges(int n, int E, const AnyArray &eu,
                              const AnyArray &ev, const AnyArray &ew,
                              const AnyArray &vw, const Options &opt) {
  Options use = opt;
  if (use.k < 1) use.k = 1;
  if (n < 0 || E < 0) return Result();

  bool fits32 = true;
  i128 weight_sum = 0;
  for (int e = 0; e < E; ++e) {
    int64 w = ew[e];
    weight_sum += w;
    if (w < 0 || w > static_cast<int64>(std::numeric_limits<int32_t>::max())) {
      fits32 = false;
      break;
    }
  }
  // Merged coarse arc weights are subset sums of input edge weights; when the
  // total fits int32 the coarse CSR can use 32-bit weights to halve memory.
  bool coarse32 = fits32 && weight_sum <= static_cast<i128>(
                                      std::numeric_limits<int32_t>::max());

  Result best;
  bool have = false;
  int trials = std::max(1, use.pipeline_trials);
  for (int t = 0; t < trials; ++t) {
    Options to = use;
    std::uint64_t seed = use.seed + static_cast<std::uint64_t>(t) *
                                      0x9e3779b97f4a7c15ULL;
    Result r;
    if (fits32) {
      if (coarse32)
        r = pipeline_once<int32_t, int32_t>(n, E, eu, ev, ew, vw, to, seed);
      else
        r = pipeline_once<int32_t, int64_t>(n, E, eu, ev, ew, vw, to, seed);
    } else {
      r = pipeline_once<int64_t, int64_t>(n, E, eu, ev, ew, vw, to, seed);
    }
    r.pipeline_runs = trials;
    if (!have || (r.balanced && !best.balanced) ||
        (r.balanced == best.balanced && r.cut_weight < best.cut_weight)) {
      best = std::move(r);
      have = true;
    }
  }
  return best;
}

// Convenience checker matching the documented 3% rule.
inline bool check_balance_labels(const std::vector<int> &label,
                                 const AnyArray &vw, int k, double tol) {
  int n = static_cast<int>(label.size());
  std::vector<int64> pw(k, 0);
  for (int v = 0; v < n; ++v) {
    int64 w = (vw.size() == n && vw.has) ? vw[v] : int64(1);
    if (label[v] >= 0 && label[v] < k) pw[label[v]] += w;
  }
  int64 total = 0;
  for (int64 x : pw) total += x;
  int tp = tol_permille(tol);
  for (int p = 0; p < k; ++p)
    if (!in_band(pw[p], total, k, tp)) return false;
  return true;
}

}  // namespace gsb

#endif  // GSB_CORE_H
