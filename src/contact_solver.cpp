#include "ccs/coulomb_contact_solver.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <utility>

#include "contact_operator.hpp"
#include "mass_operator.hpp"

namespace ccs {
namespace {

using u32 = std::uint32_t;

bool finite_vec(const std::vector<double>& v) {
  for (double x : v)
    if (!std::isfinite(x)) return false;
  return true;
}

double norm_inf(const double* v, std::size_t n) {
  double m = 0.0;
  for (std::size_t i = 0; i < n; ++i) m = std::max(m, std::abs(v[i]));
  return m;
}

double norm2(const double* v, std::size_t n) {
  double s = 0.0;
  for (std::size_t i = 0; i < n; ++i) s += v[i] * v[i];
  return std::sqrt(s);
}

double dot(const double* a, const double* b, std::size_t n) {
  double s = 0.0;
  for (std::size_t i = 0; i < n; ++i) s += a[i] * b[i];
  return s;
}

void mat3_mul(const double* a, const double* b, double* out) {
  for (u32 i = 0; i < 3; ++i) {
    for (u32 j = 0; j < 3; ++j) {
      out[3 * i + j] = a[3 * i] * b[j] + a[3 * i + 1] * b[3 + j] +
                       a[3 * i + 2] * b[6 + j];
    }
  }
}

// A * B^T
void mat3_mul_transpose_b(const double* a, const double* b, double* out) {
  for (u32 i = 0; i < 3; ++i) {
    for (u32 j = 0; j < 3; ++j) {
      out[3 * i + j] = a[3 * i] * b[3 * j] +
                       a[3 * i + 1] * b[3 * j + 1] +
                       a[3 * i + 2] * b[3 * j + 2];
    }
  }
}

// Coulomb contact proximal map. The normal component is projected onto R+ and
// the tangential component onto the disk of radius mu*lambda_n. This is not
// the Euclidean projection onto the friction cone: the disk projection encodes
// the non-associated maximum-dissipation flow rule
//     v_t = -alpha lambda_t, alpha >= 0.
// The returned P is a generalized derivative of the map with respect to z =
// lambda - w.
void contact_prox(double l0, double l1, double l2, double w0, double w1,
                  double w2, double mu, double prox[3], double P[9]) {
  const double z0 = l0 - w0;
  const double z1 = l1 - w1;
  const double z2 = l2 - w2;
  for (u32 i = 0; i < 9; ++i) P[i] = 0.0;

  if (!(z0 > 0.0)) {
    prox[0] = prox[1] = prox[2] = 0.0;
    return;
  }

  const double tn = std::sqrt(z1 * z1 + z2 * z2);
  const double radius = mu * z0;
  prox[0] = z0;

  if (!(radius > 0.0)) {
    prox[1] = prox[2] = 0.0;
    P[0] = 1.0;
    return;
  }
  if (tn <= radius || tn == 0.0) {
    prox[1] = z1;
    prox[2] = z2;
    P[0] = 1.0;
    P[4] = 1.0;
    P[8] = 1.0;
    return;
  }

  const double u1 = z1 / tn;
  const double u2 = z2 / tn;
  const double scale = radius / tn;
  prox[1] = radius * u1;
  prox[2] = radius * u2;
  P[0] = 1.0;
  P[3] = mu * u1;
  P[6] = mu * u2;
  P[4] = scale * (1.0 - u1 * u1);
  P[5] = -scale * u1 * u2;
  P[7] = -scale * u1 * u2;
  P[8] = scale * (1.0 - u2 * u2);
}

struct Ilu0 {
  u32 n = 0;
  std::vector<u32> row_ptr;
  std::vector<u32> col_ind;
  std::vector<u32> diag_pos;
  std::vector<double> values;
  std::vector<double> diag;
  std::vector<double> y;
  std::vector<double> x;

  bool setup(const std::vector<std::vector<u32>>& rows, std::string* error) {
    n = static_cast<u32>(rows.size());
    row_ptr.assign(static_cast<std::size_t>(n) + 1ull, 0);
    col_ind.clear();
    diag_pos.assign(n, 0);
    for (u32 i = 0; i < n; ++i) {
      auto cols = rows[i];
      std::sort(cols.begin(), cols.end());
      cols.erase(std::unique(cols.begin(), cols.end()), cols.end());
      bool has_diag = false;
      for (u32 c : cols) has_diag = has_diag || c == i;
      if (!has_diag) cols.push_back(i);
      std::sort(cols.begin(), cols.end());
      for (u32 c : cols) {
        if (c == i) diag_pos[i] = static_cast<u32>(col_ind.size());
        col_ind.push_back(c);
      }
      row_ptr[i + 1] = static_cast<u32>(col_ind.size());
    }
    if (col_ind.size() != row_ptr[n]) {
      if (error) *error = "internal ILU pattern error";
      return false;
    }
    values.assign(col_ind.size(), 0.0);
    diag.assign(n, 1.0);
    y.assign(n, 0.0);
    x.assign(n, 0.0);
    return true;
  }

