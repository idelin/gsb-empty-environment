#include "gsb/color_forest.hpp"
#include "gsb/reusable_solver.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace gsb;

static uint64_t rng_state;
static uint64_t rng_next() {
  uint64_t z = (rng_state += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

static i64 clamp_i64(uint64_t x, i64 lo, i64 hi) {
  return static_cast<i64>(x % static_cast<uint64_t>(hi - lo + 1)) + lo;
}

static Input make_instance(int n, int m, int colors, int profile, uint64_t seed,
                           std::vector<Edge>& edges, std::vector<i64>& quota) {
  rng_state = seed;
  edges.resize(m);
  quota.assign(colors, 0);

  if (profile == 1) {
    // Nested equal-weight exchange rings on a long backbone.
    for (int i = 0; i < colors; ++i) {
      quota[i] = (i == 0 ? n : (i % 7 == 0 ? 1 : 2 + static_cast<i64>(rng_next() % 5)));
    }
    int backbone = std::min(n, 20000);
    for (int i = 0; i + 1 < backbone && m > 0; ++i) {
      edges[i % m] = {i, i + 1, i % colors, 0};
    }
    int used = std::min(m, backbone - 1);
    for (int ring = 0; ring < 2000 && used < m; ++ring) {
      int a = static_cast<int>(rng_next() % std::max(1, n - 1));
      int b = std::min(n - 1, a + 1 + static_cast<int>(rng_next() % 40));
      int layers = 2 + static_cast<int>(rng_next() % 12);
      for (int k = 0; k < layers && used < m; ++k) {
        int x = (a + k * 7) % n;
        int y = (b + k * 11) % n;
        edges[used++] = {x, y, static_cast<int>(rng_next() % colors),
                         static_cast<i64>(rng_next() % 3 == 0 ? 0 : (rng_next() % 7 - 3))};
      }
    }
    while (used < m) {
      int u = static_cast<int>(rng_next() % n);
      int v = static_cast<int>(rng_next() % n);
      edges[used++] = {u, v, static_cast<int>(rng_next() % colors),
                       clamp_i64(rng_next(), -20, 100)};
    }
  } else if (profile == 2) {
    // Strongly skewed quotas: one huge group, many zero/tiny groups.
    for (int c = 0; c < colors; ++c) {
      uint64_t x = rng_next() % 100;
      quota[c] = x < 55 ? 0 : (x < 85 ? 1 : (x < 97 ? 3 : n));
    }
    quota[0] = n;
    for (int e = 0; e < m; ++e) {
      int u = static_cast<int>(rng_next() % n);
      int v = static_cast<int>(rng_next() % n);
      int c = rng_next() % 100 < 55 ? 0 : static_cast<int>(rng_next() % colors);
      i64 w = static_cast<i64>(rng_next() % 2001) - 1000;
      if (rng_next() % 5 == 0) w = 0;
      edges[e] = {u, v, c, w};
    }
  } else {
    for (int c = 0; c < colors; ++c)
      quota[c] = 1 + static_cast<i64>(rng_next() % std::max(1, n / colors + 10));
    for (int e = 0; e < m; ++e) {
      int u = static_cast<int>(rng_next() % n);
      int v = static_cast<int>(rng_next() % n);
      int c = static_cast<int>(rng_next() % colors);
      i64 w = static_cast<i64>(rng_next() % 2001) - 1000;
      if (rng_next() % 8 == 0) w = 0;
      edges[e] = {u, v, c, w};
    }
  }

  Input input;
  input.vertex_count = n;
  input.color_count = colors;
  input.edges = edges.data();
  input.edge_count = m;
  input.quota = quota.data();
  return input;
}

int main(int argc, char** argv) {
  int n = argc > 1 ? std::atoi(argv[1]) : 50000;
  int m = argc > 2 ? std::atoi(argv[2]) : 250000;
  int colors = argc > 3 ? std::atoi(argv[3]) : 32;
  int profile = argc > 4 ? std::atoi(argv[4]) : 0;
  uint64_t seed = argc > 5 ? std::strtoull(argv[5], nullptr, 10) : 1;
  int repeats = argc > 6 ? std::atoi(argv[6]) : 1;

  std::vector<Edge> edges;
  std::vector<i64> quota;
  Input input = make_instance(n, m, colors, profile, seed, edges, quota);
  if (!valid_input(input)) {
    std::fprintf(stderr, "invalid generated input\n");
    return 2;
  }

  Options options;
  options.mode = Mode::MaxWeight;
  options.produce_certificate = false;
  SolverWorkspace workspace(n, m, colors);
  ReusableSolver solver(workspace);
  ReusableSolveOutput result;
  double total_ms = 0;
  for (int r = 0; r < repeats; ++r) {
    auto begin = std::chrono::steady_clock::now();
    result = solver.solve(input, options);
    auto end = std::chrono::steady_clock::now();
    total_ms += std::chrono::duration<double, std::milli>(end - begin).count();
    if (result.status != Status::Ok) {
      std::fprintf(stderr, "solve failed: %s %s\n", status_name(result.status),
                   result.error.c_str());
      return 1;
    }
    std::span<const int> selected(result.selected, result.selected_count);
    FeasibilityReport report = check_feasible(input, selected);
    if (!report.valid) {
      std::fprintf(stderr, "infeasible result: %s\n", report.reason.c_str());
      return 1;
    }
  }
  std::printf("n=%d m=%d colors=%d profile=%d repeats=%d card=%d total=%s "
              "avg_ms=%.3f total_ms=%.3f ws_bytes=%zu bytes_per_edge=%.1f "
              "dijkstra=%d fallback=%d selected_feasible=1\n",
              n, m, colors, profile, repeats, result.cardinality,
              to_string_i128(result.total).c_str(), total_ms / repeats, total_ms,
              workspace.workspace_bytes(),
              static_cast<double>(workspace.workspace_bytes()) / std::max(1, m),
              result.dijkstra_searches, result.fallback_searches);
  return 0;
}
