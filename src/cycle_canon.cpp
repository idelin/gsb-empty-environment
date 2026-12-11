#include "engine_internal.hpp"

#include <algorithm>
#include <chrono>
#include <vector>

namespace gsb {

namespace {

int leastRotation(const std::vector<ColorId>& sequence) {
  const int n = static_cast<int>(sequence.size());
  std::vector<ColorId> doubled;
  doubled.reserve(2 * n);
  doubled.insert(doubled.end(), sequence.begin(), sequence.end());
  doubled.insert(doubled.end(), sequence.begin(), sequence.end());
  std::vector<int> failure(2 * n, -1);
  int start = 0;
  for (int j = 1; j < 2 * n; ++j) {
    int i = failure[j - start - 1];
    while (i != -1 && doubled[j] != doubled[start + i + 1]) {
      if (doubled[j] < doubled[start + i + 1]) start = j - i - 1;
      i = failure[i];
    }
    if (i == -1 && doubled[j] != doubled[start + i + 1]) {
      if (doubled[j] < doubled[start]) start = j;
      failure[j - start] = -1;
    } else {
      failure[j - start] = i + 1;
    }
  }
  return start % n;
}

bool containsSequence(const std::vector<ColorId>& pattern,
                      const std::vector<ColorId>& text) {
  const int m = static_cast<int>(pattern.size());
  std::vector<int> prefix(m, 0);
  for (int i = 1, j = 0; i < m; ++i) {
    while (j > 0 && pattern[i] != pattern[j]) j = prefix[j - 1];
    if (pattern[i] == pattern[j]) ++j;
    prefix[i] = j;
  }
  int matched = 0;
  for (ColorId value : text) {
    while (matched > 0 && value != pattern[matched]) {
      matched = prefix[matched - 1];
    }
    if (value == pattern[matched]) ++matched;
    if (matched == m) return true;
  }
  return false;
}

}  // namespace

CanonicalResult solveCycle(const Graph& graph) {
  const auto started = std::chrono::steady_clock::now();
  const std::uint32_t n = graph.vertexCount();
  if (n < 3 || graph.edges().size() != n) return CanonicalResult{};
  for (VertexId v = 0; v < n; ++v) {
    if (graph.adjacency()[v].size() != 2) return CanonicalResult{};
  }

  std::vector<VertexId> cycle;
  cycle.reserve(n);
  VertexId start = 0;
  VertexId previous = UINT32_MAX;
  VertexId current = start;
  for (std::uint32_t step = 0; step < n; ++step) {
    cycle.push_back(current);
    const auto& neighbors = graph.adjacency()[current];
    VertexId next = neighbors[0];
    if (next == previous) next = neighbors[1];
    previous = current;
    current = next;
  }

  std::vector<ColorId> colors(n);
  for (std::uint32_t i = 0; i < n; ++i) colors[i] = graph.colors()[cycle[i]];

  int forwardStart = leastRotation(colors);
  std::vector<VertexId> forwardOrder(n);
  std::vector<ColorId> forwardColors(n);
  for (std::uint32_t k = 0; k < n; ++k) {
    std::uint32_t index = (static_cast<std::uint32_t>(forwardStart) + k) % n;
    forwardOrder[k] = cycle[index];
    forwardColors[k] = colors[index];
  }

  std::vector<VertexId> reverseCycle(n);
  std::vector<ColorId> reverseColors(n);
  for (std::uint32_t i = 0; i < n; ++i) {
    std::uint32_t index = (n - i) % n;
    reverseCycle[i] = cycle[index];
    reverseColors[i] = colors[index];
  }
  int reverseStart = leastRotation(reverseColors);
  std::vector<VertexId> reverseOrder(n);
  std::vector<ColorId> reverseRotatedColors(n);
  for (std::uint32_t k = 0; k < n; ++k) {
    std::uint32_t index = (static_cast<std::uint32_t>(reverseStart) + k) % n;
    reverseOrder[k] = reverseCycle[index];
    reverseRotatedColors[k] = reverseColors[index];
  }

  bool chooseForward = forwardColors <= reverseRotatedColors;
  std::vector<VertexId> canonicalOrder =
      chooseForward ? std::move(forwardOrder) : std::move(reverseOrder);

  std::vector<int> prefix(n, 0);
  for (int i = 1, j = 0; i < static_cast<int>(n); ++i) {
    while (j > 0 && colors[i] != colors[j]) j = prefix[j - 1];
    if (colors[i] == colors[j]) ++j;
    prefix[i] = j;
  }
  int period = static_cast<int>(n) - prefix[n - 1];
  if (static_cast<int>(n) % period != 0) period = static_cast<int>(n);
  std::uint32_t rotations = n / static_cast<std::uint32_t>(period);

  std::vector<ColorId> reverseDoubled = reverseColors;
  reverseDoubled.insert(reverseDoubled.end(), reverseColors.begin(),
                        reverseColors.end());
  bool hasReflection = containsSequence(colors, reverseDoubled);

  BigUint automorphismOrder(rotations);
  if (hasReflection) automorphismOrder.multiply(2);

  double elapsed =
      std::chrono::duration<double>(
          std::chrono::steady_clock::now() - started)
          .count();
  return finishCanonicalResult(graph, std::move(canonicalOrder),
                               std::move(automorphismOrder), n, 1, elapsed);
}

}  // namespace gsb