  u32 find_pos(u32 row, u32 column) const {
    auto b = col_ind.begin() + row_ptr[row];
    auto e = col_ind.begin() + row_ptr[row + 1];
    auto it = std::lower_bound(b, e, column);
    if (it == e || *it != column) return std::numeric_limits<u32>::max();
    return static_cast<u32>(it - col_ind.begin());
  }

  void set_block(u32 row_base, u32 col_base, const double* block) {
    for (u32 r = 0; r < 3u; ++r) {
      u32 row = row_base + r;
      for (u32 s = 0; s < 3u; ++s) {
        u32 pos = find_pos(row, col_base + s);
        if (pos != std::numeric_limits<u32>::max())
          values[pos] = block[3 * r + s];
      }
    }
  }

  bool factor(double pivot_floor) {
    for (u32 i = 0; i < n; ++i) {
      const u32 r0 = row_ptr[i], r1 = row_ptr[i + 1], dp = diag_pos[i];
      for (u32 p = r0; p < r1; ++p) {
        const u32 j = col_ind[p];
        double s = values[p];
        if (j < i) {
          for (u32 q = r0; q < p; ++q) {
            const u32 k = col_ind[q];
            const u32 up = find_pos(k, j);
            if (up != std::numeric_limits<u32>::max())
              s -= values[q] * values[up];
          }
          const double dj = diag[j];
          if (!(std::abs(dj) > 0.0)) return false;
          values[p] = s / dj;
        } else {
          // U_ij = A_ij - sum_{k<i} L_ik U_kj. For the diagonal as well as
          // upper entries only the strictly lower part of row i is used.
          for (u32 q = r0; q < dp; ++q) {
            const u32 k = col_ind[q];
            const u32 up = find_pos(k, j);
            if (up != std::numeric_limits<u32>::max())
              s -= values[q] * values[up];
          }
          values[p] = s;
          if (j == i) {
            if (std::abs(s) < pivot_floor) {
              const double sign = s < 0.0 ? -1.0 : 1.0;
              values[p] = (sign == 0.0 ? 1.0 : sign) * pivot_floor;
            }
            diag[i] = values[p];
          }
        }
      }
      if (!std::isfinite(diag[i]) || diag[i] == 0.0) return false;
    }
    return true;
  }

  void apply(const double* rhs, double* out) {
    for (u32 i = 0; i < n; ++i) {
      double s = rhs[i];
      for (u32 p = row_ptr[i]; p < row_ptr[i + 1]; ++p) {
        const u32 j = col_ind[p];
        if (j >= i) break;
        s -= values[p] * y[j];
      }
      y[i] = s;
    }
    for (u32 ii = n; ii-- > 0;) {
      double s = y[ii];
      for (u32 p = row_ptr[ii]; p < row_ptr[ii + 1]; ++p) {
        const u32 j = col_ind[p];
        if (j <= ii) continue;
        s -= values[p] * x[j];
      }
      x[ii] = s / diag[ii];
      out[ii] = x[ii];
    }
  }
};

}  // namespace

struct CoulombContactSolver::Impl {
  SolverConfig config;
  bool prepared = false;
  std::string error;
  Solution out;

  detail::MassOperator mass;
  detail::ContactOperator A;

  u32 ndof = 0;
  u32 nc = 0;
  u32 nrows = 0;
  u32 prepared_contacts = 0;
  int prepared_mass_kind = -1;
  std::size_t prepared_row_ptr_size = 0;

  std::vector<double> b;
  std::vector<double> mu;
  std::vector<double> lambda;
  std::vector<double> lambda_trial;
  std::vector<double> w;
  std::vector<double> w_trial;
  std::vector<double> f;
  std::vector<double> f_trial;
  std::vector<double> delta;
  std::vector<double> newton_rhs;
  std::vector<double> ax;
  std::vector<double> P;
  std::vector<double> P_trial;
  std::vector<double> normal_shift;
  std::vector<double> jv_post;
  std::vector<double> rhs_ndof;
  std::vector<double> dv_ndof;
  std::vector<double> base_velocity;
  std::vector<double> momentum_lhs;

  std::vector<double> gmres_v;
  std::vector<double> gmres_h;
  std::vector<double> gmres_cs;
  std::vector<double> gmres_sn;
  std::vector<double> gmres_g;
  std::vector<double> gmres_y;
  std::vector<double> gmres_z;
  std::vector<double> gmres_scratch;

  Ilu0 ilu;
  u32 gmres_restart = 1;
  double a_diag_max = 1.0;
  double last_newton_residual = 0.0;

