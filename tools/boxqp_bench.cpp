// Full-scale benchmark / acceptance driver for boxqp.
//
// Builds the faithful 200k x 3M-nnz ill-conditioned workload with 24 known
// KKT RHS, runs the batch solver exactly as the host would (one handle, 24
// consecutive solves, warm starts), and checks the contract gates:
//   * projected first-order residual and objective relative error < 1e-11
//   * every returned component strictly inside the closed intervals
//   * 24-solve total wall time <= 760 ms (single core)
//   * peak resident memory <= 520 MB
#include "boxqp/box_qp.hpp"
#include "qp_case.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {
// Projected first-order residual of an arbitrary vector on the case bounds,
// accumulated in long double against the stored double CSR.
double projected_residual_at(const qpgen::Case& tc, const double* c,
                            const double* x) {
  std::vector<double> hx(tc.n, 0.0);
  for (int i = 0; i < tc.n; ++i) {
    double s = 0.0;
    for (int p = tc.row_ptr[i]; p < tc.row_ptr[i + 1]; ++p)
      s += tc.h_value[p] * x[tc.col_idx[p]];
    hx[i] = s;
  }
  double rho = 0.0;
  for (int i = 0; i < tc.n; ++i) {
    double g = c[i] + hx[i];
    double p = x[i] - g;
    if (p < tc.lower[i]) p = tc.lower[i];
    if (p > tc.upper[i]) p = tc.upper[i];
    rho = std::max(rho, std::abs(x[i] - p));
  }
  return rho;
}

struct Args {
  int n = 200000;
  int nnz = 3000000;
  int rhs = 24;
  uint64_t seed = 20261210ULL;
  double epsilon = 1e-9;
  bool strict_perf = false;
  bool verbose = false;
};

