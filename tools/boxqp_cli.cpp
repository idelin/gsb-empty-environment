// boxqp command line tool:
//   boxqp-cli gen   --out case.bqp [--n N] [--nnz M] [--rhs R] [--seed S]
//   boxqp-cli solve case.bqp [--rhs k|-1] [--out x.bin] [--verbose]
//
// Binary format (.bqp, native little-endian doubles/int32):
//   char[4] magic "BQP1"; int32 n, nnz, nrhs;
//   int32 row_ptr[n+1]; int32 col_idx[nnz]; double hval[nnz];
//   double lower[n]; double upper[n]; double c[nrhs*n].
#include "boxqp/box_qp.hpp"
#include "qp_case.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {
void write_all(std::ofstream& f, const void* data, size_t bytes) {
  f.write(static_cast<const char*>(data), static_cast<std::streamsize>(bytes));
  if (!f) {
    std::fprintf(stderr, "write failed\n");
    std::exit(1);
  }
}

template <class T>
void write_vec(std::ofstream& f, const std::vector<T>& v) {
  write_all(f, v.data(), v.size() * sizeof(T));
}

int cmd_gen(int argc, char** argv) {
  std::string out = "case.bqp";
  int n = 200000, nnz = 3000000, rhs = 24;
  uint64_t seed = 20261210ULL;
  for (int i = 2; i < argc; ++i) {
    std::string s = argv[i];
    auto val = [&]() -> std::string {
      if (i + 1 >= argc) { std::fprintf(stderr, "missing value\n"); std::exit(2); }
      return argv[++i];
    };
    if (s == "--out") out = val();
    else if (s == "--n") n = std::atoi(val().c_str());
    else if (s == "--nnz") nnz = std::atoi(val().c_str());
    else if (s == "--rhs") rhs = std::atoi(val().c_str());
    else if (s == "--seed") seed = std::strtoull(val().c_str(), nullptr, 10);
    else { std::fprintf(stderr, "unknown gen arg %s\n", s.c_str()); return 2; }
  }
  qpgen::Case tc = qpgen::generate_known_case(n, nnz, rhs, seed);
  std::ofstream f(out, std::ios::binary | std::ios::trunc);
  if (!f) { std::fprintf(stderr, "cannot open %s\n", out.c_str()); return 1; }
  char magic[4] = {'B', 'Q', 'P', '1'};
  write_all(f, magic, 4);
  int32_t hdr[3] = {static_cast<int32_t>(tc.n), static_cast<int32_t>(tc.nnz),
                    static_cast<int32_t>(tc.nrhs)};
  write_all(f, hdr, sizeof(hdr));
  std::vector<int32_t> rp(tc.row_ptr.begin(), tc.row_ptr.end());
  std::vector<int32_t> ci(tc.col_idx.begin(), tc.col_idx.end());
  write_vec(f, rp);
  write_vec(f, ci);
  write_vec(f, tc.h_value);
  write_vec(f, tc.lower);
  write_vec(f, tc.upper);
  write_vec(f, tc.c);
  std::printf("wrote %s: n=%d nnz=%d rhs=%d (%.1f MB)\n", out.c_str(), tc.n,
              tc.nnz, tc.nrhs, qpgen::peak_rss_mb());
  return 0;
}

struct LoadedCase {
  int n = 0, nnz = 0, nrhs = 0;
  std::vector<int32_t> row_ptr, col_idx;
  std::vector<double> hval, lower, upper, c;
};

