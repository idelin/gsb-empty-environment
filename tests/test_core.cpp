#include "gsb/graph.hpp"
#include "gsb/bigint.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace gsb;

namespace {

int failures = 0;
int checks = 0;

void check(bool condition, const std::string& message) {
  ++checks;
  if (!condition) {
    ++failures;
    std::cerr << "CHECK FAILED: " << message << '\n';
  }
}

Graph makeGraph(std::uint32_t n, std::vector<ColorId> colors,
                std::vector<Edge> edges) {
  return Graph::fromNormalized(n, std::move(colors), std::move(edges));
}

std::uint64_t bruteAutomorphismCount(const Graph& graph) {
  const std::uint32_t n = graph.vertexCount();
  std::vector<VertexId> permutation(n);
  for (VertexId v = 0; v < n; ++v) permutation[v] = v;
  std::uint64_t count = 0;
  do {
    bool valid = true;
    for (VertexId v = 0; v < n && valid; ++v) {
      if (graph.colors()[v] != graph.colors()[permutation[v]]) valid = false;
    }
    for (const Edge& edge : graph.edges()) {
      if (!graph.hasEdge(permutation[edge.first],
                         permutation[edge.second])) {
        valid = false;
        break;
      }
    }
    if (valid) ++count;
  } while (std::next_permutation(permutation.begin(), permutation.end()));
  return count;
}

bool bruteIsomorphic(const Graph& left, const Graph& right) {
  const std::uint32_t n = left.vertexCount();
  if (n != right.vertexCount() ||
      left.edges().size() != right.edges().size()) {
    return false;
  }
  std::vector<VertexId> mapping(n);
  for (VertexId v = 0; v < n; ++v) mapping[v] = v;
  do {
    bool valid = true;
    for (VertexId v = 0; v < n; ++v) {
      if (left.colors()[v] != right.colors()[mapping[v]]) {
        valid = false;
        break;
      }
    }
    if (!valid) continue;
    for (const Edge& edge : left.edges()) {
      if (!right.hasEdge(mapping[edge.first], mapping[edge.second])) {
        valid = false;
        break;
      }
    }
    if (valid) return true;
  } while (std::next_permutation(mapping.begin(), mapping.end()));
  return false;
}

Graph relabelGraph(const Graph& graph, const std::vector<VertexId>& mapping) {
  const std::uint32_t n = graph.vertexCount();
  std::vector<ColorId> colors(n);
  for (VertexId v = 0; v < n; ++v) {
    colors[mapping[v]] = graph.colors()[v];
  }
  std::vector<Edge> edges;
  edges.reserve(graph.edges().size());
  for (const Edge& edge : graph.edges()) {
    edges.push_back({mapping[edge.first], mapping[edge.second]});
  }
  return Graph::fromNormalized(n, std::move(colors), std::move(edges));
}

void validateCertificate(const Graph& left, const Graph& right,
                         const std::vector<VertexId>& certificate) {
  const std::uint32_t n = left.vertexCount();
  check(certificate.size() == n, "certificate length");
  std::vector<char> used(n, false);
  for (VertexId v = 0; v < n; ++v) {
    check(certificate[v] < n && !used[certificate[v]],
          "certificate is bijection");
    used[certificate[v]] = true;
    check(left.colors()[v] == right.colors()[certificate[v]],
          "certificate preserves colors");
  }
  for (const Edge& edge : left.edges()) {
    check(right.hasEdge(certificate[edge.first], certificate[edge.second]),
          "certificate preserves edges");
  }
  for (const Edge& edge : right.edges()) {
    check(left.hasEdge(
              static_cast<VertexId>(std::find(certificate.begin(),
                                              certificate.end(),
                                              edge.first) -
                                    certificate.begin()),
              static_cast<VertexId>(std::find(certificate.begin(),
                                              certificate.end(),
                                              edge.second) -
                                    certificate.begin())),
          "certificate reflects all right edges");
  }
}

void testBigUint() {
  check(BigUint::factorial(0).decimal() == "1", "0!");
  check(BigUint::factorial(1).decimal() == "1", "1!");
  check(BigUint::factorial(5).decimal() == "120", "5!");
  BigUint value(1);
  value.multiply(10000);
  value.multiply(2);
  check(value.decimal() == "20000", "biguint scalar carry");
  check(BigUint::power(BigUint(2), 20).decimal() == "1048576",
        "biguint power");
}

void testInputNormalization() {
  GraphInput badVertex;
  badVertex.vertexCount = 2;
  badVertex.colors = {0, 0};
  badVertex.edges = {{0, 1}, {1, 5}};
  LoadResult bad = Graph::load(badVertex);
  check(!bad.ok && bad.error.find("out-of-range") != std::string::npos,
        "out-of-range edge rejected");

  GraphInput duplicates;
  duplicates.vertexCount = 3;
  duplicates.colors = {1, 2, 3};
  duplicates.edges = {{0, 1}, {1, 0}, {0, 1}, {1, 2}};
  LoadResult dedup = Graph::load(duplicates);
  check(dedup.ok, "duplicate input loads");
  check(dedup.report.duplicateEdgeCount == 2, "duplicate count");
  check(dedup.graph.edges().size() == 2, "duplicate edges deduplicated");
  check(dedup.graph.colorRanks()[0] == 0 &&
            dedup.graph.colorRanks()[1] == 1 &&
            dedup.graph.colorRanks()[2] == 2,
        "color ranks preserve order");

  LoadOptions rejectDuplicates;
  rejectDuplicates.duplicateEdges = DuplicateEdgePolicy::Reject;
  check(!Graph::load(duplicates, rejectDuplicates).ok,
        "duplicate policy reject");

  GraphInput loops;
  loops.vertexCount = 2;
  loops.colors = {0, 0};
  loops.edges = {{0, 0}, {0, 1}};
  check(!Graph::load(loops).ok, "self-loop default rejected");
  LoadOptions removeLoops;
  removeLoops.selfLoops = SelfLoopPolicy::Remove;
  LoadResult loopResult = Graph::load(loops, removeLoops);
  check(loopResult.ok && loopResult.report.selfLoopCount == 1,
        "self-loop counted and removed");
  check(loopResult.graph.edges().size() == 1, "loop removal keeps edge");
}

void testStructuralGroups() {
  Graph star = makeGraph(5, std::vector<ColorId>(5, 0),
                         {{0, 1}, {0, 2}, {0, 3}, {0, 4}});
  CanonicalResult starResult = canonicalize(star);
  check(starResult.ok, "star canonical ok");
  check(starResult.automorphismOrder.decimal() == "24", "K1,4 group");
  check(starResult.canonicalEdges.size() == 4, "star edge code size");

  std::vector<Edge> completeEdges;
  for (VertexId u = 0; u < 5; ++u) {
    for (VertexId v = u + 1; v < 5; ++v) completeEdges.push_back({u, v});
  }
  Graph complete = makeGraph(5, std::vector<ColorId>(5, 7),
                             std::move(completeEdges));
  CanonicalResult completeResult = canonicalize(complete);
  check(completeResult.automorphismOrder.decimal() == "120", "K5 group");
  check(completeResult.canonicalEdges.size() == 10, "K5 edges");

  Graph bipartite = makeGraph(
      6, std::vector<ColorId>(6, 0),
      {{0, 3}, {0, 4}, {0, 5}, {1, 3}, {1, 4}, {1, 5},
       {2, 3}, {2, 4}, {2, 5}});
  CanonicalResult bipartiteResult = canonicalize(bipartite);
  check(bipartiteResult.automorphismOrder.decimal() == "72",
        "K3,3 group");

  Graph disconnectedEdges =
      makeGraph(4, std::vector<ColorId>(4, 0), {{0, 1}, {2, 3}});
  CanonicalResult disconnectedResult = canonicalize(disconnectedEdges);
  check(disconnectedResult.automorphismOrder.decimal() == "8",
        "two K2 components group");

  Graph isolated = makeGraph(5, std::vector<ColorId>(5, 3), {});
  CanonicalResult isolatedResult = canonicalize(isolated);
  check(isolatedResult.automorphismOrder.decimal() == "120",
        "five isolated vertices group");

  Graph binaryTree = makeGraph(
      7, std::vector<ColorId>(7, 0),
      {{0, 1}, {0, 2}, {1, 3}, {1, 4}, {2, 5}, {2, 6}});
  CanonicalResult treeResult = canonicalize(binaryTree);
  check(treeResult.automorphismOrder.decimal() == "8",
        "perfect binary tree depth two group");

  Graph cycle6 = makeGraph(6, std::vector<ColorId>(6, 0),
                           {{0, 1}, {1, 2}, {2, 3},
                            {3, 4}, {4, 5}, {5, 0}});
  CanonicalResult cycleResult = canonicalize(cycle6);
  check(cycleResult.automorphismOrder.decimal() == "12", "C6 group");
  check(cycleResult.ok, "C6 canonical ok");

  Graph coloredCycle4 = makeGraph(
      4, std::vector<ColorId>{0, 2, 0, 2},
      {{0, 2}, {0, 3}, {1, 2}, {1, 3}});
  CanonicalResult coloredCycleResult = canonicalize(coloredCycle4);
  check(coloredCycleResult.automorphismOrder.decimal() == "2",
        "colored C4 stabilizer");

  std::vector<Edge> cubeEdges;
  for (VertexId mask = 0; mask < 8; ++mask) {
    for (VertexId bit = 0; bit < 3; ++bit) {
      VertexId coordinate = 1u << bit;
      if ((mask & coordinate) == 0) cubeEdges.push_back({mask, mask | coordinate});
    }
  }
  Graph cube3 = makeGraph(8, std::vector<ColorId>(8, 0), cubeEdges);
  CanonicalResult cubeResult = canonicalize(cube3);
  check(cubeResult.automorphismOrder.decimal() == "48", "Q3 group");
  check(cubeResult.canonicalEdges.size() == 12, "Q3 edge code");

  std::vector<Edge> gridEdges;
  const std::uint32_t gridWidth = 4;
  const std::uint32_t gridHeight = 3;
  auto gridId = [&](std::uint32_t x, std::uint32_t y) {
    return y * gridWidth + x;
  };
  for (std::uint32_t y = 0; y < gridHeight; ++y) {
    for (std::uint32_t x = 0; x + 1 < gridWidth; ++x) {
      gridEdges.push_back({gridId(x, y), gridId(x + 1, y)});
    }
  }
  for (std::uint32_t y = 0; y + 1 < gridHeight; ++y) {
    for (std::uint32_t x = 0; x < gridWidth; ++x) {
      gridEdges.push_back({gridId(x, y), gridId(x, y + 1)});
    }
  }
  Graph grid3x4 = makeGraph(12, std::vector<ColorId>(12, 0), gridEdges);
  CanonicalResult gridResult = canonicalize(grid3x4);
  check(gridResult.automorphismOrder.decimal() == "4", "3x4 grid group");
}

void testRandomDifferential(std::mt19937& rng) {
  std::uniform_int_distribution<std::uint32_t> nDistribution(1, 8);
  std::uniform_real_distribution<double> probability(0.08, 0.75);
  std::uniform_int_distribution<int> colorDistribution(0, 2);

  for (int iteration = 0; iteration < 2000; ++iteration) {
    std::uint32_t n = nDistribution(rng);
    std::uint32_t colorCount = 1 + (iteration % 3);
    std::vector<ColorId> colors(n);
    for (ColorId& color : colors) color = colorDistribution(rng) % colorCount;
    double p = probability(rng);
    std::vector<Edge> edges;
    for (VertexId u = 0; u < n; ++u) {
      for (VertexId v = u + 1; v < n; ++v) {
        if (std::bernoulli_distribution(p)(rng)) edges.push_back({u, v});
      }
    }
    Graph graph = makeGraph(n, colors, edges);
    CanonicalResult canonical = canonicalize(graph);
    check(canonical.ok, "random canonical completion");
    std::uint64_t expectedAut = bruteAutomorphismCount(graph);
    std::uint64_t actualAut =
        std::stoull(canonical.automorphismOrder.decimal());
    if (actualAut != expectedAut) {
      std::cerr << "AUT MISMATCH iteration=" << iteration << " n=" << n
                << " expected=" << expectedAut << " actual=" << actualAut
                << " colors=";
      for (ColorId color : colors) std::cerr << color << ',';
      std::cerr << " edges=";
      for (const Edge& edge : edges)
        std::cerr << '(' << edge.first << ',' << edge.second << ')';
      std::cerr << '\n';
    }
    check(actualAut == expectedAut, "random automorphism order");

    std::vector<VertexId> permutation(n);
    for (VertexId v = 0; v < n; ++v) permutation[v] = v;
    std::shuffle(permutation.begin(), permutation.end(), rng);
    Graph relabeled = relabelGraph(graph, permutation);
    CanonicalResult relabeledCanonical = canonicalize(relabeled);
    if (relabeledCanonical.canonicalColors != canonical.canonicalColors ||
        relabeledCanonical.canonicalEdges != canonical.canonicalEdges) {
      std::cerr << "CANON MISMATCH iteration=" << iteration << " n=" << n
                << " order0=";
      for (VertexId v : canonical.canonicalOrder) std::cerr << v << ',';
      std::cerr << " order1=";
      for (VertexId v : relabeledCanonical.canonicalOrder) std::cerr << v << ',';
      std::cerr << '\n';
    }
    check(relabeledCanonical.canonicalColors == canonical.canonicalColors,
          "canonical colors invariant under relabeling");
    check(relabeledCanonical.canonicalEdges == canonical.canonicalEdges,
          "canonical edges invariant under relabeling");
    check(relabeledCanonical.automorphismOrder.decimal() ==
              canonical.automorphismOrder.decimal(),
          "group order invariant under relabeling");

    CompareResult comparison = compareGraphs(graph, relabeled);
    check(comparison.ok && comparison.isomorphic,
          "relabeled graph compared isomorphic");
    if (comparison.isomorphic) {
      validateCertificate(graph, relabeled, comparison.certificate);
    }

    if (iteration % 2 == 0) {
      std::vector<ColorId> otherColors(n);
      for (ColorId& color : otherColors)
        color = colorDistribution(rng) % colorCount;
      std::vector<Edge> otherEdges;
      for (VertexId u = 0; u < n; ++u) {
        for (VertexId v = u + 1; v < n; ++v) {
          if (std::bernoulli_distribution(probability(rng))(rng)) {
            otherEdges.push_back({u, v});
          }
        }
      }
      Graph other = makeGraph(n, otherColors, otherEdges);
      CompareResult pair = compareGraphs(graph, other);
      bool expectedIso = bruteIsomorphic(graph, other);
      check(pair.isomorphic == expectedIso,
            "random pair isomorphism matches brute force");
      if (expectedIso && pair.isomorphic)
        validateCertificate(graph, other, pair.certificate);
    }
  }
}

}  // namespace

int main() {
  testBigUint();
  testInputNormalization();
  testStructuralGroups();
  std::mt19937 rng(20261212u);
  testRandomDifferential(rng);

  std::cout << "checks=" << checks << " failures=" << failures << '\n';
  return failures == 0 ? 0 : 1;
}