  void clear_error() { error.clear(); }

  bool validate(const Problem& p) {
    if (p.n_dof == 0) {
      error = "n_dof must be positive";
      return false;
    }
    if (p.mass_kind != 0 && p.mass_kind != 1) {
      error = "unknown mass kind";
      return false;
    }
    if (p.initial_velocity.size() != p.n_dof ||
        !finite_vec(p.initial_velocity)) {
      error = "initial velocity must be finite and have length n_dof";
      return false;
    }
    if (p.contact_rows.row_ptr.empty() ||
        (p.contact_rows.row_ptr.size() - 1) % 3u != 0) {
      error = "contact row count must be a multiple of three";
      return false;
    }
    const u32 contacts =
        static_cast<u32>((p.contact_rows.row_ptr.size() - 1) / 3u);
    if (p.gap_velocity.size() != static_cast<std::size_t>(contacts) * 3ull ||
        !finite_vec(p.gap_velocity)) {
      error = "gap velocity must be finite with three entries per contact";
      return false;
    }
    if (p.friction.size() != contacts || !finite_vec(p.friction)) {
      error = "friction must be finite with one entry per contact";
      return false;
    }
    for (double m : p.friction)
      if (!(m >= 0.0)) {
        error = "friction coefficients must be non-negative";
        return false;
      }
    if (!p.restitution.empty()) {
      if (p.restitution.size() != contacts || !finite_vec(p.restitution)) {
        error = "restitution must be finite with one entry per contact";
        return false;
      }
      for (double e : p.restitution)
        if (!(e >= 0.0 && e <= 1.0)) {
          error = "restitution must lie in [0,1]";
          return false;
        }
    }
    if (p.contact_rows.row_ptr[0] != 0 ||
        p.contact_rows.row_ptr.back() != p.contact_rows.col_ind.size() ||
        p.contact_rows.col_ind.size() != p.contact_rows.values.size() ||
        !finite_vec(p.contact_rows.values)) {
      error = "invalid or non-finite contact Jacobian";
      return false;
    }
    for (u32 d : p.contact_rows.col_ind)
      if (d >= p.n_dof) {
        error = "contact Jacobian column out of range";
        return false;
      }
    return true;
  }

  void allocate(const Problem& p) {
    ndof = p.n_dof;
    nc = static_cast<u32>((p.contact_rows.row_ptr.size() - 1) / 3u);
    nrows = 3u * nc;
    prepared_contacts = nc;
    prepared_mass_kind = p.mass_kind;
    prepared_row_ptr_size = p.contact_rows.row_ptr.size();

    b.assign(nrows, 0.0);
    mu.assign(nc, 0.0);
    lambda.assign(nrows, 0.0);
    lambda_trial.assign(nrows, 0.0);
    w.assign(nrows, 0.0);
    w_trial.assign(nrows, 0.0);
    f.assign(nrows, 0.0);
    f_trial.assign(nrows, 0.0);
    delta.assign(nrows, 0.0);
    newton_rhs.assign(nrows, 0.0);
    ax.assign(nrows, 0.0);
    P.assign(static_cast<std::size_t>(nc) * 9ull, 0.0);
    P_trial.assign(static_cast<std::size_t>(nc) * 9ull, 0.0);
    normal_shift.assign(nc, 0.0);
    jv_post.assign(nrows, 0.0);
    rhs_ndof.assign(ndof, 0.0);
    dv_ndof.assign(ndof, 0.0);
    base_velocity.assign(ndof, 0.0);
    momentum_lhs.assign(ndof, 0.0);

    out.generalized_velocity.assign(ndof, 0.0);
    out.contact_impulse.assign(nrows, 0.0);
    out.contact_velocity.assign(nrows, 0.0);
    out.state.assign(nc, ContactState::Separated);
    out.certificate = Certificate{};

    gmres_restart = std::max<u32>(
        1u, std::min(config.gmres_restart, std::max<u32>(1u, nrows)));
    gmres_v.assign(static_cast<std::size_t>(gmres_restart + 1u) * nrows, 0.0);
    gmres_h.assign(static_cast<std::size_t>(gmres_restart + 1u) * gmres_restart,
                   0.0);
    gmres_cs.assign(gmres_restart, 0.0);
    gmres_sn.assign(gmres_restart, 0.0);
    gmres_g.assign(static_cast<std::size_t>(gmres_restart) + 1ull, 0.0);
    gmres_y.assign(gmres_restart, 0.0);
    gmres_z.assign(nrows, 0.0);
    gmres_scratch.assign(nrows, 0.0);
  }

