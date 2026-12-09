// Batch QP core: validation, symmetry handling, diagonal/Ruiz scaling,
// small-matrix spectral classification and the primal-dual active-set
// (semismooth Newton) solver with long-double polishing.
#pragma once

#include "accel_api.hpp"
#include "sparse_core.hpp"
#include "face_solver.hpp"
#include "accel_face.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_set>

namespace boxqp::core {

enum class Cls : unsigned char { Free = 0, Low = 1, Up = 2, Fixed = 3 };

class LdlFaceSolver : public FaceSolver {
  LdlFactor factor_;
public:
  bool factor(const CscMatrix& a, bool& indefinite) override {
    bool ok = factor_.factorize(a);
    indefinite = factor_.negative_pivot;
    return ok;
  }
  void solve(const double* b, double* x) override { factor_.solve(b, x); }
  double refine(const CscMatrix& a, const double* rhs,
                std::vector<double>& z, int passes, double rel_tol) override {
    return factor_.refine(a, rhs, z, passes, rel_tol);
  }
};

inline std::unique_ptr<FaceSolver> make_face_solver() {
#if defined(BOXQP_HAVE_ACCELERATE) && defined(__APPLE__)
  return std::make_unique<AccelerateFaceSolver>();
#else
  return std::make_unique<LdlFaceSolver>();
#endif
}

struct PdasOutput {
  std::vector<double> y;
  std::vector<unsigned char> cls;
  std::vector<int> free_nodes;
  double residual_inf = 0.0;
  int iterations = 0;
  int factorizations = 0;
  bool converged = false;
  bool factor_ok = true;
  bool indefinite = false;
  int singular_column = -1;
};

inline double clamp_bounds(double v, double lo, double hi) {
  if (v < lo) v = lo;
  if (v > hi) v = hi;
  return v;
}

// Cyclic Jacobi eigendecomposition for small dense symmetric matrices.
// Returns eigenvalues and (row-major) eigenvector matrix V where column k
// is the eigenvector for eigenvalue ev[k].
inline void jacobi_eigen(const std::vector<double>& mat, int n,
                         std::vector<double>& ev,
                         std::vector<double>& vmat, int max_sweeps = 80) {
  std::vector<double> a = mat;
  vmat.assign(static_cast<size_t>(n) * n, 0.0);
  for (int i = 0; i < n; ++i) vmat[static_cast<size_t>(i) * n + i] = 1.0;
  ev.assign(n, 0.0);
  for (int sweep = 0; sweep < max_sweeps; ++sweep) {
    double off = 0.0;
    for (int p = 0; p < n; ++p)
      for (int q = p + 1; q < n; ++q)
        off += a[static_cast<size_t>(p) * n + q] *
               a[static_cast<size_t>(p) * n + q];
    if (off <= 1e-300) break;
    for (int p = 0; p < n; ++p) {
      for (int q = p + 1; q < n; ++q) {
        double apq = a[static_cast<size_t>(p) * n + q];
        if (std::abs(apq) <= 1e-300) continue;
        double app = a[static_cast<size_t>(p) * n + p];
        double aqq = a[static_cast<size_t>(q) * n + q];
        double tau = (aqq - app) / (2.0 * apq);
        double t;
        if (tau >= 0.0)
          t = 1.0 / (tau + std::sqrt(1.0 + tau * tau));
        else
          t = -1.0 / (-tau + std::sqrt(1.0 + tau * tau));
        double c = 1.0 / std::sqrt(1.0 + t * t);
        double s = t * c;
        for (int k = 0; k < n; ++k) {
          if (k == p || k == q) continue;
          double akp = a[static_cast<size_t>(k) * n + p];
          double akq = a[static_cast<size_t>(k) * n + q];
          double nkp = c * akp - s * akq;
          double nkq = s * akp + c * akq;
          a[static_cast<size_t>(k) * n + p] = nkp;
          a[static_cast<size_t>(p) * n + k] = nkp;
          a[static_cast<size_t>(k) * n + q] = nkq;
          a[static_cast<size_t>(q) * n + k] = nkq;
          double vkp = vmat[static_cast<size_t>(k) * n + p];
          double vkq = vmat[static_cast<size_t>(k) * n + q];
          vmat[static_cast<size_t>(k) * n + p] = c * vkp - s * vkq;
          vmat[static_cast<size_t>(k) * n + q] = s * vkp + c * vkq;
        }
        double app2 = a[static_cast<size_t>(p) * n + p];
        double aqq2 = a[static_cast<size_t>(q) * n + q];
        double apq2 = a[static_cast<size_t>(p) * n + q];
        a[static_cast<size_t>(p) * n + p] =
            c * c * app2 - 2.0 * s * c * apq2 + s * s * aqq2;
        a[static_cast<size_t>(q) * n + q] =
            s * s * app2 + 2.0 * s * c * apq2 + c * c * aqq2;
        a[static_cast<size_t>(p) * n + q] = 0.0;
        a[static_cast<size_t>(q) * n + p] = 0.0;
        for (int k = 0; k < n; ++k) {
          double vkp = vmat[static_cast<size_t>(k) * n + p];
          double vkq = vmat[static_cast<size_t>(k) * n + q];
          vmat[static_cast<size_t>(k) * n + p] = c * vkp - s * vkq;
          vmat[static_cast<size_t>(k) * n + q] = s * vkp + c * vkq;
        }
      }
    }
  }
  for (int i = 0; i < n; ++i) ev[i] = a[static_cast<size_t>(i) * n + i];
}

// Generic primal-dual active-set solve in one coordinate system.
inline PdasOutput run_pdas(const CsrMatrix& m, const double* lin,
                           const double* lo, const double* hi,
                           const std::vector<char>& fixed_mask,
                           const std::vector<int>& order,
                           const std::vector<double>& init,
                           int max_iter, double inner_tol,
                           int refine_passes, double refine_rel_tol,
                           long long& global_facts) {
  const int n = m.n;
  PdasOutput out;
  out.y = init;
  out.cls.assign(n, static_cast<unsigned char>(Cls::Free));
  std::vector<double> g(n), zfree, rhs;
  std::vector<int> loc_map(n, -1);
  std::vector<uint64_t> sig_history;
  sig_history.reserve(16);
  bool g_carry = false;

  for (int iter = 0; iter < max_iter; ++iter) {
    out.iterations = iter + 1;
    // The post-solve gradient of the previous iteration is at the same y
    // that starts this iteration, so reuse it (one full matvec per step).
    if (!g_carry) {
      csr_matvec(m, out.y.data(), g.data());
      for (int i = 0; i < n; ++i) g[i] += lin[i];
    }

    uint64_t sig = 0x9e3779b97f4a7c15ULL;
    for (int i = 0; i < n; ++i) {
      if (fixed_mask[i]) {
        out.cls[i] = static_cast<unsigned char>(Cls::Fixed);
        out.y[i] = lo[i];
      } else {
        const double w = out.y[i] - g[i];
        if (w <= lo[i]) {
          out.cls[i] = static_cast<unsigned char>(Cls::Low);
          out.y[i] = lo[i];
        } else if (w >= hi[i]) {
          out.cls[i] = static_cast<unsigned char>(Cls::Up);
          out.y[i] = hi[i];
        } else {
          out.cls[i] = static_cast<unsigned char>(Cls::Free);
        }
      }
      uint64_t b = static_cast<uint64_t>(out.cls[i]) + 1;
      sig ^= b + (sig << 6) + (sig >> 2);
    }
    bool repeated = false;
    for (uint64_t s : sig_history)
      if (s == sig) repeated = true;
    sig_history.push_back(sig);
    if (sig_history.size() > 24) sig_history.erase(sig_history.begin());

    out.free_nodes.clear();
    std::fill(loc_map.begin(), loc_map.end(), -1);
    for (int k = 0; k < n; ++k) {
      const int node = order[k];
      if (out.cls[node] == static_cast<unsigned char>(Cls::Free)) {
        loc_map[node] = static_cast<int>(out.free_nodes.size());
        out.free_nodes.push_back(node);
      }
    }
    const int mf = static_cast<int>(out.free_nodes.size());

    CscMatrix af;
    std::unique_ptr<FaceSolver> fs;
    std::vector<double> active_contrib;
    if (mf > 0) {
      // Fused submatrix build + active-side contribution for the reduced RHS.
      af = build_face_csc(m, out.free_nodes, loc_map, out.y.data(),
                         active_contrib);
      rhs.assign(mf, 0.0);
      for (int k = 0; k < mf; ++k)
        rhs[k] = -lin[out.free_nodes[k]] - active_contrib[k];
      fs = make_face_solver();
      ++out.factorizations;
      ++global_facts;
      bool indefinite = false;
      if (!fs->factor(af, indefinite)) {
        out.factor_ok = false;
        out.indefinite = indefinite;
        out.converged = false;
        return out;
      }
      zfree.resize(mf);
      fs->solve(rhs.data(), zfree.data());
      for (int k = 0; k < mf; ++k) out.y[out.free_nodes[k]] = zfree[k];
    }

    // Projected residual at the new iterate.
    csr_matvec(m, out.y.data(), g.data());
    double rho = 0.0;
    for (int i = 0; i < n; ++i) {
      g[i] += lin[i];
      const double p = clamp_bounds(out.y[i] - g[i], lo[i], hi[i]);
      rho = std::max(rho, std::abs(out.y[i] - p));
    }
    out.residual_inf = rho;
    g_carry = true;

    if (std::getenv("BOXQP_PDAS_TRACE")) {
      std::fprintf(stderr, "[pdas] iter=%d mf=%d rho=%.3e repeated=%d\n",
                   iter + 1, mf, rho,
                   static_cast<int>(repeated));
    }
    const bool last_iter = (iter + 1 >= max_iter);
    if (rho <= inner_tol || repeated || last_iter) {
      // High-accuracy polish of the terminal face system.
      if (refine_passes > 0 && mf > 0) {
        fs->refine(af, rhs.data(), zfree, refine_passes, refine_rel_tol);
        for (int k = 0; k < mf; ++k) out.y[out.free_nodes[k]] = zfree[k];
        csr_matvec(m, out.y.data(), g.data());
        rho = 0.0;
        for (int i = 0; i < n; ++i) {
          g[i] += lin[i];
          const double p = clamp_bounds(out.y[i] - g[i], lo[i], hi[i]);
          rho = std::max(rho, std::abs(out.y[i] - p));
        }
        out.residual_inf = rho;
      }
      out.converged = rho <= inner_tol;
      return out;
    }
  }
  out.converged = out.residual_inf <= inner_tol;
  return out;
}

struct BatchCore {
  Options opt;
  Status setup_status = Status::InternalError;
  std::string setup_message;
  int n = 0;

