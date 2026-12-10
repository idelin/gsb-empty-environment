#include "bench_common.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <numeric>
#include <string>
#include <vector>

namespace {

using emst_bench::now_seconds;
using emst_bench::peak_rss_bytes;
using emst_bench::Point3;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

class Dsu {
 public:
  explicit Dsu(u32 n) : parent_(n), size_(n, 1), components_(n) {
    std::iota(parent_.begin(), parent_.end(), u32{0});
  }
  u32 find(u32 x) {
    while (parent_[x] != x) {
      parent_[x] = parent_[parent_[x]];
      x = parent_[x];
    }
    return x;
  }
  bool unite(u32 a, u32 b) {
    a = find(a);
    b = find(b);
    if (a == b) return false;
    if (size_[a] < size_[b]) std::swap(a, b);
    parent_[b] = a;
    size_[a] += size_[b];
    --components_;
    return true;
  }
  u32 components() const { return components_; }

 private:
  std::vector<u32> parent_;
  std::vector<u32> size_;
  u32 components_;
};

struct CandidateEdge {
  double weight;
  u32 u;
  u32 v;
};

u32 cell_index(double coordinate, double minimum, double range, u32 cells) {
  if (range <= 0.0) return 0;
  double scaled = (coordinate - minimum) / range;
  if (scaled < 0.0) scaled = 0.0;
  if (scaled > 1.0) scaled = 1.0;
  const u32 index = static_cast<u32>(std::floor(scaled * static_cast<double>(cells)));
  return std::min(index, cells - 1);
}

}  // namespace

int main(int argc, char** argv) {
  std::size_t n = 300000;
  std::string mode = "random";
  u32 grid_dimension = 64;
  int radius = 1;
  int runs = 1;

  for (int i = 1; i < argc; ++i) {
    std::string argument = argv[i];
    auto next_value = [&](const char* name) -> std::string {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "missing value for %s\n", name);
        std::exit(2);
      }
      return argv[++i];
    };
    if (argument == "--n") {
      n = std::stoull(next_value("--n"));
    } else if (argument == "--mode") {
      mode = next_value("--mode");
    } else if (argument == "--grid-dim") {
      grid_dimension = static_cast<u32>(std::stoul(next_value("--grid-dim")));
    } else if (argument == "--radius") {
      radius = std::stoi(next_value("--radius"));
    } else if (argument == "--runs") {
      runs = std::stoi(next_value("--runs"));
    } else if (argument == "--help" || argument == "-h") {
      std::printf("usage: emst_grid_baseline [--n N] [--mode M] "
                  "[--grid-dim G] [--radius R] [--runs R]\n");
      return 0;
    } else {
      std::fprintf(stderr, "unknown argument: %s\n", argument.c_str());
      return 2;
    }
  }

  const std::vector<Point3> points = emst_bench::generate_points(n, mode);
  double best_seconds = std::numeric_limits<double>::infinity();
  std::size_t candidate_count = 0;
  double total_weight = 0.0;
  bool connected = false;

  for (int run = 0; run < runs; ++run) {
    const double start = now_seconds();

    double minimum[3] = {points[0].x, points[0].y, points[0].z};
    double maximum[3] = {points[0].x, points[0].y, points[0].z};
    for (const Point3& point : points) {
      const double values[3] = {point.x, point.y, point.z};
      for (int axis = 0; axis < 3; ++axis) {
        minimum[axis] = std::min(minimum[axis], values[axis]);
        maximum[axis] = std::max(maximum[axis], values[axis]);
      }
    }
    const double range[3] = {maximum[0] - minimum[0],
                             maximum[1] - minimum[1],
                             maximum[2] - minimum[2]};

    const u64 cell_count =
        static_cast<u64>(grid_dimension) * grid_dimension * grid_dimension;
    std::vector<std::vector<u32>> grid(static_cast<std::size_t>(cell_count));
    std::vector<u32> cell_coordinate(n * 3);
    for (u32 i = 0; i < n; ++i) {
      const Point3& point = points[i];
      const u32 cx = cell_index(point.x, minimum[0], range[0], grid_dimension);
      const u32 cy = cell_index(point.y, minimum[1], range[1], grid_dimension);
      const u32 cz = cell_index(point.z, minimum[2], range[2], grid_dimension);
      cell_coordinate[static_cast<std::size_t>(i) * 3] = cx;
      cell_coordinate[static_cast<std::size_t>(i) * 3 + 1] = cy;
      cell_coordinate[static_cast<std::size_t>(i) * 3 + 2] = cz;
      const u64 cell = (static_cast<u64>(cx) * grid_dimension + cy) *
                           grid_dimension +
                       cz;
      grid[static_cast<std::size_t>(cell)].push_back(i);
    }

    std::vector<CandidateEdge> candidates;
    for (u32 i = 0; i < n; ++i) {
      const u32 cx = cell_coordinate[i * 3];
      const u32 cy = cell_coordinate[i * 3 + 1];
      const u32 cz = cell_coordinate[i * 3 + 2];

      for (int dz = -radius; dz <= radius; ++dz) {
        const int z = static_cast<int>(cz) + dz;
        if (z < 0 || z >= static_cast<int>(grid_dimension)) continue;
        for (int dy = -radius; dy <= radius; ++dy) {
          const int y = static_cast<int>(cy) + dy;
          if (y < 0 || y >= static_cast<int>(grid_dimension)) continue;
          for (int dx = -radius; dx <= radius; ++dx) {
            const int x = static_cast<int>(cx) + dx;
            if (x < 0 || x >= static_cast<int>(grid_dimension)) continue;
            const u64 cell =
                (static_cast<u64>(x) * grid_dimension + y) * grid_dimension +
                z;
            for (u32 j : grid[static_cast<std::size_t>(cell)]) {
              if (j <= i) continue;
              const Point3& a = points[i];
              const Point3& b = points[j];
              const double ddx = a.x - b.x;
              const double ddy = a.y - b.y;
              const double ddz = a.z - b.z;
              candidates.push_back(
                  {std::sqrt(ddx * ddx + ddy * ddy + ddz * ddz), i, j});
            }
          }
        }
      }
    }

    std::sort(candidates.begin(), candidates.end(),
              [](const CandidateEdge& lhs, const CandidateEdge& rhs) {
                if (lhs.weight != rhs.weight) return lhs.weight < rhs.weight;
                if (lhs.u != rhs.u) return lhs.u < rhs.u;
                return lhs.v < rhs.v;
              });

    Dsu dsu(static_cast<u32>(n));
    long double sum = 0.0L;
    std::size_t used = 0;
    for (const CandidateEdge& edge : candidates) {
      if (dsu.unite(edge.u, edge.v)) {
        sum += static_cast<long double>(edge.weight);
        ++used;
        if (used == n - 1) break;
      }
    }
    connected = (dsu.components() == 1);
    total_weight = static_cast<double>(sum);
    candidate_count = candidates.size();

    const double elapsed = now_seconds() - start;
    best_seconds = std::min(best_seconds, elapsed);
  }

  std::printf(
      "GRID_BASELINE mode=%s n=%zu grid_dim=%u radius=%d candidates=%zu "
      "edges_used=%zu connected=%d total=%.17g best_seconds=%.6f "
      "peak_rss_bytes=%lld\n",
      mode.c_str(), n, grid_dimension, radius, candidate_count,
      connected ? n - 1 : 0, connected ? 1 : 0, total_weight, best_seconds,
      peak_rss_bytes());
  return connected ? 0 : 3;
}