LoadedCase load_case(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) { std::fprintf(stderr, "cannot open %s\n", path.c_str()); std::exit(1); }
  char magic[4];
  f.read(magic, 4);
  if (std::memcmp(magic, "BQP1", 4) != 0) {
    std::fprintf(stderr, "bad magic (expected BQP1)\n");
    std::exit(1);
  }
  int32_t hdr[3];
  f.read(reinterpret_cast<char*>(hdr), sizeof(hdr));
  LoadedCase tc;
  tc.n = hdr[0]; tc.nnz = hdr[1]; tc.nrhs = hdr[2];
  auto read_vec = [&](auto& v, size_t count) {
    v.resize(count);
    f.read(reinterpret_cast<char*>(v.data()),
           static_cast<std::streamsize>(count * sizeof(v[0])));
    if (!f) { std::fprintf(stderr, "truncated file\n"); std::exit(1); }
  };
  read_vec(tc.row_ptr, tc.n + 1);
  read_vec(tc.col_idx, tc.nnz);
  read_vec(tc.hval, tc.nnz);
  read_vec(tc.lower, tc.n);
  read_vec(tc.upper, tc.n);
  read_vec(tc.c, static_cast<size_t>(tc.nrhs) * tc.n);
  return tc;
}

int cmd_solve(int argc, char** argv) {
  if (argc < 3) {
    std::printf("usage: boxqp-cli solve case.bqp [--rhs k|-1] [--out x.bin] "
                "[--verbose]\n");
    return 2;
  }
  std::string path = argv[2];
  int rhs_sel = -1; // -1 = all
  std::string out_path;
  bool verbose = false;
  for (int i = 3; i < argc; ++i) {
    std::string s = argv[i];
    if (s == "--rhs") rhs_sel = std::atoi(argv[++i]);
    else if (s == "--out") out_path = argv[++i];
    else if (s == "--verbose") verbose = true;
    else { std::fprintf(stderr, "unknown solve arg %s\n", s.c_str()); return 2; }
  }
  LoadedCase tc = load_case(path);
  boxqp::Problem p;
  p.n = tc.n;
  p.nnz = tc.nnz;
  p.row_ptr = tc.row_ptr.data();
  p.col_idx = tc.col_idx.data();
  p.h_value = tc.hval.data();
  p.lower = tc.lower.data();
  p.upper = tc.upper.data();
  p.storage = boxqp::MatrixStorage::Full;
  boxqp::Options opt;
  opt.verbose = verbose;
  boxqp::Solver solver(p, opt);
  if (solver.setup_status() != boxqp::Status::Solved) {
    std::printf("SETUP %s: %s\n", boxqp::status_name(solver.setup_status()),
                solver.setup_message().c_str());
    return 1;
  }
  int first = (rhs_sel < 0) ? 0 : rhs_sel;
  int last = (rhs_sel < 0) ? tc.nrhs : rhs_sel + 1;
  std::vector<double> last_x;
  int worst = 0;
  for (int r = first; r < last; ++r) {
    const double* cr = tc.c.data() + static_cast<size_t>(r) * tc.n;
    boxqp::Result res = solver.solve(cr);
    worst = std::max(worst, static_cast<int>(res.status));
    std::printf("rhs=%d status=%s objective=%.17g rho_inf=%.3e rho_l2=%.3e "
                "time=%.2fms active L/U/F/Fix=%d/%d/%d/%d\n",
                r, boxqp::status_name(res.status), res.objective,
                res.residual_inf, res.residual_l2, res.solve_time_ms,
                res.lower_active_count, res.upper_active_count,
                res.free_count, res.fixed_count);
    if (r == last - 1) last_x = res.x;
  }
  if (!out_path.empty() && !last_x.empty()) {
    std::ofstream f(out_path, std::ios::binary | std::ios::trunc);
    write_vec(f, last_x);
    std::printf("wrote solution (%d doubles) to %s\n", tc.n, out_path.c_str());
  }
  return worst == static_cast<int>(boxqp::Status::Solved) ? 0 : 1;
}
} // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("boxqp-cli: sparse box-QP solver\n"
                 "  boxqp-cli gen   --out case.bqp [options]\n"
                 "  boxqp-cli solve case.bqp [--rhs k|-1] [--out x.bin]\n");
    return 2;
  }
  std::string cmd = argv[1];
  if (cmd == "gen") return cmd_gen(argc, argv);
  if (cmd == "solve") return cmd_solve(argc, argv);
  std::fprintf(stderr, "unknown command: %s\n", cmd.c_str());
  return 2;
}