  CsrMatrix H;                 // normalized symmetric CSR, original scale
  CsrMatrix A;                  // same structure, scaled values A = S H S
  std::vector<double> scale;    // S
  std::vector<double> inv_scale;
  std::vector<double> lb;       // scaled lower bounds
  std::vector<double> ub;       // scaled upper bounds
  std::vector<double> orig_l;
  std::vector<double> orig_u;
  std::vector<char> fixed_mask;
  std::vector<signed char> rec_policy; // -1 d<=0, 0 free, +1 d>=0, 2 pinned
  std::vector<int> order;
  std::vector<int> rank;

  // Spectral null space of the scaled matrix (small n only), for the
  // per-RHS unbounded-below decision.
  std::vector<std::vector<double>> null_vecs;

  bool has_warm = false;
  std::vector<double> warm_z;

  long long total_iterations = 0;
  long long total_factorizations = 0;
  double setup_time_ms = 0.0;
  double total_solve_ms = 0.0;

  BatchCore(const Problem& p, const Options& o) : opt(o) {
    const double t0 = now_seconds();
    setup(p);
    setup_time_ms = (now_seconds() - t0) * 1e3;
  }

  void fail(Status s, std::string msg) {
    setup_status = s;
    setup_message = std::move(msg);
  }

  void setup(const Problem& p) {
    n = p.n;
    if (n <= 0) return fail(Status::InvalidIndex, "n must be positive");
    if (p.row_ptr == nullptr) return fail(Status::InvalidIndex, "row_ptr is null");
    if (p.lower == nullptr || p.upper == nullptr)
      return fail(Status::InvalidIndex, "lower/upper arrays are null");
    const int nnz = p.nnz;
    if (nnz < 0) return fail(Status::InvalidIndex, "nnz is negative");
    if (nnz > 0 && (p.col_idx == nullptr || p.h_value == nullptr))
      return fail(Status::InvalidIndex, "CSR arrays are null");

    if (p.row_ptr[0] != 0 || p.row_ptr[n] != nnz)
      return fail(Status::InvalidIndex,
                  "row_ptr[0] must be 0 and row_ptr[n] must equal nnz");
    for (int i = 0; i < n; ++i) {
      if (p.row_ptr[i] < 0 || p.row_ptr[i + 1] < p.row_ptr[i])
        return fail(Status::InvalidIndex, "row_ptr is not monotone");
      for (int q = p.row_ptr[i]; q < p.row_ptr[i + 1]; ++q) {
        const int j = p.col_idx[q];
        if (j < 0 || j >= n)
          return fail(Status::InvalidIndex, "column index out of range");
        if (!std::isfinite(p.h_value[q]))
          return fail(Status::InvalidNumerics,
                      "H contains NaN or infinity");
      }
    }

    orig_l.assign(n, 0.0);
    orig_u.assign(n, 0.0);
    fixed_mask.assign(n, 0);
    rec_policy.assign(n, 2);
    for (int i = 0; i < n; ++i) {
      const double l = p.lower[i];
      const double u = p.upper[i];
      if (std::isnan(l) || std::isnan(u))
        return fail(Status::InvalidNumerics, "bounds contain NaN");
      if (!std::isfinite(l) && l != -kInf)
        return fail(Status::InvalidNumerics, "lower bound is non-finite");
      if (!std::isfinite(u) && u != kInf)
        return fail(Status::InvalidNumerics, "upper bound is non-finite");
      if (std::isinf(l) && l != -kInf)
        return fail(Status::InvalidBounds,
                    "lower bound may only be finite or -infinity");
      if (std::isinf(u) && u != kInf)
        return fail(Status::InvalidBounds,
                    "upper bound may only be finite or +infinity");
      if (!(l <= u))
        return fail(Status::InvalidBounds,
                    "some lower bound is greater than upper bound");
      orig_l[i] = l;
      orig_u[i] = u;
      fixed_mask[i] = (l == u) && std::isfinite(l);
      if (!std::isfinite(l) && !std::isfinite(u))
        rec_policy[i] = 0; // both open
      else if (!std::isfinite(l))
        rec_policy[i] = -1; // l=-inf, u finite: d <= 0
      else if (!std::isfinite(u))
        rec_policy[i] = 1; // l finite, u=+inf: d >= 0
      else
        rec_policy[i] = 2; // both finite: pinned in recession
    }

    // Copy and normalize the raw CSR (sort rows, merge duplicates).
    CsrMatrix raw;
    raw.n = n;
    raw.row_ptr.assign(p.row_ptr, p.row_ptr + n + 1);
    raw.col_idx.assign(p.col_idx, p.col_idx + nnz);
    raw.values.assign(p.h_value, p.h_value + nnz);
    CsrMatrix H0 = normalize_csr_sorted(raw);

    const MatrixStorage storage =
        opt.storage == MatrixStorage::Auto ? p.storage : opt.storage;
    CsrMatrix Hsym;
    Status sym_status = build_symmetric(H0, storage, Hsym);
    if (sym_status != Status::Solved) {
      setup_status = sym_status;
      setup_message = status_message(sym_status);
      return;
    }
    H = std::move(Hsym);

    // Diagonal inspection + PSD sanity + initial diagonal scaling.
    std::vector<double> diag(n, 0.0);
    double max_diag = 0.0;
    for (int i = 0; i < n; ++i) {
      bool found = false;
      double d = csr_lookup(H, i, i, &found);
      if (!found) d = 0.0;
      diag[i] = d;
      max_diag = std::max(max_diag, std::abs(d));
    }
    const double diag_scale = std::max(1.0, max_diag);
    const double neg_tol = opt.pivot_tol * diag_scale;
    for (int i = 0; i < n; ++i) {
      if (diag[i] < -neg_tol) {
        return fail(Status::NotPositiveSemidefinite,
                    "symmetric matrix has a negative diagonal entry");
      }
      if (diag[i] < 0.0) diag[i] = 0.0;
      if (diag[i] == 0.0) {
        double row_max = 0.0;
        for (int q = H.row_ptr[i]; q < H.row_ptr[i + 1]; ++q) {
          if (H.col_idx[q] != i) row_max = std::max(row_max, std::abs(H.values[q]));
        }
        if (row_max > 1e-10 * diag_scale) {
          return fail(Status::NotPositiveSemidefinite,
                      "zero diagonal with coupled off-diagonal entries (indefinite)");
        }
      }
    }

    scale.assign(n, 1.0);
    const double diag_floor = 1e-14 * diag_scale;
    for (int i = 0; i < n; ++i) {
      double d = std::max(diag[i], diag_floor);
      scale[i] = 1.0 / std::sqrt(d);
    }
    // A few Ruiz max-norm equilibration passes for ten-order diagonal scales.
    for (int ruiz = 0; ruiz < 3; ++ruiz) {
      std::vector<double> row_max(n, 0.0);
      for (int i = 0; i < n; ++i) {
        for (int q = H.row_ptr[i]; q < H.row_ptr[i + 1]; ++q) {
          const int j = H.col_idx[q];
          double aij = H.values[q] * scale[i] * scale[j];
          row_max[i] = std::max(row_max[i], std::abs(aij));
        }
      }
      for (int i = 0; i < n; ++i) {
        if (row_max[i] > 0.0) scale[i] /= std::sqrt(row_max[i]);
      }
    }
    inv_scale.resize(n);
    lb.resize(n);
    ub.resize(n);
    for (int i = 0; i < n; ++i) {
      inv_scale[i] = 1.0 / scale[i];
      lb[i] = orig_l[i] * inv_scale[i];
      ub[i] = orig_u[i] * inv_scale[i];
    }

    A.n = n;
    A.row_ptr = H.row_ptr;
    A.col_idx = H.col_idx;
    A.values.resize(H.nnz());
    for (int i = 0; i < n; ++i) {
      for (int q = H.row_ptr[i]; q < H.row_ptr[i + 1]; ++q) {
        const int j = H.col_idx[q];
        A.values[q] = H.values[q] * scale[i] * scale[j];
      }
    }

    if (opt.ordering == 0) {
      order.resize(n);
      for (int i = 0; i < n; ++i) order[i] = i;
    } else {
#if defined(BOXQP_HAVE_ACCELERATE) && defined(__APPLE__)
      // The Accelerate face factors apply their own AMD-style ordering, so
      // the inherited full order only sequences the free-list construction.
      order.resize(n);
      for (int i = 0; i < n; ++i) order[i] = i;
#else
      order = minimum_degree_order(H);
#endif
    }
    rank.resize(n);
    for (int k = 0; k < n; ++k) rank[order[k]] = k;

    // Small matrices: exact dense spectral classification + null space.
    if (n <= 128) {
      std::vector<double> dense(static_cast<size_t>(n) * n, 0.0);
      for (int i = 0; i < n; ++i)
        for (int q = A.row_ptr[i]; q < A.row_ptr[i + 1]; ++q)
          dense[static_cast<size_t>(i) * n + A.col_idx[q]] = A.values[q];
      std::vector<double> ev, vmat;
      jacobi_eigen(dense, n, ev, vmat);
      double lam_min = *std::min_element(ev.begin(), ev.end());
      double lam_max = *std::max_element(ev.begin(), ev.end());
      double escale = std::max(1.0, std::max(std::abs(lam_min), std::abs(lam_max)));
      if (lam_min < -1e-10 * escale) {
        return fail(Status::NotPositiveSemidefinite,
                    "matrix has a negative eigenvalue (indefinite/negative definite)");
      }
      for (int k = 0; k < n; ++k) {
        if (ev[k] <= 1e-9 * escale) {
          std::vector<double> v(n);
          for (int i = 0; i < n; ++i) v[i] = vmat[static_cast<size_t>(i) * n + k];
          null_vecs.push_back(std::move(v));
        }
      }
    }

    setup_status = Status::Solved;
    setup_message.clear();
    warm_z.assign(n, 0.0);
  }

