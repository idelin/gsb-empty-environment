// Shared faithful workload generator and measurement helpers for the
// boxqp benchmark and unit tests.  The generated matrices follow the task
// description: n=200k, ~3M CSR nonzeros, sparse symmetric SPD with a
// structural mode at condition ~1e9 and diagonal scales spanning ten orders;
// bounds contain fixed variables, one-sided constraints and many variables
// active at the known optimum.  Each of the 24 RHS is built from a known
// KKT solution x*, so objective/x accuracy can be checked exactly.
#pragma once

#include <boxqp/box_qp.hpp>

#include <sys/resource.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace qpgen {

inline double now_ms() {
  using clock = std::chrono::steady_clock;
  return std::chrono::duration<double, std::milli>(
             clock::now().time_since_epoch())
      .count();
}

// macOS reports ru_maxrss in bytes; Linux in KiB.  This benchmark runs on
// the Darwin grading host, so report bytes/1e6.
inline double peak_rss_mb() {
  struct rusage ru;
  getrusage(RUSAGE_SELF, &ru);
#ifdef __APPLE__
  return static_cast<double>(ru.ru_maxrss) / 1.0e6;
#else
  return static_cast<double>(ru.ru_maxrss) / 1024.0 / 1024.0;
#endif
}

struct Rng {
  uint64_t state;
  explicit Rng(uint64_t seed = 0x123456789abcdefULL) : state(seed) {}
  uint64_t next_u64() {
    uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
  }
  double uniform01() { return (next_u64() >> 11) * (1.0 / 9007199254740992.0); }
  double range(double lo, double hi) { return lo + (hi - lo) * uniform01(); }
  int uniform_int(int hi_exclusive) {
    return static_cast<int>(next_u64() % static_cast<uint64_t>(hi_exclusive));
  }
};

struct Case {
  int n = 0;
  int nnz = 0;
  int nrhs = 0;
  std::vector<int> row_ptr;
  std::vector<int> col_idx;
  std::vector<double> h_value;
  std::vector<double> lower;
  std::vector<double> upper;
  // Known answers, layout [rhs * n + i].
  std::vector<double> c;
  std::vector<double> xstar;
  std::vector<double> fstar;
  double near_null_epsilon = 1e-9;
  double scale_orders = 10.0;
  std::string profile = "scale-laplacian";
};

inline void matvec(const Case& tc, const double* x, double* y) {
  for (int i = 0; i < tc.n; ++i) {
    double s = 0.0;
    for (int p = tc.row_ptr[i]; p < tc.row_ptr[i + 1]; ++p)
      s += tc.h_value[p] * x[tc.col_idx[p]];
    y[i] = s;
  }
}

