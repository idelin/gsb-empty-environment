#include "gsb/graph.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#if defined(__APPLE__) || defined(__linux__)
#include <sys/resource.h>
#endif

using namespace gsb;

namespace {

double nowSeconds() {
  return std::chrono::duration<double>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::uint64_t maxRssKib() {
#if defined(__APPLE__) || defined(__linux__)
  struct rusage usage {};
  getrusage(RUSAGE_SELF, &usage);
#if defined(__APPLE__)
  return static_cast<std::uint64_t>(usage.ru_maxrss / 1024);
#else
  return static_cast<std::uint64_t>(usage.ru_maxrss);
#endif
#else
  return 0;
#endif
}

Graph allSame(std::uint32_t n, std::vector<Edge> edges) {
  return Graph::fromNormalized(n, std::vector<ColorId>(n, 0),
                               std::move(edges));
}

Graph makeIsolated() {
  return allSame(50000, {});
}

Graph makeMatching() {
  std::vector<Edge> edges;
  edges.reserve(25000);
  for (std::uint32_t i = 0; i < 25000; ++i) {
    edges.push_back({2 * i, 2 * i + 1});
  }
  return allSame(50000, std::move(edges));
}

Graph makeStarForest() {
  std::vector<Edge> edges;
  edges.reserve(49000);
  for (std::uint32_t block = 0; block < 1000; ++block) {
    VertexId center = block * 50;
    for (VertexId leaf = center + 1; leaf < center + 50; ++leaf) {
      edges.push_back({center, leaf});
    }
  }
  return allSame(50000, std::move(edges));
}

Graph makeCliqueForest() {
  std::vector<Edge> edges;
  edges.reserve(225000);
  for (std::uint32_t block = 0; block < 5000; ++block) {
    VertexId base = block * 10;
    for (VertexId u = 0; u < 10; ++u) {
      for (VertexId v = u + 1; v < 10; ++v) {
        edges.push_back({base + u, base + v});
      }
    }
  }
  return allSame(50000, std::move(edges));
}

Graph makePerfectBinaryTree() {
  const std::uint32_t n = 32767;
  std::vector<Edge> edges;
  edges.reserve(n - 1);
  for (VertexId vertex = 1; vertex < n; ++vertex) {
    edges.push_back({(vertex - 1) / 2, vertex});
  }
  return allSame(n, std::move(edges));
}

Graph makeCycle() {
  std::vector<Edge> edges;
  edges.reserve(50000);
  for (VertexId i = 0; i < 50000; ++i) {
    edges.push_back({i, (i + 1) % 50000});
  }
  return allSame(50000, std::move(edges));
}

Graph makeGrid() {
  const std::uint32_t width = 200;
  const std::uint32_t height = 250;
  std::vector<Edge> edges;
  edges.reserve(99550);
  auto id = [&](std::uint32_t x, std::uint32_t y) {
    return y * width + x;
  };
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x + 1 < width; ++x) {
      edges.push_back({id(x, y), id(x + 1, y)});
    }
  }
  for (std::uint32_t y = 0; y + 1 < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      edges.push_back({id(x, y), id(x, y + 1)});
    }
  }
  return allSame(width * height, std::move(edges));
}

Graph makeHypercube15() {
  const std::uint32_t n = 1u << 15;
  std::vector<Edge> edges;
  edges.reserve(245760);
  for (std::uint32_t mask = 0; mask < n; ++mask) {
    for (std::uint32_t bit = 0; bit < 15; ++bit) {
      std::uint32_t coordinate = 1u << bit;
      if ((mask & coordinate) == 0) {
        edges.push_back({mask, mask | coordinate});
      }
    }
  }
  return allSame(n, std::move(edges));
}