  static Status build_symmetric(const CsrMatrix& h0, MatrixStorage storage,
                                CsrMatrix& out) {
    const int n = h0.n;
    const int off_total = [&] {
      int c = 0;
      for (int i = 0; i < n; ++i)
        for (int q = h0.row_ptr[i]; q < h0.row_ptr[i + 1]; ++q)
          if (h0.col_idx[q] != i) ++c;
      return c;
    }();

    if (storage == MatrixStorage::Auto) {
      if (off_total == 0) {
        storage = MatrixStorage::Full;
      } else {
        int reciprocal = 0;
        int pos_sign = 0, neg_sign = 0;
        for (int i = 0; i < n; ++i) {
          for (int q = h0.row_ptr[i]; q < h0.row_ptr[i + 1]; ++q) {
            const int j = h0.col_idx[q];
            if (j == i) continue;
            bool found = false;
            csr_lookup(h0, j, i, &found);
            if (found) ++reciprocal;
            if (j > i) ++pos_sign;
            else ++neg_sign;
          }
        }
        if (reciprocal * 2 >= off_total) {
          storage = MatrixStorage::Full;
        } else {
          storage = (pos_sign >= neg_sign) ? MatrixStorage::Upper
                                          : MatrixStorage::Lower;
        }
      }
    }

    std::vector<std::vector<std::pair<int, double>>> rows(n);
    double max_abs = 1.0;
    for (int i = 0; i < n; ++i)
      for (int q = h0.row_ptr[i]; q < h0.row_ptr[i + 1]; ++q)
        max_abs = std::max(max_abs, std::abs(h0.values[q]));
    const double sym_tol = 1e-9 * max_abs;

    if (storage == MatrixStorage::Full) {
      for (int i = 0; i < n; ++i) {
        for (int q = h0.row_ptr[i]; q < h0.row_ptr[i + 1]; ++q) {
          const int j = h0.col_idx[q];
          const double v = h0.values[q];
          if (i == j) {
            rows[i].emplace_back(j, v);
          } else if (i < j) {
            bool found = false;
            const double vt = csr_lookup(h0, j, i, &found);
            if (!found)
              return Status::AsymmetricMatrix;
            if (std::abs(v - vt) > sym_tol &&
                std::abs(v - vt) > 1e-12 * std::max(1.0, std::max(std::abs(v), std::abs(vt))))
              return Status::AsymmetricMatrix;
            const double vs = 0.5 * (v + vt);
            rows[i].emplace_back(j, vs);
            rows[j].emplace_back(i, vs);
          }
        }
      }
    } else {
      for (int i = 0; i < n; ++i) {
        for (int q = h0.row_ptr[i]; q < h0.row_ptr[i + 1]; ++q) {
          const int j = h0.col_idx[q];
          const double v = h0.values[q];
          rows[i].emplace_back(j, v);
          if (i != j) rows[j].emplace_back(i, v);
        }
      }
    }

    out.n = n;
    out.row_ptr.assign(n + 1, 0);
    for (int i = 0; i < n; ++i) {
      auto& vec = rows[i];
      std::sort(vec.begin(), vec.end(),
                [](const auto& a, const auto& b) { return a.first < b.first; });
      out.row_ptr[i] = static_cast<int>(out.col_idx.size());
      for (size_t k = 0; k < vec.size();) {
        int j = vec[k].first;
        double sum = 0.0;
        while (k < vec.size() && vec[k].first == j) {
          sum += vec[k].second;
          ++k;
        }
        out.col_idx.push_back(j);
        out.values.push_back(sum);
      }
    }
    out.row_ptr[n] = static_cast<int>(out.col_idx.size());
    return Status::Solved;
  }