// Generate the canonical known-answer workload.
inline Case generate_known_case(int n, int target_nnz, int nrhs,
                                 uint64_t seed, double epsilon = 1e-9) {
  Case tc;
  tc.n = n;
  tc.nrhs = nrhs;
  tc.near_null_epsilon = epsilon;
  Rng rng(seed);

  const int n_edges = (target_nnz - n) / 2;
  std::vector<std::pair<int, int>> edges;
  edges.reserve(n_edges);
  std::vector<double> edge_w;
  edge_w.reserve(n_edges);
  std::unordered_set<uint64_t> edge_set;
  edge_set.reserve(static_cast<size_t>(n_edges) * 2 + 16);
  edge_set.max_load_factor(0.7f);
  auto key = [](int i, int j) -> uint64_t {
    if (i > j) std::swap(i, j);
    return (static_cast<uint64_t>(static_cast<uint32_t>(i)) << 32) |
           static_cast<uint32_t>(j);
  };
  auto add_edge = [&](int i, int j, double w) {
    if (i == j) return false;
    uint64_t k = key(i, j);
    if (!edge_set.insert(k).second) return false;
    edges.emplace_back(i, j);
    edge_w.push_back(w);
    return true;
  };
  // Connected backbone so the normalized Laplacian has one global mode.
  for (int i = 1; i < n; ++i)
    add_edge(i - 1, i, rng.range(0.5, 2.0));
  int guard = 0;
  while (static_cast<int>(edges.size()) < n_edges && guard < n_edges * 20) {
    ++guard;
    int i = rng.uniform_int(n);
    int j = rng.uniform_int(n);
    add_edge(i, j, rng.range(0.5, 2.0));
  }
  const int E = static_cast<int>(edges.size());

  std::vector<double> wdeg(n, 0.0);
  for (int e = 0; e < E; ++e) {
    wdeg[edges[e].first] += edge_w[e];
    wdeg[edges[e].second] += edge_w[e];
  }
  // Per-coordinate diagonal scaling spanning ten orders: H_ii = T_i^2.
  std::vector<double> T(n);
  for (int i = 0; i < n; ++i)
    T[i] = std::pow(10.0, rng.range(-2.5, 2.5)); // T spans 5 orders -> Hii 10

  // Build CSR via degree counts -> prefix offsets -> cursor fill.
  std::vector<int> deg(n, 0);
  for (const auto& e : edges) {
    ++deg[e.first];
    ++deg[e.second];
  }
  tc.row_ptr.assign(n + 1, 0);
  for (int i = 0; i < n; ++i)
    tc.row_ptr[i + 1] = tc.row_ptr[i] + 1 + deg[i];
  tc.nnz = tc.row_ptr[n];
  tc.col_idx.resize(tc.nnz);
  tc.h_value.resize(tc.nnz);
  std::vector<int> cursor(n);
  for (int i = 0; i < n; ++i) cursor[i] = tc.row_ptr[i];
  // Fill diagonals.
  for (int i = 0; i < n; ++i) {
    int p = cursor[i];
    tc.col_idx[p] = i;
    tc.h_value[p] = T[i] * T[i]; // K_ii = 1
    cursor[i] += 1;
  }
  // Fill off-diagonals: H_ij = T_i T_j * (-(1-eps) w_e / sqrt(D_i D_j)).
  const double koff = -(1.0 - epsilon);
  for (int e = 0; e < E; ++e) {
    int i = edges[e].first;
    int j = edges[e].second;
    double wn = edge_w[e] / std::sqrt(wdeg[i] * wdeg[j]);
    double v = koff * wn * T[i] * T[j];
    int pi = cursor[i]++;
    tc.col_idx[pi] = j;
    tc.h_value[pi] = v;
    int pj = cursor[j]++;
    tc.col_idx[pj] = i;
    tc.h_value[pj] = v;
  }

  // ---- Shared bounds with the required structural mix ----
  tc.lower.resize(n);
  tc.upper.resize(n);
  enum BKind { FIXED = 0, ONE_LOW = 1, ONE_UP = 2, FINITE = 3 };
  std::vector<unsigned char> kind(n);
  for (int i = 0; i < n; ++i) {
    double r = rng.uniform01();
    if (r < 0.20) {
      kind[i] = FIXED;
      double v = rng.range(-3.0, 3.0);
      tc.lower[i] = tc.upper[i] = v;
    } else if (r < 0.35) {
      kind[i] = ONE_LOW;
      tc.lower[i] = rng.range(-3.0, 3.0);
      tc.upper[i] = std::numeric_limits<double>::infinity();
    } else if (r < 0.50) {
      kind[i] = ONE_UP;
      tc.lower[i] = -std::numeric_limits<double>::infinity();
      tc.upper[i] = rng.range(-3.0, 3.0);
    } else {
      kind[i] = FINITE;
      double center = rng.range(-3.0, 3.0);
      double width = std::pow(10.0, rng.range(-1.3, 1.3)); // 0.05..20
      tc.lower[i] = center - 0.5 * width;
      tc.upper[i] = center + 0.5 * width;
      if (tc.upper[i] <= tc.lower[i]) tc.upper[i] = tc.lower[i] + 1e-6;
    }
  }

  // ---- 24 known KKT RHS with per-RHS active patterns ----
  tc.c.assign(static_cast<size_t>(nrhs) * n, 0.0);
  tc.xstar.assign(static_cast<size_t>(nrhs) * n, 0.0);
  tc.fstar.resize(nrhs);
  std::vector<double> xs(n), hx(n), gstar(n);
  std::vector<unsigned char> status(n); // 0 free, 1 low, 2 up, 3 fixed
  for (int r = 0; r < nrhs; ++r) {
    for (int i = 0; i < n; ++i) {
      const double l = tc.lower[i];
      const double u = tc.upper[i];
      if (kind[i] == FIXED) {
        xs[i] = l;
        status[i] = 3;
      } else if (kind[i] == ONE_LOW) {
        if (rng.uniform01() < 0.78) {
          xs[i] = l;
          status[i] = 1;
        } else {
          xs[i] = l + rng.range(0.2, 6.0);
          status[i] = 0;
        }
      } else if (kind[i] == ONE_UP) {
        if (rng.uniform01() < 0.78) {
          xs[i] = u;
          status[i] = 2;
        } else {
          xs[i] = u - rng.range(0.2, 6.0);
          status[i] = 0;
        }
      } else {
        double q = rng.uniform01();
        if (q < 0.36) {
          xs[i] = l;
          status[i] = 1;
        } else if (q < 0.72) {
          xs[i] = u;
          status[i] = 2;
        } else {
          xs[i] = l + (u - l) * rng.range(0.15, 0.85);
          status[i] = 0;
        }
      }
      double mu = std::pow(10.0, rng.range(-6.0, 2.0));
      if (status[i] == 1) gstar[i] = mu;
      else if (status[i] == 2) gstar[i] = -mu;
      else if (status[i] == 3) gstar[i] = rng.range(-mu, mu);
      else gstar[i] = 0.0;
    }
    matvec(tc, xs.data(), hx.data());
    long double fstar = 0.0L;
    for (int i = 0; i < n; ++i) {
      double ci = gstar[i] - hx[i]; // c = g* - H x*
      tc.c[static_cast<size_t>(r) * n + i] = ci;
      tc.xstar[static_cast<size_t>(r) * n + i] = xs[i];
      fstar += 0.5L * static_cast<long double>(xs[i]) *
                   static_cast<long double>(hx[i]) +
               static_cast<long double>(ci) * static_cast<long double>(xs[i]);
    }
    tc.fstar[r] = static_cast<double>(fstar);
  }
  return tc;
}

inline boxqp::Problem to_problem(const Case& tc) {
  boxqp::Problem p;
  p.n = tc.n;
  p.nnz = tc.nnz;
  p.row_ptr = tc.row_ptr.data();
  p.col_idx = tc.col_idx.data();
  p.h_value = tc.h_value.data();
  p.lower = tc.lower.data();
  p.upper = tc.upper.data();
  p.storage = boxqp::MatrixStorage::Full;
  return p;
}

} // namespace qpgen
