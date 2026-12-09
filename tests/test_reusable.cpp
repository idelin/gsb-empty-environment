#include "gsb/color_forest.hpp"
#include "gsb/reusable_solver.hpp"

#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

using namespace gsb;

#define CHECK(condition)                                                                      \
  do {                                                                                         \
    if (!(condition)) {                                                                        \
      std::fprintf(stderr, "CHECK failed %s:%d: %s\n", __FILE__, __LINE__, #condition);       \
      return 1;                                                                                \
    }                                                                                          \
  } while (0)

static uint64_t rng_state = 0x9e3779b97f4a7c15ULL;
static uint64_t rng_next() {
  uint64_t z = (rng_state += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

struct Oracle {
  i128 max_weight = 0;
  int max_card = 0;
  i128 card_then_weight = 0;
};

static Oracle brute(const Input& input) {
  Oracle oracle;
  const int m = input.edge_count;
  for (uint32_t mask = 0; mask < (1u << m); ++mask) {
    Dsu dsu(input.vertex_count);
    std::vector<int> counts(input.color_count, 0);
    bool ok = true;
    i128 sum = 0;
    int card = 0;
    for (int e = 0; e < m; ++e) {
      if (!(mask & (1u << e))) continue;
      const Edge& edge = input.edges[e];
      ++card;
      sum += edge.weight;
      if (edge.u == edge.v || !dsu.unite(edge.u, edge.v)) ok = false;
      if (++counts[edge.color] > input.quota[edge.color]) ok = false;
    }
    if (!ok) continue;
    oracle.max_weight = std::max(oracle.max_weight, sum);
    if (card > oracle.max_card ||
        (card == oracle.max_card && sum > oracle.card_then_weight)) {
      oracle.max_card = card;
      oracle.card_then_weight = sum;
    }
  }
  return oracle;
}

int main() {
  SolverWorkspace workspace(8, 24, 6);
  ReusableSolver solver(workspace);
  std::printf("small workspace bytes=%zu\n", workspace.workspace_bytes());
  CHECK(workspace.workspace_bytes() <= 4096);

  uint64_t seed = 0x123456789abcdef0ULL;
  for (int trial = 0; trial < 2000; ++trial) {
    rng_state = seed + static_cast<uint64_t>(trial) * 0x9e3779b97f4a7c15ULL;
    int n = 1 + static_cast<int>(rng_next() % 6);
    int colors = 1 + static_cast<int>(rng_next() % 4);
    int m = static_cast<int>(rng_next() % 16);
    std::vector<Edge> edges(m);
    std::vector<i64> quota(colors);
    for (int c = 0; c < colors; ++c) quota[c] = static_cast<i64>(rng_next() % 4);
    for (int e = 0; e < m; ++e) {
      edges[e].u = static_cast<int>(rng_next() % n);
      edges[e].v = static_cast<int>(rng_next() % n);
      edges[e].color = static_cast<int>(rng_next() % colors);
      edges[e].weight = static_cast<i64>((rng_next() % 13) - 6);
    }
    Input input;
    input.vertex_count = n;
    input.color_count = colors;
    input.edges = edges.data();
    input.edge_count = m;
    input.quota = quota.data();
    Oracle expected = brute(input);

    Options weight_options;
    weight_options.mode = Mode::MaxWeight;
    ReusableSolveOutput weight_output = solver.solve(input, weight_options);
    CHECK(weight_output.status == Status::Ok);
    std::span<const int> selected(weight_output.selected,
                                  weight_output.selected_count);
    FeasibilityReport feasible = check_feasible(input, selected);
    CHECK(feasible.valid);
    CHECK(weight_output.total == expected.max_weight);
    CHECK(weight_output.cardinality == weight_output.selected_count);

    FastCertificateBuildResult certificate =
        build_strict_certificate_fast(input, selected);
    CHECK(certificate.ok);
    VerifyReport verified = verify_certificate(
        input, selected, certificate.graph_split, certificate.color_split,
        Mode::MaxWeight);
    if (!verified.valid) {
      std::fprintf(stderr, "certificate: %s\n", verified.reason.c_str());
      return 1;
    }

    Options card_options;
    card_options.mode = Mode::MaxCardinalityThenWeight;
    ReusableSolveOutput card_output = solver.solve(input, card_options);
    CHECK(card_output.status == Status::Ok);
    std::span<const int> card_selected(card_output.selected,
                                       card_output.selected_count);
    CHECK(check_feasible(input, card_selected).valid);
    CHECK(card_output.cardinality == expected.max_card);
    CHECK(card_output.total == expected.card_then_weight);
  }

  std::vector<Edge> edges = {
      {0, 1, 0, 100}, {1, 2, 1, 90}, {0, 2, 0, 95},
  };
  std::vector<i64> quota = {1, 1};
  Input input;
  input.vertex_count = 3;
  input.color_count = 2;
  input.edges = edges.data();
  input.edge_count = static_cast<int>(edges.size());
  input.quota = quota.data();
  for (int repeat = 0; repeat < 100; ++repeat) {
    ReusableSolveOutput output = solver.solve(input);
    CHECK(output.status == Status::Ok);
    CHECK(output.total == 190);
    CHECK(output.selected_count == 2);
  }

  Input bad = input;
  bad.vertex_count = 4;
  std::vector<Edge> bad_edges = {{0, 1, 2, 1}};
  bad.edges = bad_edges.data();
  bad.edge_count = 1;
  ReusableSolveOutput bad_output = solver.solve(bad);
  CHECK(bad_output.status == Status::InvalidArgument);

  std::printf("reusable solver tests passed\n");
  return 0;
}