  bool check_unbounded(const double* c, std::string& msg) {
    if (null_vecs.empty()) return false;
    std::vector<double> b(n);
    double bnorm = 0.0;
    for (int i = 0; i < n; ++i) {
      b[i] = scale[i] * c[i];
      bnorm = std::max(bnorm, std::abs(b[i]));
    }
    for (const auto& v : null_vecs) {
      double vnorm = 0.0;
      for (double x : v) vnorm = std::max(vnorm, std::abs(x));
      const double ftol = 1e-9 * std::max(1.0, vnorm);
      for (int sign = 0; sign < 2; ++sign) {
        const double s = sign == 0 ? 1.0 : -1.0;
        bool feasible = true;
        double bd = 0.0;
        for (int i = 0; i < n; ++i) {
          const double d = s * v[i];
          const int pol = rec_policy[i];
          if (pol == 2) {
            if (std::abs(d) > ftol) { feasible = false; break; }
          } else if (pol == 1) {
            if (d < -ftol) { feasible = false; break; }
          } else if (pol == -1) {
            if (d > ftol) { feasible = false; break; }
          }
          bd += b[i] * d;
        }
        if (feasible && bd < -1e-10 * std::max(1.0, bnorm * vnorm)) {
          msg = "objective is unbounded below along a null-space recession direction";
          return true;
        }
      }
    }
    return false;
  }