  bool build_ilu_pattern() {
    std::vector<std::vector<u32>> rows(nrows);
    const auto& prp = A.pair_row_ptr();
    const auto& pcols = A.pair_cols();
    for (u32 c = 0; c < nc; ++c) {
      for (u32 r = 0; r < 3u; ++r) {
        for (u32 s = 0; s < 3u; ++s) rows[3 * c + r].push_back(3 * c + s);
      }
      for (u32 k = prp[c]; k < prp[c + 1]; ++k) {
        const u32 d = pcols[k];
        for (u32 r = 0; r < 3u; ++r) {
          for (u32 s = 0; s < 3u; ++s) {
            rows[3 * c + r].push_back(3 * d + s);
            rows[3 * d + r].push_back(3 * c + s);
          }
        }
      }
    }
    return ilu.setup(rows, &error);
  }

  void prepare_b(const Problem& p) {
    std::copy(p.friction.begin(), p.friction.end(), mu.begin());
    std::copy(p.gap_velocity.begin(), p.gap_velocity.end(), b.begin());
    for (u32 c = 0; c < nc; ++c) {
      const double e = p.restitution.empty() ? 0.0 : p.restitution[c];
      const double wn = p.gap_velocity[3ull * c];
      const double shift = (e > 0.0 && wn < 0.0) ? e * wn : 0.0;
      normal_shift[c] = shift;
      b[3ull * c] = wn + shift;
    }
  }

  void evaluate(const double* lam, double* wout, double* fout, double* pblocks,
                double& fnorm) {
    A.apply(lam, wout);
    for (u32 i = 0; i < nrows; ++i) wout[i] += b[i];
    double m = 0.0;
    for (u32 c = 0; c < nc; ++c) {
      double prox[3], Pc[9];
      const double* l = lam + 3ull * c;
      const double* wc = wout + 3ull * c;
      contact_prox(l[0], l[1], l[2], wc[0], wc[1], wc[2], mu[c], prox, Pc);
      double* fc = fout + 3ull * c;
      double* pc = pblocks + static_cast<std::size_t>(c) * 9ull;
      for (u32 r = 0; r < 3u; ++r) {
        fc[r] = l[r] - prox[r];
        m = std::max(m, std::abs(fc[r]));
      }
      for (u32 r = 0; r < 9u; ++r) pc[r] = Pc[r];
    }
    fnorm = m;
  }

  void assemble_ilu(const double* pblocks) {
    std::fill(ilu.values.begin(), ilu.values.end(), 0.0);
    const auto& prp = A.pair_row_ptr();
    const auto& pcols = A.pair_cols();
    const double* av = A.pair_values();
    const double* ad = A.diagonal_blocks();

    for (u32 c = 0; c < nc; ++c) {
      const double* Pc = pblocks + static_cast<std::size_t>(c) * 9ull;
      const double* aii = ad + static_cast<std::size_t>(c) * 9ull;
      double pii[9], block[9];
      mat3_mul(Pc, aii, pii);
      for (u32 r = 0; r < 3u; ++r) {
        for (u32 s = 0; s < 3u; ++s) {
          block[3 * r + s] = (r == s ? 1.0 : 0.0) - Pc[3 * r + s] +
                             pii[3 * r + s];
        }
      }
      ilu.set_block(3 * c, 3 * c, block);
    }

    for (u32 c = 0; c < nc; ++c) {
      const double* Pc = pblocks + static_cast<std::size_t>(c) * 9ull;
      for (u32 k = prp[c]; k < prp[c + 1]; ++k) {
        const u32 d = pcols[k];
        const double* Pd = pblocks + static_cast<std::size_t>(d) * 9ull;
        const double* B = av + static_cast<std::size_t>(k) * 9ull;
        double up[9], low[9];
        mat3_mul(Pc, B, up);
        mat3_mul_transpose_b(Pd, B, low);
        ilu.set_block(3 * c, 3 * d, up);
        ilu.set_block(3 * d, 3 * c, low);
      }
    }
  }

  void apply_jacobian(const double* x, double* y) {
    A.apply(x, ax.data());
    for (u32 c = 0; c < nc; ++c) {
      const double* Pc = P.data() + static_cast<std::size_t>(c) * 9ull;
      const double* xc = x + 3ull * c;
      const double* ac = ax.data() + 3ull * c;
      double* yc = y + 3ull * c;
      for (u32 r = 0; r < 3u; ++r) {
        double s0 = 0.0, s1 = 0.0;
        for (u32 q = 0; q < 3u; ++q) {
          s0 += Pc[3 * r + q] * xc[q];
          s1 += Pc[3 * r + q] * ac[q];
        }
        yc[r] = xc[r] - s0 + s1;
      }
    }
  }