Graph makeRandomMatchingUnion() {
  const std::uint32_t n = 50000;
  std::mt19937_64 rng(0x58826dc20ULL);
  std::vector<Edge> edges;
  edges.reserve(300000);
  std::vector<VertexId> vertices(n);
  for (std::uint32_t matching = 0; matching < 6; ++matching) {
    for (VertexId v = 0; v < n; ++v) vertices[v] = v;
    std::shuffle(vertices.begin(), vertices.end(), rng);
    for (std::uint32_t i = 0; i < n; i += 2) {
      edges.push_back({vertices[i], vertices[i + 1]});
    }
  }
  return allSame(n, std::move(edges));
}

Graph makeColoredRandom() {
  const std::uint32_t n = 50000;
  const std::uint64_t targetEdges = 300000;
  std::mt19937_64 rng(123456789ULL);
  std::vector<ColorId> colors(n);
  for (ColorId& color : colors) {
    color = static_cast<ColorId>(rng() % 32);
  }
  std::vector<std::uint64_t> keys;
  keys.reserve(static_cast<std::size_t>(targetEdges * 2));
  while (keys.size() < targetEdges) {
    VertexId u = static_cast<VertexId>(rng() % n);
    VertexId v = static_cast<VertexId>(rng() % n);
    if (u == v) continue;
    if (u > v) std::swap(u, v);
    keys.push_back((static_cast<std::uint64_t>(u) << 32) | v);
  }
  std::sort(keys.begin(), keys.end());
  keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
  std::vector<Edge> edges;
  edges.reserve(keys.size());
  for (std::uint64_t key : keys) {
    edges.push_back({static_cast<VertexId>(key >> 32),
                     static_cast<VertexId>(key & 0xffffffffULL)});
  }
  return Graph::fromNormalized(n, std::move(colors), std::move(edges));
}

Graph makeBipartiteBlocks() {
  std::vector<Edge> edges;
  edges.reserve(250000);
  for (std::uint32_t block = 0; block < 2500; ++block) {
    VertexId base = block * 20;
    for (VertexId u = 0; u < 10; ++u) {
      for (VertexId v = 10; v < 20; ++v) {
        edges.push_back({base + u, base + v});
      }
    }
  }
  return allSame(50000, std::move(edges));
}

Graph makeHugeStar() {
  std::vector<Edge> edges;
  edges.reserve(49999);
  for (VertexId leaf = 1; leaf < 50000; ++leaf) edges.push_back({0, leaf});
  return allSame(50000, std::move(edges));
}

Graph makeSkewBipartite() {
  const VertexId smallSide = 6;
  std::vector<Edge> edges;
  edges.reserve(299964);
  for (VertexId u = 0; u < smallSide; ++u) {
    for (VertexId v = smallSide; v < 50000; ++v) {
      edges.push_back({u, v});
    }
  }
  return allSame(50000, std::move(edges));
}

using Generator = Graph (*)();

struct Family {
  const char* name;
  Generator generate;
};

Graph relabelGraphForVerify(const Graph& graph,
                            const std::vector<VertexId>& permutation) {
  const std::uint32_t n = graph.vertexCount();
  std::vector<ColorId> colors(n);
  for (VertexId v = 0; v < n; ++v) colors[permutation[v]] = graph.colors()[v];
  std::vector<Edge> edges;
  edges.reserve(graph.edges().size());
  for (const Edge& edge : graph.edges()) {
    edges.push_back({permutation[edge.first], permutation[edge.second]});
  }
  return Graph::fromNormalized(n, std::move(colors), std::move(edges));
}

bool verifyCertificate(const Graph& left, const Graph& right,
                       const std::vector<VertexId>& certificate) {
  const std::uint32_t n = left.vertexCount();
  if (certificate.size() != n || right.vertexCount() != n) return false;
  std::vector<char> used(n, false);
  std::vector<VertexId> inverse(n);
  for (VertexId v = 0; v < n; ++v) {
    VertexId target = certificate[v];
    if (target >= n || used[target]) return false;
    used[target] = true;
    inverse[target] = v;
    if (left.colors()[v] != right.colors()[target]) return false;
  }
  for (const Edge& edge : left.edges()) {
    if (!right.hasEdge(certificate[edge.first],
                       certificate[edge.second])) {
      return false;
    }
  }
  for (const Edge& edge : right.edges()) {
    if (!left.hasEdge(inverse[edge.first], inverse[edge.second])) {
      return false;
    }
  }
  return true;
}