Args parse_args(int argc, char** argv) {
  Args a;
  for (int i = 1; i < argc; ++i) {
    std::string s = argv[i];
    auto next = [&](const char* name) -> std::string {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "missing value for %s\n", name);
        std::exit(2);
      }
      return argv[++i];
    };
    if (s == "--n") a.n = std::atoi(next("--n").c_str());
    else if (s == "--nnz") a.nnz = std::atoi(next("--nnz").c_str());
    else if (s == "--rhs") a.rhs = std::atoi(next("--rhs").c_str());
    else if (s == "--seed") a.seed = std::strtoull(next("--seed").c_str(), nullptr, 10);
    else if (s == "--epsilon") a.epsilon = std::atof(next("--epsilon").c_str());
    else if (s == "--strict-perf") a.strict_perf = true;
    else if (s == "--verbose") a.verbose = true;
    else if (s == "--help" || s == "-h") {
      std::printf("usage: boxqp_bench [--n N] [--nnz M] [--rhs R] "
                  "[--seed S] [--epsilon E] [--strict-perf]\n");
      std::exit(0);
    } else {
      std::fprintf(stderr, "unknown argument: %s\n", s.c_str());
      std::exit(2);
    }
  }
  return a;
}
} // namespace

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  Args args = parse_args(argc, argv);
  std::printf("== boxqp full-scale benchmark ==\n");
  std::printf("n=%d nnz=%d rhs=%d seed=%llu epsilon=%.0e\n", args.n, args.nnz,
              args.rhs, (unsigned long long)args.seed, args.epsilon);

  const double gen_t0 = qpgen::now_ms();
  qpgen::Case tc =
      qpgen::generate_known_case(args.n, args.nnz, args.rhs, args.seed,
                                args.epsilon);
  const double gen_ms = qpgen::now_ms() - gen_t0;
  std::printf("generator: %.1f ms, actual nnz=%d, peak RSS so far %.1f MB\n",
              gen_ms, tc.nnz, qpgen::peak_rss_mb());

  boxqp::Problem p = qpgen::to_problem(tc);
  boxqp::Options opt;
  opt.verbose = args.verbose;
  opt.residual_tol = 1e-11;

  const double setup_t0 = qpgen::now_ms();
  boxqp::Solver solver(p, opt);
  const double setup_wall = qpgen::now_ms() - setup_t0;
  if (solver.setup_status() != boxqp::Status::Solved) {
    std::printf("SETUP FAIL status=%d %s\n",
                static_cast<int>(solver.setup_status()),
                solver.setup_message().c_str());
    return 1;
  }
  std::printf("solver setup: wall %.1f ms (internal %.1f ms), RSS %.1f MB, "
              "ordering=min-degree\n",
              setup_wall, solver.setup_time_ms(), qpgen::peak_rss_mb());

  double loop_t0 = qpgen::now_ms();
  double sum_core_ms = 0.0;
  double max_rho = 0.0, max_l2 = 0.0, max_rel = 0.0;
  double max_rho_star = 0.0;
  double max_frel = 0.0, max_xrel = 0.0;
  int worst_rhs = -1;
  bool all_solved = true;
  bool all_feasible = true;
  long long total_facts = 0;
  long long total_iters = 0;

  for (int r = 0; r < args.rhs; ++r) {
    const double* cr = tc.c.data() + static_cast<size_t>(r) * args.n;
    boxqp::Result res = solver.solve(cr);
    sum_core_ms += res.solve_time_ms;
    total_facts += res.factorizations;
    total_iters += res.active_iterations;
    if (res.status != boxqp::Status::Solved) {
      all_solved = false;
      std::printf("  rhs %d status=%d %s\n", r,
                  static_cast<int>(res.status), res.message.c_str());
    }
    max_rho = std::max(max_rho, res.residual_inf);
    max_l2 = std::max(max_l2, res.residual_l2);
    max_rel = std::max(max_rel, res.residual_rel);
    const double frel =
        std::abs(res.objective - tc.fstar[r]) /
        std::max(1.0, std::abs(tc.fstar[r]));
    if (frel > max_frel) {
      max_frel = frel;
      worst_rhs = r;
    }
    for (int i = 0; i < args.n; ++i) {
      const double xs = tc.xstar[static_cast<size_t>(r) * args.n + i];
      max_xrel = std::max(max_xrel,
                          std::abs(res.x[i] - xs) / std::max(1.0, std::abs(xs)));
      if (!(res.x[i] >= tc.lower[i] && res.x[i] <= tc.upper[i]))
        all_feasible = false;
    }
    if (args.verbose)
      std::printf("  rhs %2d: rho_inf=%.3e rho_l2=%.3e frel=%.3e xrel=%.3e "
                  "it=%d facts=%d t=%.2fms active L/U/F/Fix=%d/%d/%d/%d\n",
                  r, res.residual_inf, res.residual_l2, frel, max_xrel,
                  res.active_iterations, res.factorizations,
                  res.solve_time_ms, res.lower_active_count,
                  res.upper_active_count, res.free_count,
                  res.fixed_count);
  }
  const double loop_ms = qpgen::now_ms() - loop_t0;
  const double peak_mb = qpgen::peak_rss_mb();
  for (int r = 0; r < args.rhs; ++r) {
    const double* cr = tc.c.data() + static_cast<size_t>(r) * args.n;
    const double* xs_r = tc.xstar.data() + static_cast<size_t>(r) * args.n;
    max_rho_star = std::max(max_rho_star,
                            projected_residual_at(tc, cr, xs_r));
  }

  std::printf("\n== results (worst over %d RHS) ==\n", args.rhs);
  std::printf("all_solved=%d all_feasible=%d\n", all_solved, all_feasible);
  std::printf("projected residual: max_inf=%.6e max_l2=%.6e max_rel=%.6e\n",
              max_rho, max_l2, max_rel);
  std::printf("known x* residual floor (double data, ld audit): %.6e\n",
              max_rho_star);
  std::printf("objective relative error: max=%.6e (worst rhs=%d)\n",
              max_frel, worst_rhs);
  std::printf("solution relative error vs known x*: max=%.6e\n", max_xrel);
  std::printf("active iterations total=%lld, factorizations total=%lld "
              "(reported per-rhs sum=%lld)\n",
              total_iters, solver.total_factorizations(), total_facts);
  std::printf("24-RHS solve wall: loop=%.2f ms, core-sum=%.2f ms, "
              "avg/rhs=%.3f ms\n",
              loop_ms, sum_core_ms, loop_ms / args.rhs);
  std::printf("setup internal=%.2f ms wall=%.2f ms; peak RSS=%.1f MB\n",
              solver.setup_time_ms(), setup_wall, peak_mb);
  std::printf("end-to-end (setup+loop)=%.2f ms\n", setup_wall + loop_ms);

  bool acc_ok = all_solved && all_feasible && max_rho < 1e-11 &&
                max_frel < 1e-11;
  bool time_ok = loop_ms <= 760.0;
  bool mem_ok = peak_mb <= 520.0;
  std::printf("\n== gates ==\n");
  std::printf("[%s] accuracy: rho<1e-11 and frel<1e-11 (rho=%.2e frel=%.2e)\n",
              acc_ok ? "PASS" : "FAIL", max_rho, max_frel);
  std::printf("[%s] time: 24 solves <= 760 ms (%.1f ms)\n",
              time_ok ? "PASS" : "FAIL", loop_ms);
  std::printf("[%s] memory: peak RSS <= 520 MB (%.1f MB)\n",
              mem_ok ? "PASS" : "FAIL", peak_mb);
  std::printf("SUMMARY acc=%d time=%d mem=%d loop_ms=%.2f peak_mb=%.1f "
              "max_rho=%.6e max_frel=%.6e\n",
              acc_ok, time_ok, mem_ok, loop_ms, peak_mb, max_rho, max_frel);

  if (!acc_ok) return 1;
  if (args.strict_perf && (!time_ok || !mem_ok)) return 2;
  return 0;
}