  bool gmres_solve(const double* rhs, double* out, u32* iterations) {
    if (nrows == 0) return true;
    const double rhs_norm = norm2(rhs, nrows);
    const double tol_abs =
        std::max(1.0e-18, config.gmres_tolerance * rhs_norm);
    std::fill(out, out + nrows, 0.0);
    u32 total = 0;
    const u32 max_total = config.max_gmres_iterations;

    for (u32 cycle = 0; cycle < config.max_gmres_cycles; ++cycle) {
      apply_jacobian(out, gmres_scratch.data());
      for (u32 i = 0; i < nrows; ++i)
        gmres_z[i] = rhs[i] - gmres_scratch[i];
      const double beta = norm2(gmres_z.data(), nrows);
      if (beta <= tol_abs) {
        *iterations = total;
        return true;
      }
      for (u32 i = 0; i < nrows; ++i)
        gmres_v[i] = gmres_z[i] / beta;
      std::fill(gmres_h.begin(), gmres_h.end(), 0.0);
      std::fill(gmres_g.begin(), gmres_g.end(), 0.0);
      gmres_g[0] = beta;

      u32 used = 0;
      bool breakdown = false;
      for (u32 j = 0; j < gmres_restart && total < max_total; ++j, ++total) {
        const double* vj = gmres_v.data() + static_cast<std::size_t>(j) * nrows;
        ilu.apply(vj, gmres_z.data());
        apply_jacobian(gmres_z.data(), gmres_scratch.data());
        double* wj = gmres_scratch.data();
        for (u32 i = 0; i <= j; ++i) {
          const double* vi =
              gmres_v.data() + static_cast<std::size_t>(i) * nrows;
          const double h = dot(wj, vi, nrows);
          gmres_h[static_cast<std::size_t>(i) * gmres_restart + j] = h;
          for (u32 k = 0; k < nrows; ++k) wj[k] -= h * vi[k];
        }
        const double hnext = norm2(wj, nrows);
        gmres_h[static_cast<std::size_t>(j + 1u) * gmres_restart + j] = hnext;
        if (hnext <= 1.0e-300) {
          breakdown = true;
          used = j + 1u;
          break;
        }
        double* vn =
            gmres_v.data() + static_cast<std::size_t>(j + 1u) * nrows;
        for (u32 k = 0; k < nrows; ++k) vn[k] = wj[k] / hnext;

        for (u32 i = 0; i < j; ++i) {
          const double t =
              gmres_cs[i] * gmres_h[static_cast<std::size_t>(i) * gmres_restart + j] +
              gmres_sn[i] *
                  gmres_h[static_cast<std::size_t>(i + 1u) * gmres_restart + j];
          gmres_h[static_cast<std::size_t>(i + 1u) * gmres_restart + j] =
              -gmres_sn[i] *
                  gmres_h[static_cast<std::size_t>(i) * gmres_restart + j] +
              gmres_cs[i] *
                  gmres_h[static_cast<std::size_t>(i + 1u) * gmres_restart + j];
          gmres_h[static_cast<std::size_t>(i) * gmres_restart + j] = t;
        }
        const double a =
            gmres_h[static_cast<std::size_t>(j) * gmres_restart + j];
        const double b =
            gmres_h[static_cast<std::size_t>(j + 1u) * gmres_restart + j];
        const double rr = std::hypot(a, b);
        if (rr <= 1.0e-300) {
          breakdown = true;
          used = j + 1u;
          break;
        }
        const double c = a / rr, s = b / rr;
        gmres_cs[j] = c;
        gmres_sn[j] = s;
        gmres_h[static_cast<std::size_t>(j) * gmres_restart + j] = rr;
        gmres_h[static_cast<std::size_t>(j + 1u) * gmres_restart + j] = 0.0;
        const double gj = gmres_g[j];
        gmres_g[j] = c * gj;
        gmres_g[j + 1u] = -s * gj;
        used = j + 1u;
        if (std::abs(gmres_g[j + 1u]) <= tol_abs) break;
      }
      if (used == 0) {
        *iterations = total;
        return false;
      }
      for (u32 i = used; i-- > 0;) {
        double s = gmres_g[i];
        for (u32 k = i + 1u; k < used; ++k)
          s -= gmres_h[static_cast<std::size_t>(i) * gmres_restart + k] *
               gmres_y[k];
        const double hii =
            gmres_h[static_cast<std::size_t>(i) * gmres_restart + i];
        gmres_y[i] = (hii == 0.0) ? 0.0 : s / hii;
      }
      std::fill(gmres_z.begin(), gmres_z.end(), 0.0);
      for (u32 i = 0; i < used; ++i) {
        const double* vi =
            gmres_v.data() + static_cast<std::size_t>(i) * nrows;
        const double yi = gmres_y[i];
        for (u32 k = 0; k < nrows; ++k) gmres_z[k] += yi * vi[k];
      }
      ilu.apply(gmres_z.data(), gmres_scratch.data());
      for (u32 i = 0; i < nrows; ++i) out[i] += gmres_scratch[i];
      if (breakdown) break;
    }

    apply_jacobian(out, gmres_scratch.data());
    for (u32 i = 0; i < nrows; ++i)
      gmres_z[i] = rhs[i] - gmres_scratch[i];
    const bool ok = norm2(gmres_z.data(), nrows) <=
                    std::max(tol_abs, 10.0 * config.gmres_tolerance * rhs_norm);
    *iterations = total;
    return ok;
  }

