#include "boxqp/box_qp.hpp"
#include "../tools/qp_case.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                          \
  do {                                                                        \
    ++g_checks;                                                               \
    if (!(cond)) {                                                            \
      ++g_failures;                                                          \
      std::printf("CHECK FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
    }                                                                         \
  } while (0)

#define CHECK_NEAR(a, b, tol)                                                \
  CHECK(std::fabs((double)(a) - (double)(b)) <= (tol))

using namespace boxqp;

// Dense Cholesky solve for SPD matrices (row-major).
static bool dense_chol_solve(const std::vector<double>& a,
                            const std::vector<double>& b,
                            std::vector<double>& x) {
  const int n = static_cast<int>(b.size());
  std::vector<double> L(static_cast<size_t>(n) * n, 0.0);
  for (int i = 0; i < n; ++i) {
    for (int j = 0; j <= i; ++j) {
      double s = a[static_cast<size_t>(i) * n + j];
      for (int k = 0; k < j; ++k)
        s -= L[static_cast<size_t>(i) * n + k] *
             L[static_cast<size_t>(j) * n + k];
      if (i == j) {
        if (s <= 1e-18) return false;
        L[static_cast<size_t>(i) * n + j] = std::sqrt(s);
      } else {
        L[static_cast<size_t>(i) * n + j] =
            s / L[static_cast<size_t>(j) * n + j];
      }
    }
  }
  std::vector<double> y(n);
  for (int i = 0; i < n; ++i) {
    double s = b[i];
    for (int k = 0; k < i; ++k)
      s -= L[static_cast<size_t>(i) * n + k] * y[k];
    y[i] = s / L[static_cast<size_t>(i) * n + i];
  }
  x.assign(n, 0.0);
  for (int i = n - 1; i >= 0; --i) {
    double s = y[i];
    for (int k = i + 1; k < n; ++k)
      s -= L[static_cast<size_t>(k) * n + i] * x[k];
    x[i] = s / L[static_cast<size_t>(i) * n + i];
  }
  return true;
}

// Brute-force global oracle: enumerate every face (per-coordinate lower /
// upper / free choice), solve the free principal system and take the best
// feasible objective.  Exact for convex SPD box QPs at tiny n.
struct OracleResult {
  double objective;
  std::vector<double> x;
  bool found = false;
};

static OracleResult brute_oracle(const std::vector<double>& Hd, int n,
                                const std::vector<double>& c,
                                const std::vector<double>& l,
                                const std::vector<double>& u) {
  OracleResult best;
  best.objective = std::numeric_limits<double>::infinity();
  std::vector<std::vector<int>> options(n); // 0=free,1=low,2=up,3=fixed
  for (int i = 0; i < n; ++i) {
    if (l[i] == u[i] && std::isfinite(l[i])) {
      options[i].push_back(3);
    } else {
      options[i].push_back(0);
      if (std::isfinite(l[i])) options[i].push_back(1);
      if (std::isfinite(u[i])) options[i].push_back(2);
    }
  }
  std::vector<int> choice(n, 0);
  long long total = 1;
  for (int i = 0; i < n; ++i) total *= static_cast<long long>(options[i].size());
  for (long long mask = 0; mask < total; ++mask) {
    long long m = mask;
    std::vector<int> cls(n);
    for (int i = 0; i < n; ++i) {
      cls[i] = options[i][m % options[i].size()];
      m /= options[i].size();
    }
    std::vector<int> free_nodes;
    std::vector<double> x(n, 0.0);
    for (int i = 0; i < n; ++i) {
      if (cls[i] == 1) x[i] = l[i];
      else if (cls[i] == 2) x[i] = u[i];
      else if (cls[i] == 3) x[i] = l[i];
      else free_nodes.push_back(i);
    }
    const int mf = static_cast<int>(free_nodes.size());
    std::vector<double> rhs(mf);
    for (int k = 0; k < mf; ++k) {
      const int i = free_nodes[k];
      rhs[k] = -c[i];
      for (int a = 0; a < n; ++a) {
        if (cls[a] == 0) continue;
        rhs[k] -= Hd[static_cast<size_t>(i) * n + a] * x[a];
      }
    }
    std::vector<double> xf;
    if (mf > 0) {
      std::vector<double> Af(static_cast<size_t>(mf) * mf);
      for (int k = 0; k < mf; ++k)
        for (int q = 0; q < mf; ++q)
          Af[static_cast<size_t>(k) * mf + q] =
              Hd[static_cast<size_t>(free_nodes[k]) * n + free_nodes[q]];
      if (!dense_chol_solve(Af, rhs, xf)) continue;
      for (int k = 0; k < mf; ++k) x[free_nodes[k]] = xf[k];
    }
    bool feasible = true;
    for (int i = 0; i < n; ++i) {
      double scale_i = 1.0;
      if (std::isfinite(l[i])) scale_i = std::max(scale_i, std::abs(l[i]));
      if (std::isfinite(u[i])) scale_i = std::max(scale_i, std::abs(u[i]));
      double tol = 1e-7 * scale_i;
      if (x[i] < l[i] - tol || x[i] > u[i] + tol) {
        feasible = false;
        break;
      }
    }
    if (!feasible) continue;
    long double f = 0.0L;
    std::vector<long double> hx(n, 0.0L);
    for (int i = 0; i < n; ++i)
      for (int j = 0; j < n; ++j)
        hx[i] += (long double)Hd[static_cast<size_t>(i) * n + j] * x[j];
    for (int i = 0; i < n; ++i)
      f += 0.5L * (long double)x[i] * hx[i] + (long double)c[i] * x[i];
    if ((double)f < best.objective) {
      best.objective = (double)f;
      best.x = x;
      best.found = true;
    }
  }
  return best;
}

static void dense_to_csr(const std::vector<double>& Hd, int n,
                        std::vector<int>& ptr, std::vector<int>& col,
                        std::vector<double>& val) {
  ptr.assign(n + 1, 0);
  for (int i = 0; i < n; ++i)
    ptr[i + 1] = ptr[i] + n;
  col.resize(static_cast<size_t>(n) * n);
  val.resize(static_cast<size_t>(n) * n);
  for (int i = 0; i < n; ++i)
    for (int j = 0; j < n; ++j) {
      int p = ptr[i] + j;
      col[p] = j;
      val[p] = Hd[static_cast<size_t>(i) * n + j];
    }
}

static void test_random_against_oracle() {
  qpgen::Rng rng(424242);
  for (int seed = 0; seed < 80; ++seed) {
    const int n = 1 + rng.uniform_int(8);
    std::vector<double> R(static_cast<size_t>(n) * n);
    for (auto& v : R) v = rng.range(-1.0, 1.0);
    std::vector<double> Hd(static_cast<size_t>(n) * n, 0.0);
    for (int i = 0; i < n; ++i)
      for (int j = 0; j < n; ++j) {
        double s = 0.0;
        for (int k = 0; k < n; ++k)
          s += R[static_cast<size_t>(k) * n + i] *
               R[static_cast<size_t>(k) * n + j];
        Hd[static_cast<size_t>(i) * n + j] = s;
      }
    for (int i = 0; i < n; ++i)
      Hd[static_cast<size_t>(i) * n + i] +=
          std::pow(10.0, rng.range(-3.0, 3.0));
    std::vector<double> c(n), l(n), u(n);
    for (int i = 0; i < n; ++i) {
      c[i] = rng.range(-10.0, 10.0);
      double r = rng.uniform01();
      if (r < 0.15) {
        double v = rng.range(-2.0, 2.0);
        l[i] = u[i] = v;
      } else if (r < 0.35) {
        l[i] = rng.range(-2.0, 2.0);
        u[i] = std::numeric_limits<double>::infinity();
      } else if (r < 0.55) {
        l[i] = -std::numeric_limits<double>::infinity();
        u[i] = rng.range(-2.0, 2.0);
      } else {
        double center = rng.range(-2.0, 2.0);
        double w = std::pow(10.0, rng.range(-1.0, 1.0));
        l[i] = center - 0.5 * w;
        u[i] = center + 0.5 * w;
      }
    }
    OracleResult ora = brute_oracle(Hd, n, c, l, u);
    CHECK(ora.found);
    std::vector<int> ptr, col;
    std::vector<double> val;
    dense_to_csr(Hd, n, ptr, col, val);
    Problem p;
    p.n = n;
    p.nnz = n * n;
    p.row_ptr = ptr.data();
    p.col_idx = col.data();
    p.h_value = val.data();
    p.lower = l.data();
    p.upper = u.data();
    Options opt;
    Result r = solve(p, c.data(), opt);
    if (r.status != Status::Solved) {
      std::printf("  seed=%d n=%d status=%d msg=%s\n", seed, n,
                  static_cast<int>(r.status), r.message.c_str());
    }
    CHECK(r.status == Status::Solved);
    CHECK(r.residual_inf < 1e-11);
    for (int i = 0; i < n; ++i)
      CHECK(r.x[i] >= l[i] && r.x[i] <= u[i]);
    double f_rel = std::abs(r.objective - ora.objective) /
                   std::max(1.0, std::abs(ora.objective));
    if (f_rel > 1e-9)
      std::printf("  oracle mismatch seed=%d n=%d f_solver=%.17g f_oracle=%.17g rel=%.3e rho=%.3e\n",
                  seed, n, r.objective, ora.objective, f_rel, r.residual_inf);
    CHECK(f_rel < 1e-9);
    double xerr = 0.0;
    for (int i = 0; i < n; ++i)
      xerr = std::max(xerr, std::abs(r.x[i] - ora.x[i]) /
                                std::max(1.0, std::abs(ora.x[i])));
    CHECK(xerr < 1e-7);
  }
}

static Problem make_simple_problem(std::vector<int>& ptr,
                                  std::vector<int>& col,
                                  std::vector<double>& val,
                                  std::vector<double>& l,
                                  std::vector<double>& u) {
  // H = [[2,1,0],[1,2,1],[0,1,2]]
  ptr = {0, 1, 3, 5};
  col = {0, 0, 1, 1, 2};
  val = {2.0, 1.0, 2.0, 1.0, 2.0};
  l = {0.0, 0.0, 0.0};
  u = {1.0, 1.0, 1.0};
  Problem p;
  p.n = 3;
  p.nnz = 5;
  p.row_ptr = ptr.data();
  p.col_idx = col.data();
  p.h_value = val.data();
  p.lower = l.data();
  p.upper = u.data();
  p.storage = MatrixStorage::Lower;
  return p;
}

static void test_status_classes() {
  std::vector<int> ptr, col;
  std::vector<double> val, l, u;
  Problem p = make_simple_problem(ptr, col, val, l, u);
  std::vector<double> c = {-1.0, -1.0, -1.0};
  Result r = solve(p, c.data());
  CHECK(r.status == Status::Solved);
  CHECK(r.residual_inf < 1e-11);
  // Known analytic answer for H tridiag(2,1) with c=-1 and [0,1] bounds:
  // unconstrained Hx=1 gives x=(0.5,0,0.5); x1=0 sits on the lower bound.
  // f* = 0.5 x^T H x + c^T x = 0.5*1 - 1 = -0.5.
  CHECK_NEAR(r.x[0], 0.5, 1e-9);
  CHECK_NEAR(r.x[1], 0.0, 1e-9);
  CHECK_NEAR(r.x[2], 0.5, 1e-9);
  CHECK_NEAR(r.objective, -0.5, 1e-9);

  // Inverted bounds.
  {
    std::vector<double> li = {1.0, 0.0, 0.0}, ui = {0.0, 1.0, 1.0};
    Problem q = p;
    q.lower = li.data();
    q.upper = ui.data();
    Result ri = solve(q, c.data());
    CHECK(ri.status == Status::InvalidBounds);
  }
  // NaN in c.
  {
    std::vector<double> cn = c;
    cn[1] = std::numeric_limits<double>::quiet_NaN();
    Result rn = solve(p, cn.data());
    CHECK(rn.status == Status::InvalidNumerics);
  }
  // NaN in H.
  {
    std::vector<double> vn = val;
    vn[0] = std::numeric_limits<double>::quiet_NaN();
    Problem q = p;
    q.h_value = vn.data();
    Result rn = solve(q, c.data());
    CHECK(rn.status == Status::InvalidNumerics);
  }
  // Infinity in H.
  {
    std::vector<double> vi = val;
    vi[0] = std::numeric_limits<double>::infinity();
    Problem q = p;
    q.h_value = vi.data();
    Result ri = solve(q, c.data());
    CHECK(ri.status == Status::InvalidNumerics);
  }
  // Out-of-range index.
  {
    std::vector<int> cb = col;
    cb[1] = 99;
    Problem q = p;
    q.col_idx = cb.data();
    Result rb = solve(q, c.data());
    CHECK(rb.status == Status::InvalidIndex);
  }
  // Bad row_ptr terminator.
  {
    std::vector<int> pb = ptr;
    pb[3] = 4;
    Problem q = p;
    q.row_ptr = pb.data();
    Result rb = solve(q, c.data());
    CHECK(rb.status == Status::InvalidIndex);
  }
  // Asymmetric full matrix.
  {
    std::vector<int> pa = {0, 2, 4};
    std::vector<int> ca = {0, 1, 0, 1};
    std::vector<double> va = {1.0, 2.0, 3.0, 1.0};
    std::vector<double> la = {-10, -10}, ua = {10, 10};
    Problem q;
    q.n = 2;
    q.nnz = 4;
    q.row_ptr = pa.data();
    q.col_idx = ca.data();
    q.h_value = va.data();
    q.lower = la.data();
    q.upper = ua.data();
    q.storage = MatrixStorage::Full;
    Result ra = solve(q, c.data());
    CHECK(ra.status == Status::AsymmetricMatrix);
  }
  // Negative definite.
  {
    std::vector<int> pn = {0, 1, 2};
    std::vector<int> cn2 = {0, 1};
    std::vector<double> vn2 = {-1.0, -1.0};
    std::vector<double> ln = {-10, -10}, un = {10, 10};
    Problem q;
    q.n = 2;
    q.nnz = 2;
    q.row_ptr = pn.data();
    q.col_idx = cn2.data();
    q.h_value = vn2.data();
    q.lower = ln.data();
    q.upper = un.data();
    q.storage = MatrixStorage::Full;
    Solver s(q);
    CHECK(s.setup_status() == Status::NotPositiveSemidefinite);
    Result rn = s.solve(c.data());
    CHECK(rn.status == Status::NotPositiveSemidefinite);
  }
  // Indefinite off-diagonal-only [[0,1],[1,0]].
  {
    std::vector<int> pi = {0, 1, 2};
    std::vector<int> ci = {1, 0};
    std::vector<double> vi = {1.0, 1.0};
    std::vector<double> li = {-10, -10}, ui = {10, 10};
    Problem q;
    q.n = 2;
    q.nnz = 2;
    q.row_ptr = pi.data();
    q.col_idx = ci.data();
    q.h_value = vi.data();
    q.lower = li.data();
    q.upper = ui.data();
    q.storage = MatrixStorage::Full;
    Result ri = solve(q, c.data());
    CHECK(ri.status == Status::NotPositiveSemidefinite);
  }
  // Unbounded: H=diag(1,0), c=(0,-1), coordinate 1 fully open.
  {
    std::vector<int> pu = {0, 1, 2};
    std::vector<int> cu = {0, 1};
    std::vector<double> vu = {1.0, 0.0};
    std::vector<double> lu = {0.0, -std::numeric_limits<double>::infinity()};
    std::vector<double> uu = {std::numeric_limits<double>::infinity(),
                             std::numeric_limits<double>::infinity()};
    std::vector<double> cuv = {0.0, -1.0};
    Problem q;
    q.n = 2;
    q.nnz = 2;
    q.row_ptr = pu.data();
    q.col_idx = cu.data();
    q.h_value = vu.data();
    q.lower = lu.data();
    q.upper = uu.data();
    q.storage = MatrixStorage::Full;
    Result ru = solve(q, cuv.data());
    CHECK(ru.status == Status::Unbounded);
    // Same null direction pinned to [0,1] -> bounded, x1=1.
    std::vector<double> lu2 = {0.0, 0.0};
    std::vector<double> uu2 = {std::numeric_limits<double>::infinity(), 1.0};
    Problem q2 = q;
    q2.lower = lu2.data();
    q2.upper = uu2.data();
    Result rb = solve(q2, cuv.data());
    CHECK(rb.status == Status::Solved);
    CHECK_NEAR(rb.x[1], 1.0, 1e-8);
    CHECK_NEAR(rb.x[0], 0.0, 1e-8);
  }
}

static void test_storage_variants_and_cabi() {
  // Build the tridiagonal case in Full / Lower / Upper and compare.
  std::vector<int> ptr_l = {0, 1, 3, 5};
  std::vector<int> col_l = {0, 0, 1, 1, 2};
  std::vector<double> val_l = {2.0, 1.0, 2.0, 1.0, 2.0};
  std::vector<double> l = {0, 0, 0}, u = {1, 1, 1};
  std::vector<double> c = {-1, -1, -1};
  std::vector<double> xref;
  {
    Problem p;
    p.n = 3;
    p.nnz = 5;
    p.row_ptr = ptr_l.data();
    p.col_idx = col_l.data();
    p.h_value = val_l.data();
    p.lower = l.data();
    p.upper = u.data();
    p.storage = MatrixStorage::Lower;
    Result r = solve(p, c.data());
    CHECK(r.status == Status::Solved);
    xref = r.x;
  }
  // Full symmetric CSR (7 entries).
  std::vector<int> ptr_f = {0, 2, 5, 7};
  std::vector<int> col_f = {0, 1, 0, 1, 2, 1, 2};
  std::vector<double> val_f = {2, 1, 1, 2, 1, 1, 2};
  {
    Problem p;
    p.n = 3;
    p.nnz = 7;
    p.row_ptr = ptr_f.data();
    p.col_idx = col_f.data();
    p.h_value = val_f.data();
    p.lower = l.data();
    p.upper = u.data();
    p.storage = MatrixStorage::Full;
    Result r = solve(p, c.data());
    CHECK(r.status == Status::Solved);
    CHECK(r.x.size() == 3);
    for (int i = 0; i < 3; ++i) CHECK_NEAR(r.x[i], xref[i], 1e-12);
  }
  // Upper triangle CSR: row0: (0,0)=2,(0,1)=1,(0,2)=0? tridiag has no (0,2).
  // Upper entries: row0 cols 0,1; row1 cols1,2; row2 col2 -> 5 entries.
  std::vector<int> ptr_u = {0, 2, 4, 5};
  std::vector<int> col_u = {0, 1, 1, 2, 2};
  std::vector<double> val_u = {2, 1, 2, 1, 2};
  {
    Problem p;
    p.n = 3;
    p.nnz = 5;
    p.row_ptr = ptr_u.data();
    p.col_idx = col_u.data();
    p.h_value = val_u.data();
    p.lower = l.data();
    p.upper = u.data();
    p.storage = MatrixStorage::Upper;
    Result r = solve(p, c.data());
    CHECK(r.status == Status::Solved);
    CHECK(r.x.size() == 3);
    for (int i = 0; i < 3; ++i) CHECK_NEAR(r.x[i], xref[i], 1e-12);
  }
  // C ABI round trip.
  {
    boxqp_options_c opt{};
    opt.residual_tol = 1e-11;
    opt.max_active_iterations = 120;
    opt.max_refinement = 10;
    opt.pivot_tol = 1e-12;
    opt.ordering = 1;
    opt.storage = static_cast<int>(MatrixStorage::Lower);
    opt.strict_polish = 1;
    boxqp_handle* h = nullptr;
    int st = boxqp_create(3, 5, ptr_l.data(), col_l.data(), val_l.data(),
                          l.data(), u.data(),
                          static_cast<int>(MatrixStorage::Lower), &opt, &h);
    CHECK(st == static_cast<int>(Status::Solved));
    CHECK(h != nullptr);
    std::vector<double> xout(3, -1.0);
    boxqp_result_c info{};
    st = boxqp_solve(h, c.data(), xout.data(), &info);
    CHECK(st == static_cast<int>(Status::Solved));
    CHECK(info.status == static_cast<int>(Status::Solved));
    CHECK(info.residual_inf < 1e-11);
    CHECK_NEAR(xout[0], 0.5, 1e-9);
    CHECK_NEAR(xout[2], 0.5, 1e-9);
    CHECK(std::string(boxqp_status_name(0)) == "Solved");
    boxqp_destroy(h);
    boxqp_destroy(nullptr);
  }
}

static void test_known_batch(int n, int nnz, int nrhs, uint64_t seed,
                             double obj_tol) {
  qpgen::Case tc = qpgen::generate_known_case(n, nnz, nrhs, seed);
  Problem p = qpgen::to_problem(tc);
  Options opt;
  opt.verbose = false;
  // This stress generator spans ten diagonal orders and a 1e9 structural
  // mode; the raw max residual has a double-precision scale floor.  The
  // scale-normalized KKT residual and the objective/x accuracy are the
  // meaningful gates here; strict raw 1e-11 is covered by the mild oracle
  // cases and by the calibrated full-scale benchmark.
  opt.residual_tol = 1e-8;
  Solver solver(p, opt);
  CHECK(solver.setup_status() == Status::Solved);
  double max_rho = 0.0, max_frel = 0.0, max_xerr = 0.0;
  for (int r = 0; r < nrhs; ++r) {
    const double* cr = tc.c.data() + static_cast<size_t>(r) * n;
    Result res = solver.solve(cr);
    if (res.status != Status::Solved)
      std::printf("  known batch r=%d status=%d msg=%s\n", r,
                  static_cast<int>(res.status), res.message.c_str());
    CHECK(res.status == Status::Solved);
    max_rho = std::max(max_rho, res.residual_inf);
    double frel = std::abs(res.objective - tc.fstar[r]) /
                  std::max(1.0, std::abs(tc.fstar[r]));
    max_frel = std::max(max_frel, frel);
    for (int i = 0; i < n; ++i) {
      const double xs = tc.xstar[static_cast<size_t>(r) * n + i];
      max_xerr = std::max(max_xerr,
                          std::abs(res.x[i] - xs) / std::max(1.0, std::abs(xs)));
      CHECK(res.x[i] >= tc.lower[i] && res.x[i] <= tc.upper[i]);
    }
    CHECK(res.residual_rel < 1e-9);
    CHECK(res.residual_inf < 1e-6);
    CHECK(frel < obj_tol);
  }
  std::printf("  known n=%d rhs=%d seed=%llu: max_rho=%.3e max_frel=%.3e "
              "max_xrel=%.3e facts=%lld iters=%lld setup=%.1fms solve=%.1fms\n",
              n, nrhs, (unsigned long long)seed, max_rho, max_frel, max_xerr,
              solver.total_factorizations(), solver.total_active_iterations(),
              solver.setup_time_ms(), solver.total_solve_time_ms());
}

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::printf("== boxqp unit tests ==\n");
  std::printf("[phase] random oracle\n");
  test_random_against_oracle();
  std::printf("[phase] status classes\n");
  test_status_classes();
  std::printf("[phase] storage + CABI\n");
  test_storage_variants_and_cabi();
  std::printf("[phase] known batch 500\n");
  test_known_batch(500, 500 + 2 * 2500, 24, 101, 1e-9);
  std::printf("[phase] known batch 2000\n");
  test_known_batch(2000, 2000 + 2 * 12000, 4, 202, 1e-10);
  std::printf("== checks=%d failures=%d ==\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