  Result solve_one(const double* c) {
    const double t0 = now_seconds();
    Result res;
    res.x.assign(n, 0.0);

    if (setup_status != Status::Solved) {
      res.status = setup_status;
      res.message = setup_message;
      res.solve_time_ms = (now_seconds() - t0) * 1e3;
      return res;
    }
    for (int i = 0; i < n; ++i) {
      if (!std::isfinite(c[i])) {
        res.status = Status::InvalidNumerics;
        res.message = "linear term c contains NaN or infinity";
        res.solve_time_ms = (now_seconds() - t0) * 1e3;
        return res;
      }
    }

    std::string unb_msg;
    if (check_unbounded(c, unb_msg)) {
      res.status = Status::Unbounded;
      res.message = unb_msg;
      res.solve_time_ms = (now_seconds() - t0) * 1e3;
      return res;
    }

    std::vector<double> z_init(n);
    if (has_warm) {
      z_init = warm_z;
      for (int i = 0; i < n; ++i) z_init[i] = clamp_bounds(z_init[i], lb[i], ub[i]);
    } else {
      for (int i = 0; i < n; ++i) z_init[i] = clamp_bounds(0.0, lb[i], ub[i]);
    }

    long long facts_before = total_factorizations;
    std::vector<double> b(n);
    for (int i = 0; i < n; ++i) b[i] = scale[i] * c[i];
    PdasOutput pz = run_pdas(
        A, b.data(), lb.data(), ub.data(), fixed_mask, order, z_init,
        opt.max_active_iterations, 1e-10, 2, 1e-14,
        total_factorizations);
    total_iterations += pz.iterations;

    if (!pz.factor_ok) {
      Result r;
      r.status = pz.indefinite ? Status::NotPositiveSemidefinite
                               : Status::Singular;
      r.message = pz.indefinite
                      ? "LDL pivot indicates an indefinite matrix"
                      : "singular pivot during active-set solve";
      r.solve_time_ms = (now_seconds() - t0) * 1e3;
      return r;
    }

    // Map scaled solution back to original coordinates and enforce bounds.
    std::vector<double> x(n);
    for (int i = 0; i < n; ++i) {
      switch (static_cast<Cls>(pz.cls[i])) {
        case Cls::Low: x[i] = orig_l[i]; break;
        case Cls::Up: x[i] = orig_u[i]; break;
        case Cls::Fixed: x[i] = orig_l[i]; break;
        case Cls::Free: x[i] = scale[i] * pz.y[i]; break;
      }
      x[i] = clamp_bounds(x[i], orig_l[i], orig_u[i]);
    }

    AuditResult audit = audit_original(x, c);
    std::vector<unsigned char> final_cls = pz.cls;

    // Definitive original-coordinate terminal face solve on the identified
    // active set, with long-double refinement.  Keep whichever of the scaled
    // mapping and this polish has the smaller original residual.
    std::vector<double> x_scaled = x;
    AuditResult audit_scaled = audit;
    if (audit.rho_inf > opt.residual_tol) {
      const std::vector<int>& nodes = pz.free_nodes;
      const int mf = static_cast<int>(nodes.size());
      if (mf > 0) {
        std::vector<int> loc_map(n, -1);
        for (int k = 0; k < mf; ++k) loc_map[nodes[k]] = k;
        std::vector<double> xa(n, 0.0);
        for (int i = 0; i < n; ++i) {
          if (pz.cls[i] == static_cast<unsigned char>(Cls::Low)) xa[i] = orig_l[i];
          else if (pz.cls[i] == static_cast<unsigned char>(Cls::Up)) xa[i] = orig_u[i];
          else if (pz.cls[i] == static_cast<unsigned char>(Cls::Fixed)) xa[i] = orig_l[i];
        }
        std::vector<double> hxa(n);
        csr_matvec(H, xa.data(), hxa.data());
        std::vector<double> rhs(mf);
        for (int k = 0; k < mf; ++k) {
          const int node = nodes[k];
          rhs[k] = -c[node] - hxa[node];
        }
        CscMatrix afO = build_sub_csc(H, nodes, loc_map);
        std::unique_ptr<FaceSolver> fs = make_face_solver();
        ++total_factorizations;
        bool indef = false;
        if (fs->factor(afO, indef)) {
          std::vector<double> xf(mf);
          fs->solve(rhs.data(), xf.data());
          fs->refine(afO, rhs.data(), xf, 3, 1e-13);
          for (int k = 0; k < mf; ++k) x[nodes[k]] = xf[k];
          for (int i = 0; i < n; ++i) x[i] = clamp_bounds(x[i], orig_l[i], orig_u[i]);
          AuditResult audit_pol = audit_original(x, c);
          if (audit_pol.rho_inf <= audit_scaled.rho_inf &&
              std::isfinite(audit_pol.rho_inf)) {
            audit = audit_pol;
          } else {
            x = x_scaled;
            audit = audit_scaled;
          }
        }
      }
    }

    // Final strict feasibility projection (bitwise closed interval).
    for (int i = 0; i < n; ++i) x[i] = clamp_bounds(x[i], orig_l[i], orig_u[i]);
    audit = audit_original(x, c);

    res.x = std::move(x);
    res.objective = audit.objective;
    res.residual_inf = audit.rho_inf;
    res.residual_l2 = audit.rho_l2;
    res.residual_rel = audit.rho_rel;
    for (int i = 0; i < n; ++i) {
      switch (static_cast<Cls>(final_cls[i])) {
        case Cls::Fixed: ++res.fixed_count; break;
        case Cls::Low: ++res.lower_active_count; break;
        case Cls::Up: ++res.upper_active_count; break;
        case Cls::Free: ++res.free_count; break;
      }
    }
    res.active_iterations = pz.iterations;
    res.factorizations = static_cast<int>(total_factorizations - facts_before);
    res.solve_time_ms = (now_seconds() - t0) * 1e3;
    total_solve_ms += res.solve_time_ms;

    const double tol = opt.residual_tol;
    if (audit.rho_inf < tol && std::isfinite(audit.rho_inf)) {
      res.status = Status::Solved;
      res.message = "ok";
    } else {
      res.status = Status::MaxIterations;
      res.message = "residual tolerance not reached: rho_inf=" +
                    std::to_string(audit.rho_inf);
    }

    // Warm start for the next RHS: z = x / S in scaled coordinates.
    warm_z.resize(n);
    for (int i = 0; i < n; ++i)
      warm_z[i] = clamp_bounds(res.x[i] * inv_scale[i], lb[i], ub[i]);
    has_warm = true;
    return res;
  }