  bool newton(u32* iterations, u32* linear_iterations, double& final_residual) {
    evaluate(lambda.data(), w.data(), f.data(), P.data(), final_residual);
    const double scale = std::max(1.0, norm_inf(b.data(), nrows));
    const double tol_abs = std::max(1.0e-15, config.newton_tolerance * scale);
    if (final_residual <= tol_abs) {
      *iterations = 0;
      return true;
    }

    u32 total_linear = 0;
    for (u32 iter = 0; iter < config.max_newton_iterations; ++iter) {
      assemble_ilu(P.data());
      const double pivot = std::max(1.0e-14, config.regularization * a_diag_max);
      if (!ilu.factor(pivot)) return false;
      for (u32 i = 0; i < nrows; ++i) newton_rhs[i] = -f[i];
      u32 lin_it = 0;
      gmres_solve(newton_rhs.data(), delta.data(), &lin_it);
      total_linear += lin_it;

      bool accepted = false;
      double alpha = 1.0;
      const double current = final_residual;
      for (u32 ls = 0; ls < 24u; ++ls) {
        for (u32 i = 0; i < nrows; ++i)
          lambda_trial[i] = lambda[i] + alpha * delta[i];
        double trial_norm = 0.0;
        evaluate(lambda_trial.data(), w_trial.data(), f_trial.data(),
                 P_trial.data(), trial_norm);
        if (trial_norm <= current * (1.0 - 1.0e-4 * alpha) ||
            trial_norm <= tol_abs) {
          std::swap(lambda, lambda_trial);
          std::swap(w, w_trial);
          std::swap(f, f_trial);
          std::swap(P, P_trial);
          final_residual = trial_norm;
          accepted = true;
          break;
        }
        alpha *= 0.5;
      }

      if (!accepted) {
        // Robust fallback: a contact-law fixed-point step. The step is
        // under-relaxed so it cannot overshoot the diagonal scale of A.
        double tau = 1.0 / std::max(1.0e-12, 8.0 * a_diag_max);
        for (u32 c = 0; c < nc; ++c) {
          double prox[3];
          const double* l = lambda.data() + 3ull * c;
          const double* wc = w.data() + 3ull * c;
          contact_prox(l[0] - tau * wc[0], l[1] - tau * wc[1],
                       l[2] - tau * wc[2], 0.0, 0.0, 0.0, mu[c], prox,
                       P_trial.data() + static_cast<std::size_t>(c) * 9ull);
          for (u32 r = 0; r < 3u; ++r) lambda_trial[3ull * c + r] = prox[r];
        }
        double trial_norm = 0.0;
        evaluate(lambda_trial.data(), w_trial.data(), f_trial.data(),
                 P_trial.data(), trial_norm);
        if (trial_norm < final_residual) {
          std::swap(lambda, lambda_trial);
          std::swap(w, w_trial);
          std::swap(f, f_trial);
          std::swap(P, P_trial);
          final_residual = trial_norm;
          accepted = true;
        }
      }
      if (!accepted) break;
      if (final_residual <= tol_abs) {
        *iterations = iter + 1u;
        *linear_iterations = total_linear;
        return true;
      }
    }
    *iterations = config.max_newton_iterations;
    *linear_iterations = total_linear;
    return final_residual <= std::max(tol_abs * 10.0, 1.0e-12 * scale);
  }

