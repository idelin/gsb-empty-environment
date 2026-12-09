#include "gsb/color_forest.hpp"
#include "gsb/reusable_solver.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace gsb;

static uint64_t state = 0x123456789abcdef0ULL;
static uint64_t next_u64() {
  uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

int main(int argc, char** argv) {
  int n = argc > 1 ? std::atoi(argv[1]) : 5000;
  int m = argc > 2 ? std::atoi(argv[2]) : 25000;
  int colors = argc > 3 ? std::atoi(argv[3]) : 16;
  std::vector<Edge> edges(m);
  std::vector<i64> quota(colors);
  for (int c = 0; c < colors; ++c)
    quota[c] = 1 + static_cast<i64>(next_u64() % static_cast<uint64_t>(n / colors + 10));
  for (int e = 0; e < m; ++e) {
    edges[e].u = static_cast<int>(next_u64() % n);
    edges[e].v = static_cast<int>(next_u64() % n);
    edges[e].color = static_cast<int>(next_u64() % colors);
    i64 w = static_cast<i64>(next_u64() % 2001) - 1000;
    if (next_u64() % 8 == 0) w = 0;
    edges[e].weight = w;
  }
  Input input{n, colors, edges.data(), m, quota.data()};

  SolverWorkspace workspace(n, m, colors);
  ReusableSolver solver(workspace);
  Options options;
  options.mode = Mode::MaxWeight;

  auto t0 = std::chrono::steady_clock::now();
  ReusableSolveOutput answer = solver.solve(input, options);
  auto t1 = std::chrono::steady_clock::now();
  if (answer.status != Status::Ok) {
    std::fprintf(stderr, "solve failed %s\n", answer.error.c_str());
    return 1;
  }
  std::span<const int> selected(answer.selected, answer.selected_count);
  FastCertificateBuildResult certificate =
      build_strict_certificate_fast(input, selected);
  auto t2 = std::chrono::steady_clock::now();
  if (!certificate.ok) {
    std::fprintf(stderr, "cert build failed %s\n", certificate.error.c_str());
    return 1;
  }
  VerifyReport report = verify_certificate(
      input, selected, certificate.graph_split, certificate.color_split,
      Mode::MaxWeight);
  auto t3 = std::chrono::steady_clock::now();
  if (!report.valid) {
    std::fprintf(stderr, "verify failed %s\n", report.reason.c_str());
    return 1;
  }
  double solve_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
  double cert_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
  double verify_ms = std::chrono::duration<double, std::milli>(t3 - t2).count();
  std::printf("n=%d m=%d colors=%d card=%d total=%s ws_bytes=%zu "
              "solve_ms=%.3f cert_ms=%.3f verify_ms=%.3f total_ms=%.3f verified=1\n",
              n, m, colors, answer.cardinality, to_string_i128(answer.total).c_str(),
              workspace.workspace_bytes(), solve_ms, cert_ms, verify_ms,
              solve_ms + cert_ms + verify_ms);
  return 0;
}
