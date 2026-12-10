#pragma once

#include "emst/emst.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <random>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <sys/resource.h>
#endif

namespace emst_bench {

using emst::Edge;
using emst::Point3;
using emst::Result;
using u64 = std::uint64_t;

inline double now_seconds() {
  using clock = std::chrono::steady_clock;
  return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
}

inline long long peak_rss_bytes() {
#if defined(__APPLE__)
  struct rusage usage {};
  if (getrusage(RUSAGE_SELF, &usage) == 0) {
    return static_cast<long long>(usage.ru_maxrss);
  }
#endif
  return -1;
}

inline std::vector<Point3> generate_points(std::size_t n,
                                          const std::string& mode) {
  std::mt19937_64 rng(0x5eed1234cafef00dULL ^ static_cast<u64>(n));
  std::vector<Point3> points(n);

  if (mode == "random") {
    std::uniform_real_distribution<double> distribution(0.0, 1.0);
    for (Point3& point : points) {
      point = {distribution(rng), distribution(rng), distribution(rng)};
    }
  } else if (mode == "planar") {
    std::uniform_real_distribution<double> distribution(0.0, 1.0);
    for (Point3& point : points) {
      point = {distribution(rng), distribution(rng), 0.0};
    }
  } else if (mode == "cluster") {
    constexpr std::uint32_t cluster_count = 32;
    std::uniform_real_distribution<double> center_distribution(0.0, 1.0);
    std::normal_distribution<double> spread(0.0, 0.018);
    std::vector<Point3> centers(cluster_count);
    for (Point3& center : centers) {
      center = {center_distribution(rng), center_distribution(rng),
                center_distribution(rng)};
    }
    std::uniform_int_distribution<std::uint32_t> cluster_choice(
        0, cluster_count - 1);
    for (Point3& point : points) {
      const Point3& center = centers[cluster_choice(rng)];
      point = {center.x + spread(rng), center.y + spread(rng),
               center.z + spread(rng)};
    }
  } else if (mode == "filament") {
    std::uniform_real_distribution<double> t_distribution(0.0, 1.0);
    std::normal_distribution<double> noise(0.0, 0.006);
    for (std::size_t i = 0; i < n; ++i) {
      const double t = t_distribution(rng);
      const double angle = 6.283185307179586 * t * 3.0;
      points[i] = {0.5 + 0.42 * t + noise(rng),
                    0.5 + 0.25 * std::sin(angle) + noise(rng),
                    0.5 + 0.25 * std::cos(angle) + noise(rng)};
    }
  } else if (mode == "duplicate") {
    const std::size_t unique_count = std::max<std::size_t>(1, n / 100);
    std::uniform_real_distribution<double> distribution(0.0, 1.0);
    std::vector<Point3> base(unique_count);
    for (Point3& point : base) {
      point = {distribution(rng), distribution(rng), distribution(rng)};
    }
    for (std::size_t i = 0; i < n; ++i) {
      points[i] = base[i % unique_count];
    }
  } else if (mode == "all-duplicate") {
    const Point3 duplicate{0.37, -0.82, 1.25};
    for (Point3& point : points) {
      point = duplicate;
    }
  } else if (mode == "scale") {
    std::uniform_real_distribution<double> distribution(-1.0, 1.0);
    for (Point3& point : points) {
      point = {1.0e12 * distribution(rng), 1.0e12 * distribution(rng),
               1.0e12 * distribution(rng)};
    }
  } else if (mode == "offset") {
    std::uniform_real_distribution<double> distribution(-1.0, 1.0);
    for (Point3& point : points) {
      point = {1.0e12 + 1.0e3 * distribution(rng),
               -1.0e12 + 1.0e3 * distribution(rng),
               1.0e-6 * distribution(rng)};
    }
  } else {
    std::fprintf(stderr, "unknown mode: %s\n", mode.c_str());
    std::exit(2);
  }
  return points;
}

inline bool validate_tree(const Result& result, std::size_t n) {
  if (result.edges.size() != n - 1) return false;
  std::vector<std::uint32_t> parent(n);
  std::iota(parent.begin(), parent.end(), std::uint32_t{0});
  auto find = [&](std::uint32_t x) {
    while (parent[x] != x) {
      parent[x] = parent[parent[x]];
      x = parent[x];
    }
    return x;
  };
  for (const Edge& edge : result.edges) {
    if (edge.u >= n || edge.v >= n || edge.u == edge.v) return false;
    const std::uint32_t a = find(edge.u);
    const std::uint32_t b = find(edge.v);
    if (a == b) return false;
    parent[a] = b;
  }
  const std::uint32_t root = find(0);
  for (std::uint32_t i = 1; i < n; ++i) {
    if (find(i) != root) return false;
  }
  return true;
}

}  // namespace emst_bench