  void finalize_solution(const Problem& p, double wall_seconds,
                         u32 newton_iterations, u32 linear_iterations,
                         double final_residual) {
    std::copy(p.initial_velocity.begin(), p.initial_velocity.end(),
              base_velocity.begin());
    std::fill(rhs_ndof.begin(), rhs_ndof.end(), 0.0);
    const auto& rowp = A.contact_row_ptr();
    const auto& coli = A.contact_col_ind();
    const auto& vals = A.contact_values();
    for (u32 row = 0; row < nrows; ++row) {
      const double lm = lambda[row];
      for (u32 q = rowp[row]; q < rowp[row + 1]; ++q)
        rhs_ndof[coli[q]] += vals[q] * lm;
    }
    mass.apply_inverse(rhs_ndof.data(), dv_ndof.data());
    for (u32 i = 0; i < ndof; ++i)
      out.generalized_velocity[i] = base_velocity[i] + dv_ndof[i];

    for (u32 row = 0; row < nrows; ++row) {
      double s = 0.0;
      for (u32 q = rowp[row]; q < rowp[row + 1]; ++q)
        s += vals[q] * out.generalized_velocity[coli[q]];
      jv_post[row] = s;
    }
    std::copy(lambda.begin(), lambda.end(), out.contact_impulse.begin());
    std::copy(jv_post.begin(), jv_post.end(), out.contact_velocity.begin());

    Certificate cert{};
    cert.newton_iterations = newton_iterations;
    cert.gmres_iterations = linear_iterations;
    cert.max_contact_residual = final_residual;
    cert.wall_time_seconds = wall_seconds;

    double max_lambda = 0.0;
    for (double v : lambda) max_lambda = std::max(max_lambda, std::abs(v));
    const double imp_tol = 2.0e-12 * std::max(1.0, max_lambda);
    double min_lam_n = std::numeric_limits<double>::max();
    double min_wn = std::numeric_limits<double>::max();

    for (u32 c = 0; c < nc; ++c) {
      const double* l = lambda.data() + 3ull * c;
      const double* wi = w.data() + 3ull * c;
      const double* wp = jv_post.data() + 3ull * c;
      const double radius = mu[c] * l[0];
      const double tan_norm = std::hypot(l[1], l[2]);
      const double wt_norm = std::hypot(wi[1], wi[2]);
      const double wn_internal = wi[0];
      const double wn_actual = wp[0];
      const double cone = std::max(0.0, tan_norm - radius);
      cert.max_friction_cone_violation =
          std::max(cert.max_friction_cone_violation, cone);
      cert.max_normal_complementarity =
          std::max(cert.max_normal_complementarity,
                   std::abs(l[0] * wn_internal));
      min_lam_n = std::min(min_lam_n, l[0]);
      min_wn = std::min(min_wn, wn_actual);

      ContactState state = ContactState::Separated;
      if (l[0] > imp_tol || tan_norm > imp_tol) {
        const bool boundary = mu[c] > 0.0 &&
                              std::abs(tan_norm - radius) <=
                                  5.0e-10 * std::max(1.0, radius);
        if ((mu[c] == 0.0 && wt_norm > 1.0e-12) ||
            (boundary && wt_norm > 1.0e-12)) {
          state = ContactState::Sliding;
        } else {
          state = ContactState::Sticking;
        }
      }
      out.state[c] = state;
      if (state == ContactState::Separated) {
        ++cert.separated_contacts;
      } else if (state == ContactState::Sticking) {
        ++cert.sticking_contacts;
      } else {
        ++cert.sliding_contacts;
        cert.max_slip_boundary_error =
            std::max(cert.max_slip_boundary_error,
                     std::abs(tan_norm - radius));
        cert.max_slip_normal_velocity =
            std::max(cert.max_slip_normal_velocity,
                     std::abs(wn_internal));
        if (mu[c] > 0.0 && tan_norm > 1.0e-14 && wt_norm > 1.0e-14) {
          const double cosine =
              (-l[1] * wi[1] - l[2] * wi[2]) / (tan_norm * wt_norm);
          cert.max_slip_alignment_error =
              std::max(cert.max_slip_alignment_error,
                       std::max(0.0, 1.0 - cosine));
        }
      }
    }
    if (nc == 0) {
      cert.min_normal_impulse = 0.0;
      cert.min_normal_separation_velocity = 0.0;
    } else {
      cert.min_normal_impulse = min_lam_n;
      cert.min_normal_separation_velocity = min_wn;
    }

    std::copy(out.generalized_velocity.begin(),
              out.generalized_velocity.end(), dv_ndof.begin());
    for (u32 i = 0; i < ndof; ++i) dv_ndof[i] -= base_velocity[i];
    mass.apply(dv_ndof.data(), momentum_lhs.data());
    double momentum_res = 0.0;
    double momentum_scale = 1.0;
    for (u32 i = 0; i < ndof; ++i) {
      momentum_res = std::max(momentum_res,
                              std::abs(momentum_lhs[i] - rhs_ndof[i]));
      momentum_scale = std::max(
          momentum_scale,
          std::max(std::abs(momentum_lhs[i]), std::abs(rhs_ndof[i])));
    }
    cert.momentum_balance_relative_error = momentum_res / momentum_scale;

    double kin_error = 0.0;
    for (u32 c = 0; c < nc; ++c) {
      for (u32 r = 0; r < 3u; ++r) {
        const double expected =
            w[3ull * c + r] - (r == 0 ? normal_shift[c] : 0.0);
        kin_error = std::max(kin_error,
                             std::abs(jv_post[3ull * c + r] - expected));
      }
    }
    cert.kinematics_absolute_error = kin_error;

    const bool normal_ok =
        cert.max_normal_complementarity <= 1.0e-12 &&
        cert.min_normal_impulse >= -1.0e-12 &&
        cert.min_normal_separation_velocity >= -1.0e-12;
    const bool cone_ok = cert.max_friction_cone_violation <= 1.0e-12;
    const bool slip_ok =
        cert.max_slip_boundary_error <= 1.0e-12 &&
        cert.max_slip_alignment_error <= 1.0e-11 &&
        cert.max_slip_normal_velocity <= 1.0e-11;
    cert.feasible = normal_ok && cone_ok && slip_ok &&
                    cert.momentum_balance_relative_error <= 1.0e-12 &&
                    cert.kinematics_absolute_error <= 1.0e-11;
    out.certificate = cert;
  }

