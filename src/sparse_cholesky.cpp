#include "sparse_cholesky.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <queue>
#include <unordered_set>
#include <utility>

namespace ccs {
namespace detail {
namespace {

using u32 = std::uint32_t;

std::vector<u32> reverse_cuthill_mckee(
    u32 n, const std::vector<std::vector<u32>>& adj) {
  std::vector<u32> order;
  order.reserve(n);
  std::vector<char> seen(n, 0);
  std::vector<u32> level(n, 0);
  std::vector<u32> bfs;
  bfs.reserve(n);

  for (u32 root0 = 0; root0 < n; ++root0) {
    if (seen[root0]) continue;

    // Find a pseudo-peripheral node with two breadth-first sweeps.
    u32 root = root0;
    auto sweep = [&](u32 start) {
      bfs.clear();
      std::fill(level.begin(), level.end(), std::numeric_limits<u32>::max());
      std::queue<u32> q;
      q.push(start);
      level[start] = 0;
      while (!q.empty()) {
        u32 v = q.front();
        q.pop();
        bfs.push_back(v);
        for (u32 w : adj[v]) {
          if (level[w] == std::numeric_limits<u32>::max()) {
            level[w] = level[v] + 1;
            q.push(w);
          }
        }
      }
      u32 far = start;
      u32 far_level = 0;
      for (u32 v : bfs) {
        if (level[v] > far_level ||
            (level[v] == far_level && adj[v].size() < adj[far].size())) {
          far = v;
          far_level = level[v];
        }
      }
      return far;
    };
    root = sweep(root);
    root = sweep(root);

    bfs.clear();
    std::fill(level.begin(), level.end(), std::numeric_limits<u32>::max());
    std::queue<u32> q;
    q.push(root);
    level[root] = 0;
    while (!q.empty()) {
      u32 v = q.front();
      q.pop();
      bfs.push_back(v);
      for (u32 w : adj[v]) {
        if (level[w] == std::numeric_limits<u32>::max()) {
          level[w] = level[v] + 1;
          q.push(w);
        }
      }
    }
    for (u32 v : bfs) seen[v] = 1;

    std::vector<u32> nodes = bfs;
    std::sort(nodes.begin(), nodes.end(), [&](u32 a, u32 b) {
      if (level[a] != level[b]) return level[a] > level[b];
      if (adj[a].size() != adj[b].size()) return adj[a].size() < adj[b].size();
      return a < b;
    });
    order.insert(order.end(), nodes.begin(), nodes.end());
  }
  return order;
}

}  // namespace

bool SparseCholesky::analyze(u32 n, const u32* row_ptr, const u32* col_ind,
                             const double* /*values*/) {
  n_ = n;
  perm_.clear();
  iperm_.clear();
  ap_.clear();
  ai_.clear();
  ax_.clear();
  lp_row_.clear();
  li_row_.clear();
  lx_row_.clear();
  diag_.clear();
  row_off_.clear();
  lp_col_.clear();
  li_col_.clear();
  lx_col_.clear();
  row_to_col_pos_.clear();
  orig_to_perm_pos_.clear();
  work_.clear();
  gamma_.clear();

  if (n == 0) {
    diag_min_ = 0.0;
    return true;
  }
  if (!row_ptr || n == 0) return false;

  std::vector<std::vector<u32>> adj(n);
  for (u32 i = 0; i < n; ++i) {
    std::vector<u32> row;
    for (u32 p = row_ptr[i]; p < row_ptr[i + 1]; ++p) {
      u32 j = col_ind[p];
      if (j >= n) return false;
      if (j != i) row.push_back(j);
    }
    std::sort(row.begin(), row.end());
    row.erase(std::unique(row.begin(), row.end()), row.end());
    adj[i] = std::move(row);
    adj[i].push_back(i);
  }
  for (u32 i = 0; i < n; ++i) {
    std::sort(adj[i].begin(), adj[i].end());
    adj[i].erase(std::unique(adj[i].begin(), adj[i].end()), adj[i].end());
  }

  perm_ = reverse_cuthill_mckee(n, adj);
  if (perm_.size() != n) return false;
  iperm_.resize(n);
  for (u32 k = 0; k < n; ++k) iperm_[perm_[k]] = k;

  // Build the lower triangle of the permuted matrix. Entries from the original
  // lower triangle are suffucient; the input is checked for symmetry by the
  // caller.
  std::vector<std::vector<std::pair<u32, double>>> lower(n);
  orig_to_perm_pos_.assign(row_ptr[n], 0);
  for (u32 i = 0; i < n; ++i) {
    u32 pi = iperm_[i];
    for (u32 p = row_ptr[i]; p < row_ptr[i + 1]; ++p) {
      u32 j = col_ind[p];
      if (j > i) continue;
      u32 pj = iperm_[j];
      u32 r = std::max(pi, pj);
      u32 c = std::min(pi, pj);
      lower[r].emplace_back(c, static_cast<double>(p));
    }
  }
  for (u32 r = 0; r < n; ++r) {
    std::sort(lower[r].begin(), lower[r].end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
  }

  ap_.resize(n + 1);
  ap_[0] = 0;
  for (u32 r = 0; r < n; ++r) {
    u32 count = 0;
    for (std::size_t q = 0; q < lower[r].size(); ++q) {
      if (q == 0 || lower[r][q].first != lower[r][q - 1].first) ++count;
    }
    ap_[r + 1] = ap_[r] + count;
  }
  ai_.resize(ap_[n]);
  ax_.assign(ap_[n], 0.0);
  {
    std::vector<u32> row_pos(n);
    for (u32 r = 0; r < n; ++r) row_pos[r] = ap_[r];
    for (u32 r = 0; r < n; ++r) {
      std::size_t q = 0;
      while (q < lower[r].size()) {
        u32 c = lower[r][q].first;
        std::size_t q2 = q + 1;
        while (q2 < lower[r].size() && lower[r][q2].first == c) ++q2;
        u32 pos = row_pos[r]++;
        ai_[pos] = c;
        orig_to_perm_pos_[static_cast<std::size_t>(lower[r][q].second)] = pos;
        for (std::size_t z = q + 1; z < q2; ++z)
          orig_to_perm_pos_[static_cast<std::size_t>(lower[r][z].second)] = pos;
        q = q2;
      }
    }
  }

  // Symbolic row patterns. L(k,j) != 0 (j < k) exactly when k is still a
  // neighbour of j in the elimination graph at the time j is eliminated.
  // Simulating the elimination graph therefore captures all symbolic fill-in.
  std::vector<std::vector<u32>> row_pat(n);
  {
    std::vector<std::unordered_set<u32>> adj_elim(n);
    for (u32 r = 0; r < n; ++r) {
      for (u32 p = ap_[r]; p < ap_[r + 1]; ++p) {
        u32 c = ai_[p];
        if (c == r) continue;
        adj_elim[r].insert(c);
        adj_elim[c].insert(r);
      }
    }
    std::vector<u32> neighbors;
    for (u32 j = 0; j < n; ++j) {
      neighbors.clear();
      neighbors.reserve(adj_elim[j].size());
      for (u32 k : adj_elim[j]) neighbors.push_back(k);
      for (u32 k : neighbors) row_pat[k].push_back(j);
      for (std::size_t a = 0; a < neighbors.size(); ++a) {
        for (std::size_t b = a + 1; b < neighbors.size(); ++b) {
          u32 k = neighbors[a];
          u32 l = neighbors[b];
          adj_elim[k].insert(l);
          adj_elim[l].insert(k);
        }
      }
      for (u32 k : neighbors) adj_elim[k].erase(j);
      adj_elim[j].clear();
    }
  }
  for (u32 k = 0; k < n; ++k) {
    std::sort(row_pat[k].begin(), row_pat[k].end());
    row_pat[k].erase(std::unique(row_pat[k].begin(), row_pat[k].end()),
                     row_pat[k].end());
  }

  lp_row_.resize(n + 1);
  row_off_.resize(n);
  lp_row_[0] = 0;
  for (u32 k = 0; k < n; ++k) {
    row_off_[k] = lp_row_[k] + static_cast<u32>(row_pat[k].size());
    lp_row_[k + 1] = row_off_[k] + 1;
  }
  li_row_.resize(lp_row_[n]);
  lx_row_.assign(lp_row_[n], 0.0);
  for (u32 k = 0; k < n; ++k) {
    u32 p = lp_row_[k];
    for (u32 c : row_pat[k]) li_row_[p++] = c;
    li_row_[row_off_[k]] = k;
  }

  // Column form of L for the transpose solve.
  std::vector<u32> col_count(n, 0);
  for (u32 p = 0; p < lp_row_[n]; ++p) ++col_count[li_row_[p]];
  lp_col_.resize(n + 1);
  lp_col_[0] = 0;
  for (u32 k = 0; k < n; ++k) lp_col_[k + 1] = lp_col_[k] + col_count[k];
  li_col_.resize(lp_row_[n]);
  lx_col_.assign(lp_row_[n], 0.0);
  {
    std::vector<u32> next = lp_col_;
    for (u32 r = 0; r < n; ++r) {
      for (u32 p = lp_row_[r]; p < lp_row_[r + 1]; ++p) {
        u32 c = li_row_[p];
        li_col_[next[c]++] = r;
      }
    }
  }
  row_to_col_pos_.resize(lp_row_[n], 0);
  for (u32 r = 0; r < n; ++r) {
    for (u32 p = lp_row_[r]; p < lp_row_[r + 1]; ++p) {
      u32 c = li_row_[p];
      auto first = li_col_.begin() + lp_col_[c];
      auto last = li_col_.begin() + lp_col_[c + 1];
      auto it = std::lower_bound(first, last, r);
      row_to_col_pos_[p] = static_cast<u32>(it - li_col_.begin());
    }
  }

  diag_.assign(n, 0.0);
  work_.assign(n, 0.0);
  gamma_.assign(n, 0.0);
  gamma_tag_.assign(n, 0);
  factor_token_ = 0;
  diag_min_ = std::numeric_limits<double>::max();
  return true;
}

bool SparseCholesky::numeric_factor(const u32* row_ptr, const u32* col_ind,
                                    const double* values,
                                    double diagonal_shift) {
  if (n_ == 0) return true;
  if (!row_ptr || !col_ind || !values) return false;

  std::fill(ax_.begin(), ax_.end(), 0.0);
  for (u32 i = 0; i < n_; ++i) {
    for (u32 p = row_ptr[i]; p < row_ptr[i + 1]; ++p) {
      if (col_ind[p] > i) continue;
      u32 pos = orig_to_perm_pos_[p];
      ax_[pos] += values[p];
    }
  }
  diag_min_ = std::numeric_limits<double>::max();
  for (u32 k = 0; k < n_; ++k) {
    if (++factor_token_ == 0) {
      std::fill(gamma_tag_.begin(), gamma_tag_.end(), 0);
      factor_token_ = 1;
    }
    u32 off = lp_row_[k];
    u32 dpos = row_off_[k];
    std::vector<u32>& pat_index = li_row_;

    // Reset and load column k of the permuted lower matrix.
    for (u32 p = off; p < dpos; ++p) {
      u32 c = pat_index[p];
      gamma_tag_[c] = factor_token_;
      gamma_[c] = 0.0;
    }
    for (u32 p = ap_[k]; p < ap_[k + 1]; ++p) {
      gamma_[ai_[p]] = ax_[p];
      gamma_tag_[ai_[p]] = factor_token_;
    }
    double a_kk = gamma_[k];

    double diag_acc = 0.0;
    for (u32 p = off; p < dpos; ++p) {
      u32 j = pat_index[p];
      double a_kj = gamma_[j];
      for (u32 q = lp_row_[j]; q < row_off_[j]; ++q) {
        u32 c = li_row_[q];
        if (gamma_tag_[c] == factor_token_)
          a_kj -= lx_row_[q] * gamma_[c];
      }
      double lkj = a_kj / diag_[j];
      gamma_[j] = lkj;
      lx_row_[p] = lkj;
      diag_acc += lkj * lkj;
    }

    double d = a_kk - diag_acc + diagonal_shift;
    if (!(d > 0.0) || !std::isfinite(d)) return false;
    d = std::sqrt(d);
    if (d < 1.0e-300) return false;
    diag_[k] = d;
    lx_row_[dpos] = d;
    diag_min_ = std::min(diag_min_, d);
  }

  for (u32 p = 0; p < lp_row_[n_]; ++p) lx_col_[row_to_col_pos_[p]] = lx_row_[p];
  return true;
}

void SparseCholesky::solve(const double* rhs, double* x) const {
  if (n_ == 0) return;

  for (u32 k = 0; k < n_; ++k) work_[k] = rhs[perm_[k]];
  for (u32 r = 0; r < n_; ++r) {
    double sum = work_[r];
    for (u32 p = lp_row_[r]; p < row_off_[r]; ++p)
      sum -= lx_row_[p] * work_[li_row_[p]];
    work_[r] = sum / diag_[r];
  }
  for (u32 r = n_; r-- > 0;) {
    double sum = work_[r];
    for (u32 p = lp_col_[r] + 1; p < lp_col_[r + 1]; ++p) {
      // Column r is sorted by row; the diagonal is the first entry.
      if (li_col_[p] == r) continue;
      sum -= lx_col_[p] * gamma_[li_col_[p]];
    }
    gamma_[r] = sum / diag_[r];
  }
  for (u32 k = 0; k < n_; ++k) x[perm_[k]] = gamma_[k];
}

}  // namespace detail
}  // namespace ccs