  std::vector<double> scaled_c(const double* c) {
    std::vector<double> b(n);
    for (int i = 0; i < n; ++i) b[i] = scale[i] * c[i];
    return b;
  }

  struct AuditResult {
    double rho_inf = 0.0;
    double rho_l2 = 0.0;
    double rho_rel = 0.0;
    double objective = 0.0;
  };

  AuditResult audit_original(const std::vector<double>& x, const double* c) {
    AuditResult a;
    std::vector<double> hx(n);
    csr_matvec(H, x.data(), hx.data());
    double rho2 = 0.0;
    double ginf = 0.0;
    double quad = 0.0;
    double lin = 0.0;
    for (int i = 0; i < n; ++i) {
      const double xi = x[i];
      const double g = c[i] + hx[i];
      ginf = std::max(ginf, std::abs(g));
      double p = xi - g;
      p = clamp_bounds(p, orig_l[i], orig_u[i]);
      const double r = xi - p;
      a.rho_inf = std::max(a.rho_inf, std::abs(r));
      rho2 += r * r;
      quad += xi * hx[i];
      lin += c[i] * xi;
    }
    a.rho_l2 = std::sqrt(rho2);
    a.rho_rel = a.rho_inf / std::max(1.0, ginf);
    a.objective = 0.5 * quad + lin;
    return a;
  }
};

} // namespace boxqp::core