int runVerification(const std::vector<Family>& families,
                     const std::string& selected) {
  std::mt19937 rng(0x51A7E11);
  int failures = 0;
  for (const Family& family : families) {
    if (selected != "all" && selected != family.name) continue;
    Graph graph = family.generate();
    std::vector<VertexId> permutation(graph.vertexCount());
    for (VertexId v = 0; v < graph.vertexCount(); ++v) permutation[v] = v;
    std::shuffle(permutation.begin(), permutation.end(), rng);
    Graph relabeled = relabelGraphForVerify(graph, permutation);
    double start = nowSeconds();
    CompareResult comparison = compareGraphs(graph, relabeled);
    double elapsed = nowSeconds() - start;
    bool certificateValid =
        comparison.isomorphic &&
        verifyCertificate(graph, relabeled, comparison.certificate);
    bool groupMatches =
        comparison.left.automorphismOrder.decimal() ==
        comparison.right.automorphismOrder.decimal();
    bool success = comparison.ok && comparison.isomorphic &&
                   certificateValid && groupMatches;
    if (!success) ++failures;
    std::cout << "{\"verify\":\"" << family.name << "\",\"ok\":"
              << (success ? "true" : "false")
              << ",\"seconds\":" << elapsed
              << ",\"certificate\":" << (certificateValid ? "true" : "false")
              << ",\"group_match\":" << (groupMatches ? "true" : "false")
              << ",\"rss_kib\":" << maxRssKib() << "}\n";
    if (!success && !comparison.ok) {
      std::cerr << "error: " << comparison.error << '\n';
    }
  }
  return failures == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<Family> families = {
      {"isolated", makeIsolated},
      {"matching", makeMatching},
      {"star_forest", makeStarForest},
      {"perfect_binary_tree_32767", makePerfectBinaryTree},
      {"clique_forest", makeCliqueForest},
      {"cycle_50k", makeCycle},
      {"grid_200x250", makeGrid},
      {"hypercube_q15", makeHypercube15},
      {"random_matchings_12reg", makeRandomMatchingUnion},
      {"colored_random_32colors", makeColoredRandom},
      {"bipartite_blocks_k10_10", makeBipartiteBlocks},
      {"huge_star", makeHugeStar},
      {"skew_bipartite_k6_k49994", makeSkewBipartite},
  };

  if (argc > 1 && std::string(argv[1]) == "verify") {
    return runVerification(families, argc > 2 ? argv[2] : "all");
  }

  std::string selected = argc > 1 ? argv[1] : "all";
  SolveOptions options;
  if (argc > 2) options.searchNodeLimit = std::stoull(argv[2]);

  for (const Family& family : families) {
    if (selected != "all" && selected != family.name) continue;
    Graph graph = family.generate();
    double start = nowSeconds();
    CanonicalResult result = canonicalize(graph, options);
    double elapsed = nowSeconds() - start;
    std::cout << "{\"family\":\"" << family.name << "\",\"ok\":"
              << (result.ok ? "true" : "false")
              << ",\"n\":" << graph.vertexCount()
              << ",\"m\":" << graph.edges().size()
              << ",\"seconds\":" << elapsed
              << ",\"aut_digits\":" << result.automorphismOrder.decimal().size()
              << ",\"nodes\":" << result.searchNodes
              << ",\"leaves\":" << result.leafCount
              << ",\"rss_kib\":" << maxRssKib() << "}\n";
    if (!result.ok) {
      std::cerr << "failure: " << result.error << '\n';
      return 1;
    }
  }
  return 0;
}