  Status solve_impl(const Problem& p) {
    const auto start = std::chrono::steady_clock::now();
    clear_error();
    if (!prepared) {
      error = "solver has not been prepared";
      return Status::NotPrepared;
    }
    if (!validate(p)) return Status::InvalidArgument;
    if (p.n_dof != ndof || p.mass_kind != prepared_mass_kind ||
        p.contact_rows.row_ptr.size() != prepared_row_ptr_size ||
        static_cast<u32>((p.contact_rows.row_ptr.size() - 1) / 3u) !=
            prepared_contacts ||
        !A.topology_matches(p)) {
      error = "problem topology or mass values changed; call prepare() again";
      return Status::NeedsPrepare;
    }

    prepare_b(p);
    A.refresh_values(p, mass);
    a_diag_max = 1.0e-300;
    {
      const double* d = A.diagonal_blocks();
      for (u32 c = 0; c < nc; ++c) {
        for (u32 r = 0; r < 3u; ++r)
          a_diag_max = std::max(a_diag_max, std::abs(d[static_cast<std::size_t>(c) * 9ull + 4ull * r]));
      }
    }

    if (nc == 0) {
      std::fill(lambda.begin(), lambda.end(), 0.0);
      finalize_solution(p, 0.0, 0, 0, 0.0);
      const auto end = std::chrono::steady_clock::now();
      out.certificate.wall_time_seconds =
          std::chrono::duration<double>(end - start).count();
      return Status::Ok;
    }

    if (!config.use_warm_start) std::fill(lambda.begin(), lambda.end(), 0.0);
    u32 niter = 0, liter = 0;
    double fres = 0.0;
    bool ok = newton(&niter, &liter, fres);
    if (!ok && config.use_warm_start) {
      // A stale warm start can occasionally lead to a poor active set. Retry
      // from the origin before reporting failure.
      std::fill(lambda.begin(), lambda.end(), 0.0);
      u32 n2 = 0, l2 = 0;
      double f2 = 0.0;
      const bool ok2 = newton(&n2, &l2, f2);
      niter += n2;
      liter += l2;
      fres = f2;
      ok = ok2;
    }
    const auto end = std::chrono::steady_clock::now();
    const double wall = std::chrono::duration<double>(end - start).count();
    finalize_solution(p, wall, niter, liter, fres);
    last_newton_residual = fres;
    if (!ok && !out.certificate.feasible) return Status::MaxIterations;
    return Status::Ok;
  }
};

CoulombContactSolver::CoulombContactSolver() : impl_(new Impl()) {}

CoulombContactSolver::CoulombContactSolver(const SolverConfig& config)
    : impl_(new Impl()) {
  impl_->config = config;
}

CoulombContactSolver::~CoulombContactSolver() = default;

CoulombContactSolver::CoulombContactSolver(CoulombContactSolver&&) noexcept =
    default;
CoulombContactSolver& CoulombContactSolver::operator=(
    CoulombContactSolver&&) noexcept = default;

Status CoulombContactSolver::prepare(const Problem& problem) {
  impl_->clear_error();
  impl_->prepared = false;
  if (!impl_->validate(problem)) return Status::InvalidArgument;
  if (!impl_->mass.setup(problem, &impl_->error))
    return Status::InvalidArgument;
  if (!impl_->A.setup(problem, impl_->mass, &impl_->error))
    return Status::InvalidArgument;
  impl_->allocate(problem);
  if (!impl_->build_ilu_pattern()) return Status::OutOfMemory;
  impl_->prepared = true;
  return Status::Ok;
}

Status CoulombContactSolver::solve(const Problem& problem) {
  return impl_->solve_impl(problem);
}

const Solution& CoulombContactSolver::solution() const noexcept {
  return impl_->out;
}

const std::string& CoulombContactSolver::last_error() const noexcept {
  return impl_->error;
}

const SolverConfig& CoulombContactSolver::config() const noexcept {
  return impl_->config;
}

void CoulombContactSolver::set_config(const SolverConfig& config) {
  impl_->config = config;
  impl_->prepared = false;
}

}  // namespace ccs
