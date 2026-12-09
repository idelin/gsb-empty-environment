#include "gsb/color_forest.hpp"
#include "gsb/certificate_fast.hpp"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#ifdef NDEBUG
#undef assert
#define assert(condition)                                                                      \
  do {                                                                                         \
    if (!(condition)) {                                                                        \
      std::fprintf(stderr, "assertion failed: %s (%s:%d)\n", #condition, __FILE__, __LINE__); \
      std::abort();                                                                           \
    }                                                                                          \
  } while (0)
#endif

using namespace gsb;

static uint64_t splitmix64(uint64_t& state) {
  uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

struct Oracle {
  int best_weight_card = 0;
  i128 best_weight = 0;
  int best_card_then_card = 0;
  i128 best_card_then_weight = 0;
};

static Oracle brute_force(const Input& input) {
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
    if (sum > oracle.best_weight) oracle.best_weight = sum;
    if (card > oracle.best_card_then_card ||
        (card == oracle.best_card_then_card && sum > oracle.best_card_then_weight)) {
      oracle.best_card_then_card = card;
      oracle.best_card_then_weight = sum;
    }
  }
  return oracle;
}

static void check_case(const Input& input, const char* label) {
  Oracle expected = brute_force(input);
  auto dump = [&](const char* kind, const Result& result, i128 expected_value) {
    std::fprintf(stderr, "MISMATCH %s %s expected=%s actual=%s card=%d selected=",
                 label, kind, to_string_i128(expected_value).c_str(),
                 to_string_i128(result.total).c_str(), result.cardinality);
    for (int id : result.selected) std::fprintf(stderr, "%d ", id);
    std::fprintf(stderr, "\nvertices=%d colors=%d edges=%d quotas:",
                 input.vertex_count, input.color_count, input.edge_count);
    for (int c = 0; c < input.color_count; ++c)
      std::fprintf(stderr, " %lld", static_cast<long long>(input.quota[c]));
    std::fprintf(stderr, "\nedges:\n");
    for (int e = 0; e < input.edge_count; ++e) {
      const Edge& edge = input.edges[e];
      std::fprintf(stderr, "  %d: %d %d color=%d w=%lld\n", e, edge.u, edge.v,
                   edge.color, static_cast<long long>(edge.weight));
    }
  };

  Options weight_options;
  weight_options.mode = Mode::MaxWeight;
  Result weight_result = solve(input, weight_options);
  assert(weight_result.status == Status::Ok);
  FeasibilityReport weight_feasible = check_feasible(input, weight_result.selected);
  assert(weight_feasible.valid);
  if (weight_result.total != expected.best_weight) {
    dump("weight", weight_result, expected.best_weight);
    assert(weight_result.total == expected.best_weight);
  }
  assert(weight_result.cardinality == static_cast<int>(weight_result.selected.size()));

  CertificateBuildResult certificate =
      build_strict_certificate_reference(input, weight_result.selected);
  assert(certificate.ok);
  VerifyReport certificate_report = verify_certificate(
      input, weight_result.selected, certificate.graph_split,
      certificate.color_split, Mode::MaxWeight);
  if (!certificate_report.valid) {
    std::fprintf(stderr, "certificate failure: %s\n",
                 certificate_report.reason.c_str());
    std::fprintf(stderr, "selected=");
    for (int id : weight_result.selected) std::fprintf(stderr, "%d ", id);
    std::fprintf(stderr, "\n");
  }
  assert(certificate_report.valid);

  FastCertificateBuildResult fast_certificate =
      build_strict_certificate_fast(input, weight_result.selected);
  if (!fast_certificate.ok) {
    std::fprintf(stderr, "fast certificate build failed: %s\n",
                 fast_certificate.error.c_str());
    assert(fast_certificate.ok);
  }
  VerifyReport fast_report = verify_certificate(
      input, weight_result.selected, fast_certificate.graph_split,
      fast_certificate.color_split, Mode::MaxWeight);
  if (!fast_report.valid) {
    std::fprintf(stderr, "fast certificate failure: %s\n",
                 fast_report.reason.c_str());
    assert(fast_report.valid);
  }

  Options card_options;
  card_options.mode = Mode::MaxCardinalityThenWeight;
  Result card_result = solve(input, card_options);
  assert(card_result.status == Status::Ok);
  FeasibilityReport card_feasible = check_feasible(input, card_result.selected);
  assert(card_feasible.valid);
  if (card_result.cardinality != expected.best_card_then_card ||
      card_result.total != expected.best_card_then_weight) {
    dump("card", card_result, expected.best_card_then_weight);
    std::fprintf(stderr, "expected card=%d\n", expected.best_card_then_card);
    assert(card_result.cardinality == expected.best_card_then_card);
    assert(card_result.total == expected.best_card_then_weight);
  }
  assert(card_result.cardinality == static_cast<int>(card_result.selected.size()));
  if (input.edge_count > 0) assert(!card_result.graph_split.empty());
  VerifyReport card_certificate = verify_certificate(
      input, card_result.selected, card_result.graph_split,
      card_result.color_split, Mode::MaxCardinalityThenWeight,
      card_result.cardinality);
  if (!card_certificate.valid) {
    std::fprintf(stderr, "card certificate failure: %s\n",
                 card_certificate.reason.c_str());
    assert(card_certificate.valid);
  }

  (void)label;
}

int main() {
  {
    Input input;
    input.vertex_count = 1;
    input.color_count = 1;
    static const i64 quota[] = {0};
    input.quota = quota;
    check_case(input, "empty");
  }
  {
    std::vector<Edge> edges = {
        {0, 0, 0, 5},
        {0, 1, 0, -7},
        {1, 1, 1, 9},
        {0, 1, 1, 4},
    };
    Input input;
    input.vertex_count = 2;
    input.color_count = 2;
    input.edges = edges.data();
    input.edge_count = static_cast<int>(edges.size());
    static const i64 quota[] = {0, 1};
    input.quota = quota;
    check_case(input, "loops-parallel-zero-quota");
  }
  {
    std::vector<Edge> edges = {
        {0, 1, 0, 100}, {1, 2, 1, 90}, {0, 2, 0, 95},
    };
    Input input;
    input.vertex_count = 3;
    input.color_count = 2;
    input.edges = edges.data();
    input.edge_count = static_cast<int>(edges.size());
    static const i64 quota[] = {1, 1};
    input.quota = quota;
    check_case(input, "triangle-conflict");
  }

  uint64_t state = 0x123456789abcdef0ULL;
  for (int trial = 0; trial < 4000; ++trial) {
    int n = 1 + static_cast<int>(splitmix64(state) % 6);
    int colors = 1 + static_cast<int>(splitmix64(state) % 4);
    int m = static_cast<int>(splitmix64(state) % 15);
    std::vector<Edge> edges(m);
    std::vector<i64> quota(colors);
    for (int c = 0; c < colors; ++c) quota[c] = static_cast<i64>(splitmix64(state) % 4);
    for (int e = 0; e < m; ++e) {
      edges[e].u = static_cast<int>(splitmix64(state) % std::max(1, n));
      edges[e].v = static_cast<int>(splitmix64(state) % std::max(1, n));
      edges[e].color = static_cast<int>(splitmix64(state) % colors);
      edges[e].weight = static_cast<i64>((splitmix64(state) % 13) - 6);
    }
    Input input;
    input.vertex_count = n;
    input.color_count = colors;
    input.edges = edges.data();
    input.edge_count = m;
    input.quota = quota.data();
    check_case(input, "random");
  }

  Input bad_vertex;
  bad_vertex.vertex_count = 2;
  bad_vertex.color_count = 1;
  std::vector<Edge> bad_edges = {{2, 0, 0, 1}};
  bad_vertex.edges = bad_edges.data();
  bad_vertex.edge_count = 1;
  static const i64 one_quota[] = {1};
  bad_vertex.quota = one_quota;
  Result bad_result = solve(bad_vertex);
  assert(bad_result.status == Status::InvalidArgument);

  Input bad_color;
  bad_color.vertex_count = 2;
  bad_color.color_count = 1;
  std::vector<Edge> bad_colors = {{0, 1, 1, 1}};
  bad_color.edges = bad_colors.data();
  bad_color.edge_count = 1;
  bad_color.quota = one_quota;
  assert(solve(bad_color).status == Status::InvalidArgument);

  std::printf("gsb tests passed\n");
  return 0;
}
