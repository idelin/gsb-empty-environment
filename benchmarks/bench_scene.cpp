#include "gsb/visibility.h"
#include "scale_scene.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/resource.h>
#include <vector>

using namespace gsb;

namespace {

double elapsed_ms(const std::chrono::steady_clock::time_point& start,
                  const std::chrono::steady_clock::time_point& end) {
  return std::chrono::duration<double, std::milli>(end - start).count();
}

std::uint64_t mix_double(std::uint64_t hash, double value) {
  std::uint64_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  hash ^= bits + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
  return hash;
}

}  // namespace

int main(int argc, char** argv) {
  int total_edges = 40000;
  int hole_count = 600;
  int view_count = 2000;
  int pair_count = 100000;
  std::uint64_t seed = 0x123456789abcdef0ULL;
  for (int i = 1; i < argc; ++i) {
    std::string argument = argv[i];
    auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
    if (argument == "--edges") total_edges = std::atoi(next().c_str());
    else if (argument == "--holes") hole_count = std::atoi(next().c_str());
    else if (argument == "--views") view_count = std::atoi(next().c_str());
    else if (argument == "--pairs") pair_count = std::atoi(next().c_str());
    else if (argument == "--seed") seed = std::strtoull(next().c_str(), nullptr, 10);
  }

  const auto generation_start = std::chrono::steady_clock::now();
  gsb::bench::ScaleData data =
      gsb::bench::make_scale_data(total_edges, hole_count, view_count, pair_count, seed);
  const auto generation_end = std::chrono::steady_clock::now();

  VisibilityOptions options;  // Default: strict closed-boundary visibility.
  const auto build_start = std::chrono::steady_clock::now();
  VisibilityEngine engine(std::move(data.scene), options);
  const auto build_end = std::chrono::steady_clock::now();
  if (!engine.valid()) {
    std::fprintf(stderr, "engine construction failed: %s\n", engine.error().c_str());
    return 2;
  }

  std::printf("scale scene: edges=%zu vertices=%zu holes=%d views=%zu pairs=%zu\n",
              engine.edge_count(), engine.vertex_count(), hole_count,
              data.views.size(), data.pairs.size());
  std::printf("generation=%.3f ms  engine_build_validate=%.3f ms  engine_memory=%.2f MiB\n",
              elapsed_ms(generation_start, generation_end),
              elapsed_ms(build_start, build_end),
              engine.memory_bytes() / (1024.0 * 1024.0));

  std::uint64_t checksum = 0x123456789abcdef0ULL;
  std::size_t total_polygon_vertices = 0;
  double total_area = 0.0;
  int failed_views = 0;
  std::string first_error;
  std::size_t first_failed_view = 0;

  const auto visibility_start = std::chrono::steady_clock::now();
  for (std::size_t view_index = 0; view_index < data.views.size(); ++view_index) {
    const Point& view = data.views[view_index];
    VisibilityResult result = engine.visibility(view);
    if (!result.ok()) {
      ++failed_views;
      if (first_error.empty()) {
        first_error = result.error;
        first_failed_view = view_index;
      }
      continue;
    }
    total_polygon_vertices += result.polygon.size();
    total_area += result.area;
    checksum = mix_double(checksum, result.area);
    checksum ^= static_cast<std::uint64_t>(result.polygon.size()) *
                0x9e3779b97f4a7c15ULL;
  }
  const auto visibility_end = std::chrono::steady_clock::now();
  const double visibility_ms = elapsed_ms(visibility_start, visibility_end);

  const auto pair_start = std::chrono::steady_clock::now();
  std::vector<std::uint8_t> pair_flags = engine.batch_visible(
      data.pairs, PairPolicy::ClosedBoundaryIntersectionBlocks);
  const auto pair_end = std::chrono::steady_clock::now();
  const double pair_ms = elapsed_ms(pair_start, pair_end);
  int visible_pairs = 0;
  for (std::uint8_t flag : pair_flags) visible_pairs += flag ? 1 : 0;
  checksum ^= static_cast<std::uint64_t>(visible_pairs);

  const auto weak_start = std::chrono::steady_clock::now();
  std::vector<std::uint8_t> weak_flags = engine.batch_visible(
      data.pairs, PairPolicy::InteriorPenetrationBlocks);
  const auto weak_end = std::chrono::steady_clock::now();
  int weak_visible = 0;
  for (std::uint8_t flag : weak_flags) weak_visible += flag ? 1 : 0;

  struct rusage usage{};
  getrusage(RUSAGE_SELF, &usage);

  const double query_total_ms = visibility_ms + pair_ms;
  std::printf("visibility: %.3f ms (%.4f ms/view), avg polygon vertices=%.1f, failed=%d\n",
              visibility_ms, visibility_ms / static_cast<double>(data.views.size()),
              static_cast<double>(total_polygon_vertices) /
                  std::max<std::size_t>(1, data.views.size() - failed_views),
              failed_views);
  if (!first_error.empty()) {
    const Point& failed_view = data.views[first_failed_view];
    std::printf("first failed view index=%zu point=(%.17g,%.17g) error=%s\n",
                first_failed_view, failed_view.x, failed_view.y, first_error.c_str());
  }
  std::printf("pairs strict-closed: %.3f ms (%.3f ns/query), visible=%d/%zu\n", pair_ms,
              pair_ms * 1e6 / std::max<std::size_t>(1, data.pairs.size()),
              visible_pairs, data.pairs.size());
  std::printf("pairs boundary-touch allowed: %.3f ms, visible=%d/%zu\n",
              elapsed_ms(weak_start, weak_end), weak_visible, data.pairs.size());
  std::printf("QUERY TOTAL (visibility + strict pairs): %.3f ms  target=620 ms  speed_vs_33s=%.2fx\n",
              query_total_ms, 33000.0 / std::max(1.0, query_total_ms));
  std::printf("checksum=%llu total_area=%.17g ru_maxrss=%ld bytes (%.1f MiB)\n",
              static_cast<unsigned long long>(checksum), total_area, usage.ru_maxrss,
              usage.ru_maxrss / (1024.0 * 1024.0));
  return failed_views ? 1 : 0;
}
