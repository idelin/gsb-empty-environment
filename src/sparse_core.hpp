// Internal sparse linear algebra: CSR/CSC utilities, greedy minimum-degree
// ordering and a compact left-looking sparse LDL factorization with iterative
// refinement.  Standard C++17 only.
#pragma once

#include <boxqp/box_qp.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <limits>
#include <queue>
#include <vector>

namespace boxqp::core {

constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr long double kInfL = std::numeric_limits<long double>::infinity();

inline double now_seconds() {
  using clock = std::chrono::steady_clock;
  return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
}

struct CsrMatrix {
  int n = 0;
  std::vector<int> row_ptr;   // n+1
  std::vector<int> col_idx;   // nnz
  std::vector<double> values; // nnz

  int nnz() const { return static_cast<int>(col_idx.size()); }
  bool empty() const { return n == 0; }
};

struct CscMatrix {
  int n = 0;
  std::vector<int> col_ptr;   // n+1
  std::vector<int> row_idx;   // nnz
  std::vector<double> values; // nnz

  int nnz() const { return static_cast<int>(row_idx.size()); }
};

// Sort every row by column and merge duplicate entries (summing values).
inline CsrMatrix normalize_csr_sorted(const CsrMatrix& in) {
  CsrMatrix out;
  out.n = in.n;
  out.row_ptr.assign(in.n + 1, 0);
  std::vector<std::pair<int, double>> entries;
  for (int i = 0; i < in.n; ++i) {
    const int begin = in.row_ptr[i];
    const int end = in.row_ptr[i + 1];
    entries.clear();
    entries.reserve(static_cast<size_t>(end - begin));
    for (int p = begin; p < end; ++p)
      entries.emplace_back(in.col_idx[p], in.values[p]);
    std::sort(entries.begin(), entries.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    out.row_ptr[i] = static_cast<int>(out.col_idx.size());
    for (size_t k = 0; k < entries.size();) {
      int j = entries[k].first;
      double sum = 0.0;
      while (k < entries.size() && entries[k].first == j) {
        sum += entries[k].second;
        ++k;
      }
      out.col_idx.push_back(j);
      out.values.push_back(sum);
    }
  }
  out.row_ptr[in.n] = static_cast<int>(out.col_idx.size());
  return out;
}

// Binary search for column `target` inside sorted row `row` of a normalized
// CSR matrix.  Returns the value or NaN if absent.
inline double csr_lookup(const CsrMatrix& a, int row, int target, bool* found) {
  const int b = a.row_ptr[row];
  const int e = a.row_ptr[row + 1];
  auto it = std::lower_bound(a.col_idx.begin() + b, a.col_idx.begin() + e, target);
  if (it != a.col_idx.begin() + e && *it == target) {
    *found = true;
    return a.values[static_cast<size_t>(it - a.col_idx.begin())];
  }
  *found = false;
  return std::numeric_limits<double>::quiet_NaN();
}

// Greedy minimum-degree ordering with an indexed min-heap (one heap entry per
// vertex) and marker-based clique updates.  Returns `order` such that
// order[k] is the original index of the k-th eliminated vertex.
inline std::vector<int> minimum_degree_order(const CsrMatrix& h) {
  const int n = h.n;
  std::vector<std::vector<int>> adj(n);
  for (int i = 0; i < n; ++i) {
    adj[i].reserve(static_cast<size_t>(h.row_ptr[i + 1] - h.row_ptr[i]));
    for (int p = h.row_ptr[i]; p < h.row_ptr[i + 1]; ++p) {
      const int j = h.col_idx[p];
      if (j != i) adj[i].push_back(j);
    }
  }
  std::vector<int> deg(n);
  std::vector<int> heap;
  heap.reserve(n);
  std::vector<int> pos(n, -1);
  for (int i = 0; i < n; ++i) {
    std::sort(adj[i].begin(), adj[i].end());
    adj[i].erase(std::unique(adj[i].begin(), adj[i].end()), adj[i].end());
    deg[i] = static_cast<int>(adj[i].size());
    pos[i] = static_cast<int>(heap.size());
    heap.push_back(i);
  }

  auto less_vertex = [&](int a, int b) {
    if (deg[a] != deg[b]) return deg[a] < deg[b];
    return a < b;
  };
  auto sift_up = [&](int v) {
    int p = pos[v];
    while (p > 0) {
      int parent = (p - 1) >> 1;
      int pv = heap[parent];
      if (!less_vertex(v, pv)) break;
      heap[p] = pv;
      pos[pv] = p;
      p = parent;
    }
    heap[p] = v;
    pos[v] = p;
  };
  auto sift_down = [&](int v) {
    int p = pos[v];
    const int sz = static_cast<int>(heap.size());
    while (true) {
      int child = (p << 1) + 1;
      if (child >= sz) break;
      if (child + 1 < sz && less_vertex(heap[child + 1], heap[child]))
        ++child;
      if (!less_vertex(heap[child], v)) break;
      heap[p] = heap[child];
      pos[heap[child]] = p;
      p = child;
    }
    heap[p] = v;
    pos[v] = p;
  };
  auto update_key = [&](int v) {
    sift_up(v);
    sift_down(v);
  };

  // Build the initial heap (linear-ish via repeated sift up).
  for (int i = 1; i < n; ++i) sift_up(heap[i]);

  std::vector<char> eliminated(n, 0);
  std::vector<int> mark(n, 0);
  int token = 0;
  std::vector<int> order;
  order.reserve(n);
  std::vector<int> neighbors;
  std::vector<int> compact;
  long long dbg_scan = 0, dbg_updates = 0, dbg_heap_bad = 0;
  int dbg_max_adj = 0;

  while (static_cast<int>(order.size()) < n) {
    const int u = heap[0];
    if (std::getenv("BOXQP_ORDER_VERIFY")) {
      int bv = heap[0];
      for (int k = 1; k < (int)heap.size(); ++k) {
        int v = heap[k];
        if (deg[v] < deg[bv] || (deg[v] == deg[bv] && v < bv)) bv = v;
      }
      if (bv != heap[0]) ++dbg_heap_bad;
    }
    const int last = heap.back();
    heap.pop_back();
    pos[u] = -1;
    if (!heap.empty()) {
      heap[0] = last;
      pos[last] = 0;
      sift_down(last);
    }

    neighbors.clear();
    neighbors.reserve(adj[u].size());
    for (int x : adj[u])
      if (!eliminated[x]) neighbors.push_back(x);
    std::sort(neighbors.begin(), neighbors.end());
    neighbors.erase(std::unique(neighbors.begin(), neighbors.end()),
                    neighbors.end());

    eliminated[u] = 1;
    order.push_back(u);
    adj[u].clear();
    adj[u].shrink_to_fit();

    for (int ux : neighbors) {
      ++dbg_updates;
      ++token;
      if (token <= 0) {
        std::fill(mark.begin(), mark.end(), 0);
        token = 1;
      }
      compact.clear();
      compact.reserve(adj[ux].size() + neighbors.size());
      for (int x : adj[ux]) {
        ++dbg_scan;
        if (!eliminated[x] && mark[x] != token) {
          mark[x] = token;
          compact.push_back(x);
        }
      }
      for (int w : neighbors) {
        ++dbg_scan;
        if (w != ux && mark[w] != token) {
          mark[w] = token;
          compact.push_back(w);
        }
      }
      std::sort(compact.begin(), compact.end());
      compact.erase(std::unique(compact.begin(), compact.end()), compact.end());
      adj[ux].swap(compact);
      deg[ux] = static_cast<int>(adj[ux].size());
      dbg_max_adj = std::max(dbg_max_adj, deg[ux]);
      update_key(ux);
    }
  }
  if (std::getenv("BOXQP_ORDER_DEBUG"))
    std::fprintf(stderr, "[order] n=%d updates=%lld scan=%lld max_adj=%d heap_bad=%lld\n",
                 n, dbg_updates, dbg_scan, dbg_max_adj, dbg_heap_bad);
  return order;
}

// Build a sorted CSC principal submatrix of a scaled symmetric CSR.
// `nodes[k]` is the original CSR row/column index for local column k.
// `local_map[orig]` gives the local row index, or -1 if excluded.
inline CscMatrix build_sub_csc(const CsrMatrix& scaled_csr,
                               const std::vector<int>& nodes,
                               const std::vector<int>& local_map) {
  const int m = static_cast<int>(nodes.size());
  CscMatrix csc;
  csc.n = m;
  csc.col_ptr.assign(m + 1, 0);
  std::vector<std::pair<int, double>> entries;
  for (int k = 0; k < m; ++k) {
    const int orig = nodes[k];
    csc.col_ptr[k] = static_cast<int>(csc.row_idx.size());
    entries.clear();
    for (int p = scaled_csr.row_ptr[orig]; p < scaled_csr.row_ptr[orig + 1]; ++p) {
      const int j = scaled_csr.col_idx[p];
      const int lr = local_map[j];
      if (lr >= 0) entries.emplace_back(lr, scaled_csr.values[p]);
    }
    std::sort(entries.begin(), entries.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    for (auto [r, v] : entries) {
      csc.row_idx.push_back(r);
      csc.values.push_back(v);
    }
  }
  csc.col_ptr[m] = static_cast<int>(csc.row_idx.size());
  return csc;
}

// Build the principal submatrix CSC for `nodes` (in local order) and, in the
// same scan of each free CSR row, accumulate the active-side contribution
//   active_contrib[k] = sum_{j excluded} A[nodes[k], j] * active_y[j]
// which is exactly (A y_active) at the free rows needed for the reduced RHS.
// This fuses what would otherwise be a separate full sparse matvec.
inline CscMatrix build_face_csc(const CsrMatrix& scaled_csr,
                               const std::vector<int>& nodes,
                               const std::vector<int>& local_map,
                               const double* active_y,
                               std::vector<double>& active_contrib) {
  const int m = static_cast<int>(nodes.size());
  CscMatrix csc;
  csc.n = m;
  csc.col_ptr.assign(m + 1, 0);
  active_contrib.assign(m, 0.0);
  std::vector<std::pair<int, double>> entries;
  for (int k = 0; k < m; ++k) {
    const int orig = nodes[k];
    csc.col_ptr[k] = static_cast<int>(csc.row_idx.size());
    entries.clear();
    double contrib = 0.0;
    for (int p = scaled_csr.row_ptr[orig];
         p < scaled_csr.row_ptr[orig + 1]; ++p) {
      const int j = scaled_csr.col_idx[p];
      const int lr = local_map[j];
      if (lr >= 0) {
        entries.emplace_back(lr, scaled_csr.values[p]);
      } else if (active_y != nullptr) {
        contrib += scaled_csr.values[p] * active_y[j];
      }
    }
    active_contrib[k] = contrib;
    std::sort(entries.begin(), entries.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    for (auto [r, v] : entries) {
      csc.row_idx.push_back(r);
      csc.values.push_back(v);
    }
  }
  csc.col_ptr[m] = static_cast<int>(csc.row_idx.size());
  return csc;
}

// Sparse LDL factorization A = L D L^T with unit diagonal L.  The factor is
// stored in CSC form with only off-diagonal L entries; D holds the pivots.
class LdlFactor {
public:
  int n = 0;
  std::vector<int> lp;    // n+1, offsets into li/lx per column
  std::vector<int> li;    // off-diagonal row indices (sorted per column)
  std::vector<double> lx; // off-diagonal L values
  std::vector<double> d;  // pivots
  bool ok = false;
  int singular_column = -1;
  double min_pivot = 0.0;
  double first_bad_pivot = 0.0;
  bool negative_pivot = false;

  long long factor_nnz() const { return static_cast<long long>(li.size()); }

  // Factorize.  Returns false (with singular_column set) on a non-positive
  // pivot; for the PSD/PD workload this indicates rank deficiency or
  // indefiniteness that the caller classifies.
  bool factorize(const CscMatrix& a, double pivot_floor = 1e-300) {
    n = a.n;
    ok = false;
    singular_column = -1;
    min_pivot = std::numeric_limits<double>::infinity();
    first_bad_pivot = 0.0;
    negative_pivot = false;

    // ---- symbolic phase: fixed-order elimination simulation ----
    std::vector<std::vector<int>> sadj(n);
    for (int k = 0; k < n; ++k) {
      sadj[k].reserve(static_cast<size_t>(a.col_ptr[k + 1] - a.col_ptr[k]));
      for (int p = a.col_ptr[k]; p < a.col_ptr[k + 1]; ++p) {
        const int r = a.row_idx[p];
        if (r != k) sadj[k].push_back(r);
      }
      std::sort(sadj[k].begin(), sadj[k].end());
      sadj[k].erase(std::unique(sadj[k].begin(), sadj[k].end()), sadj[k].end());
    }

    std::vector<std::vector<int>> pattern(n);
    std::vector<char> eliminated(n, 0);
    std::vector<int> mark(n, 0);
    int token = 0;
    std::vector<int> neighbors;
    std::vector<int> compact;
    for (int k = 0; k < n; ++k) {
      neighbors.clear();
      for (int x : sadj[k])
        if (!eliminated[x]) neighbors.push_back(x);
      std::sort(neighbors.begin(), neighbors.end());
      neighbors.erase(std::unique(neighbors.begin(), neighbors.end()),
                     neighbors.end());
      pattern[k] = neighbors;
      eliminated[k] = 1;

      for (int ux : neighbors) {
        ++token;
        if (token <= 0) {
          std::fill(mark.begin(), mark.end(), 0);
          token = 1;
        }
        compact.clear();
        compact.reserve(sadj[ux].size() + neighbors.size());
        for (int x : sadj[ux]) {
          if (!eliminated[x] && mark[x] != token) {
            mark[x] = token;
            compact.push_back(x);
          }
        }
        for (int w : neighbors) {
          if (w != ux && mark[w] != token) {
            mark[w] = token;
            compact.push_back(w);
          }
        }
        std::sort(compact.begin(), compact.end());
        compact.erase(std::unique(compact.begin(), compact.end()), compact.end());
        sadj[ux].swap(compact);
      }
    }
    std::vector<std::vector<int>>().swap(sadj);

    // ---- build fixed L layout ----
    lp.assign(n + 1, 0);
    li.clear();
    li.reserve(0);
    for (int k = 0; k < n; ++k) {
      lp[k] = static_cast<int>(li.size());
      li.insert(li.end(), pattern[k].begin(), pattern[k].end());
    }
    lp[n] = static_cast<int>(li.size());
    const int fnz = static_cast<int>(li.size());
    lx.assign(fnz, 0.0);
    d.assign(n, 0.0);

    // ---- reverse dependency lists deps[r] = columns j with L_{r,j} != 0 ----
    std::vector<int> dep_count(n, 0);
    for (int j = 0; j < n; ++j)
      for (int r : pattern[j]) ++dep_count[r];
    std::vector<int> dep_ptr(n + 1, 0);
    for (int r = 0; r < n; ++r) dep_ptr[r + 1] = dep_ptr[r] + dep_count[r];
    std::vector<int> dep_cur = dep_ptr;
    std::vector<int> dep_col(fnz);
    std::vector<int> dep_slot(fnz);
    for (int j = 0; j < n; ++j) {
      for (int q = 0; q < static_cast<int>(pattern[j].size()); ++q) {
        const int r = pattern[j][q];
        const int slot = lp[j] + q;
        const int pos = dep_cur[r]++;
        dep_col[pos] = j;
        dep_slot[pos] = slot;
      }
    }
    std::vector<std::vector<int>>().swap(pattern);

    // ---- numeric left-looking LDL ----
    std::vector<double> work(n, 0.0);
    for (int k = 0; k < n; ++k) {
      work[k] = 0.0;
      for (int s = lp[k]; s < lp[k + 1]; ++s) work[li[s]] = 0.0;

      for (int p = a.col_ptr[k]; p < a.col_ptr[k + 1]; ++p) {
        const int r = a.row_idx[p];
        if (r >= k) work[r] = a.values[p];
      }

      for (int t = dep_ptr[k]; t < dep_ptr[k + 1]; ++t) {
        const int j = dep_col[t];
        const double lkj = lx[dep_slot[t]];
        const double dj = d[j];
        const int col_b = lp[j];
        const int col_e = lp[j + 1];
        auto it = std::lower_bound(li.begin() + col_b, li.begin() + col_e, k);
        for (int s = static_cast<int>(it - li.begin()); s < col_e; ++s) {
          const int r = li[s];
          work[r] -= lx[s] * dj * lkj;
        }
      }

      const double dk = work[k];
      if (std::isfinite(dk)) min_pivot = std::min(min_pivot, std::abs(dk));
      if (!std::isfinite(dk) || dk <= pivot_floor) {
        singular_column = k;
        first_bad_pivot = dk;
        negative_pivot = std::isfinite(dk) && dk < 0.0;
        ok = false;
        return false;
      }
      d[k] = dk;
      for (int s = lp[k]; s < lp[k + 1]; ++s) {
        const int r = li[s];
        lx[s] = work[r] / dk;
      }
    }
    ok = true;
    return true;
  }

  // Solve A x = b using the factor (double precision).  b and x may alias.
  void solve(const double* b, double* x) const {
    const int m = n;
    for (int i = 0; i < m; ++i) x[i] = b[i];
    // Forward substitution L y = b, column-wise updates.
    for (int j = 0; j < m; ++j) {
      const double yj = x[j]; // unit diagonal
      for (int s = lp[j]; s < lp[j + 1]; ++s)
        x[li[s]] -= lx[s] * yj;
    }
    for (int i = 0; i < m; ++i) x[i] /= d[i];
    // Back substitution L^T z = w, descending columns.
    for (int k = m - 1; k >= 0; --k) {
      double zk = x[k];
      for (int s = lp[k]; s < lp[k + 1]; ++s)
        zk -= lx[s] * x[li[s]];
      x[k] = zk;
    }
  }

  // Double-precision iterative refinement: recompute the residual with the
  // original CSC and solve each correction with the cached factor.  A few
  // passes remove the backward-error floor for conditioning up to ~1e10.
  double refine(const CscMatrix& a, const double* rhs, std::vector<double>& z,
                int max_passes, double rel_tol) const {
    const int m = n;
    std::vector<double> residual(m), correction(m);
    double final_rn = 0.0;
    for (int pass = 0; pass < max_passes; ++pass) {
      double bnorm = 0.0;
      for (int i = 0; i < m; ++i) {
        residual[i] = rhs[i];
        bnorm = std::max(bnorm, std::abs(rhs[i]));
      }
      for (int j = 0; j < m; ++j) {
        const double zj = z[j];
        for (int p = a.col_ptr[j]; p < a.col_ptr[j + 1]; ++p)
          residual[a.row_idx[p]] -= a.values[p] * zj;
      }
      double rn = 0.0;
      for (int i = 0; i < m; ++i) rn = std::max(rn, std::abs(residual[i]));
      final_rn = rn;
      if (rn <= rel_tol * std::max(1.0, bnorm)) break;
      solve(residual.data(), correction.data());
      for (int i = 0; i < m; ++i) z[i] += correction[i];
    }
    return final_rn;
  }
};

// CSR matvec y = A x (double), optionally with long-double accumulation into
// a caller-provided long-double vector.
inline void csr_matvec(const CsrMatrix& a, const double* x, double* y) {
  for (int i = 0; i < a.n; ++i) {
    double sum = 0.0;
    for (int p = a.row_ptr[i]; p < a.row_ptr[i + 1]; ++p)
      sum += a.values[p] * x[a.col_idx[p]];
    y[i] = sum;
  }
}

inline void csr_matvec_ld(const CsrMatrix& a, const double* x, long double* y) {
  for (int i = 0; i < a.n; ++i) {
    long double sum = 0.0L;
    for (int p = a.row_ptr[i]; p < a.row_ptr[i + 1]; ++p)
      sum += static_cast<long double>(a.values[p]) *
             static_cast<long double>(x[a.col_idx[p]]);
    y[i] = sum;
  }
}

} // namespace boxqp::core
