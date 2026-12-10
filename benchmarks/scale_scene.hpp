#pragma once

#include "gsb/visibility.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

namespace gsb::bench {

constexpr double kPi = 3.14159265358979323846;

struct ScaleData {
  gsb::Scene scene;
  std::vector<gsb::Point> views;
  std::vector<gsb::PairQuery> pairs;
};

inline double random_unit(std::mt19937_64& rng) {
  return std::uniform_real_distribution<double>(0.0, 1.0)(rng);
}

inline ScaleData make_scale_data(int total_edges = 40000, int hole_count = 600,
                                 int view_count = 2000, int pair_count = 100000,
                                 std::uint64_t seed = 0x123456789abcdef0ULL) {
  std::mt19937_64 rng(seed);
  ScaleData data;

  const int outer_edges = 2000;
  const double half = 500.0;
  const double side = 2.0 * half;
  const double perimeter = 4.0 * side;
  gsb::Ring outer;
  outer.reserve(outer_edges);
  for (int i = 0; i < outer_edges; ++i) {
    const double s = static_cast<double>(i) * perimeter / outer_edges;
    double x = 0.0;
    double y = 0.0;
    if (s < side) {
      x = -half + s;
      y = -half;
    } else if (s < 2.0 * side) {
      x = half;
      y = -half + (s - side);
    } else if (s < 3.0 * side) {
      x = half - (s - 2.0 * side);
      y = half;
    } else {
      x = -half;
      y = half - (s - 3.0 * side);
    }
    const double wobble = 0.8 * std::sin(static_cast<double>(i) * 0.37) +
                          0.25 * std::sin(static_cast<double>(i) * 1.13);
    x += 0.35 * wobble;
    y += 0.35 * wobble;
    outer.push_back({x, y});
  }
  data.scene.outer = std::move(outer);

  const int hole_edges_total = total_edges - outer_edges;
  const int base_edges = hole_edges_total / hole_count;
  const int extra = hole_edges_total - base_edges * hole_count;

  struct HoleCenter {
    double x, y, radius;
  };
  std::vector<HoleCenter> centers;
  centers.reserve(hole_count);

  for (int h = 0; h < hole_count; ++h) {
    const int k = base_edges + (h < extra ? 1 : 0);
    const int column = h % 25;
    const int row = h / 25;
    const double cx = -480.0 + column * 40.0;
    const double cy = -460.0 + row * 40.0;
    const double base_radius = 8.0 + 4.0 * random_unit(rng);
    gsb::Ring hole;
    hole.reserve(k);
    double max_radius = 0.0;
    for (int i = 0; i < k; ++i) {
      const double angle = 2.0 * kPi * i / k;
      const double radius = base_radius * (0.72 + 0.55 * random_unit(rng));
      max_radius = std::max(max_radius, radius);
      hole.push_back({cx + radius * std::cos(angle), cy + radius * std::sin(angle)});
    }
    data.scene.holes.push_back(std::move(hole));
    centers.push_back({cx, cy, max_radius + 1.5});
  }

  constexpr int special_boundary_views = 32;
  const int random_views = std::max(0, view_count - special_boundary_views);
  data.views.reserve(view_count);
  std::uniform_real_distribution<double> coordinate(-492.0, 492.0);
  int attempts = 0;
  while (static_cast<int>(data.views.size()) < random_views && attempts < 200000) {
    ++attempts;
    const gsb::Point p{coordinate(rng), coordinate(rng)};
    bool free = true;
    for (const HoleCenter& center : centers) {
      const double dx = p.x - center.x;
      const double dy = p.y - center.y;
      if (dx * dx + dy * dy < center.radius * center.radius) {
        free = false;
        break;
      }
    }
    if (free) data.views.push_back(p);
  }
  while (static_cast<int>(data.views.size()) < random_views) {
    data.views.push_back({coordinate(rng), coordinate(rng)});
  }

  for (int i = 0; i < 24; ++i) {
    const int h = static_cast<int>(random_unit(rng) * hole_count) % hole_count;
    const gsb::Ring& hole = data.scene.holes[static_cast<std::size_t>(h)];
    data.views.push_back(
        hole[static_cast<std::size_t>(random_unit(rng) * hole.size())]);
  }
  for (int i = 0; i < 8; ++i) {
    const gsb::Ring& outer_ring = data.scene.outer;
    data.views.push_back(
        outer_ring[static_cast<std::size_t>(random_unit(rng) * outer_ring.size())]);
  }

  data.pairs.reserve(pair_count);
  for (int i = 0; i < pair_count; ++i) {
    const std::size_t a = static_cast<std::size_t>(rng()) % data.views.size();
    std::size_t b = static_cast<std::size_t>(rng()) % data.views.size();
    if (a == b && data.views.size() > 1) b = (b + 1) % data.views.size();
    data.pairs.push_back({data.views[a], data.views[b]});
  }
  return data;
}

}  // namespace gsb::bench
