#include "gsb/visibility.h"

#include "../src/geometry.hpp"
#include "../src/index.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <random>
#include <string>
#include <vector>

using namespace gsb;
using namespace gsb::detail;

namespace {

int g_failures = 0;

void check(bool condition, const std::string& message) {
  if (!condition) {
    std::printf("CHECK FAILED: %s\n", message.c_str());
    ++g_failures;
  }
}

bool nearly_equal(double a, double b, double relative_tolerance = 1e-11) {
  const double scale = std::max({1.0, std::fabs(a), std::fabs(b)});
  return std::fabs(a - b) <= relative_tolerance * scale;
}

bool is_simple_ccw_polygon(const std::vector<Point>& polygon) {
  const std::size_t n = polygon.size();
  if (n < 3) return false;
  double area2 = 0.0;
  for (std::size_t i = 0; i < n; ++i) {
    const Point& a = polygon[i];
    const Point& b = polygon[(i + 1) % n];
    if (length(b - a) <= 0.0) return false;
    area2 += a.x * b.y - a.y * b.x;
  }
  if (area2 <= 0.0 || !std::isfinite(area2)) return false;

  for (std::size_t i = 0; i < n; ++i) {
    const Point& a = polygon[i];
    const Point& b = polygon[(i + 1) % n];
    for (std::size_t j = i + 1; j < n; ++j) {
      const bool adjacent = (j == i + 1) || (i == 0 && j == n - 1);
      if (adjacent) continue;
      const Point& c = polygon[j];
      const Point& d = polygon[(j + 1) % n];
      if (closed_segments_intersect(a, b, c, d)) return false;
    }
  }
  return true;
}

Point probe_direction(const Point& a, const Point& b) {
  const double cr = cross(a, b);
  if (cr > 0.0) {
    const Point sum = a + b;
    if (sum.x != 0.0 || sum.y != 0.0) return sum;
  }
  double angle = std::atan2(cr, dot(a, b));
  if (angle < 0.0) angle += 2.0 * 3.14159265358979323846;
  const double half = angle * 0.5;
  const double c = std::cos(half);
  const double s = std::sin(half);
  return {a.x * c - a.y * s, a.x * s + a.y * c};
}

// Independent small-scene oracle: sort every vertex direction and use a BVH
// only as a ray primitive; each angular gap is evaluated directly.
double reference_visibility_area(const Scene& scene, const Point& viewpoint) {
  std::vector<Edge> edges;
  int edge_id = 0;
  auto add_ring_edges = [&](const Ring& ring) {
    for (std::size_t i = 0; i < ring.size(); ++i) {
      Edge edge;
      edge.a = ring[i];
      edge.b = ring[(i + 1) % ring.size()];
      edge.id = edge_id++;
      edges.push_back(edge);
    }
  };
  add_ring_edges(scene.outer);
  for (const Ring& ring : scene.holes) {
    add_ring_edges(ring);
  }
  BvhIndex index(std::move(edges), 4);

  std::vector<Point> directions;
  auto collect = [&](const Ring& ring) {
    for (const Point& p : ring) {
      const Point d = p - viewpoint;
      if (d.x != 0.0 || d.y != 0.0) directions.push_back(d);
    }
  };
  collect(scene.outer);
  for (const Ring& hole : scene.holes) collect(hole);

  std::sort(directions.begin(), directions.end(), [](const Point& a, const Point& b) {
    const int half_a = (a.y > 0.0 || (a.y == 0.0 && a.x >= 0.0)) ? 0 : 1;
    const int half_b = (b.y > 0.0 || (b.y == 0.0 && b.x >= 0.0)) ? 0 : 1;
    if (half_a != half_b) return half_a < half_b;
    const int orientation = orient_sign(Point{0, 0}, a, b);
    if (orientation != 0) return orientation > 0;
    return false;
  });

  std::vector<Point> rays;
  for (const Point& d : directions) {
    if (!rays.empty() && orient_sign(Point{0, 0}, rays.back(), d) == 0 &&
        dot(rays.back(), d) > 0.0) {
      continue;
    }
    rays.push_back(d);
  }

  std::vector<Point> raw;
  for (std::size_t i = 0; i < rays.size(); ++i) {
    const Point& left = rays[i];
    const Point& right = rays[(i + 1) % rays.size()];
    const Point probe = probe_direction(left, right);
    const RayHit hit = index.nearest_ray(viewpoint, probe, 0.0);
    if (!hit.found) return -1.0;
    const Edge& blocker = index.edges()[static_cast<std::size_t>(hit.edge)];
    const RayHit start = index.intersect_edge(viewpoint, left, blocker);
    const RayHit end = index.intersect_edge(viewpoint, right, blocker);
    if (!start.found || !end.found) return -1.0;
    raw.push_back(start.point);
    raw.push_back(end.point);
  }
  return polygon_area(raw);
}

Scene known_hole_scene() {
  Scene scene;
  scene.outer = {{-10, -10}, {10, -10}, {10, 10}, {-10, 10}};
  scene.holes.push_back({{2, -1}, {3, -1}, {3, 1}, {2, 1}});
  return scene;
}

bool brute_closed_visible(const Scene& scene, const Point& a, const Point& b) {
  auto ring_clear = [&](const Ring& ring) {
    for (std::size_t i = 0; i < ring.size(); ++i) {
      if (closed_segments_intersect(a, b, ring[i], ring[(i + 1) % ring.size()])) {
        return false;
      }
    }
    return true;
  };
  if (!ring_clear(scene.outer)) return false;
  for (const Ring& hole : scene.holes) {
    if (!ring_clear(hole)) return false;
  }
  return true;
}

void test_known_areas_and_topology() {
  Scene open;
  open.outer = {{-10, -10}, {10, -10}, {10, 10}, {-10, 10}};
  VisibilityEngine open_engine(open);
  check(open_engine.valid(), "open square engine valid");
  VisibilityResult center = open_engine.visibility({0, 0});
  check(center.ok(), "open center result ok");
  check(center.polygon.size() == 4, "open square has four canonical vertices");
  check(nearly_equal(center.area, 400.0, 1e-13), "open square area 400");
  check(is_simple_ccw_polygon(center.polygon), "open square simple CCW");
  check(nearly_equal(center.area, polygon_area(center.polygon), 1e-14),
        "reported area matches shoelace");

  Scene scene = known_hole_scene();
  VisibilityEngine engine(scene);
  check(engine.valid(), "hole scene engine valid");
  VisibilityResult hole_center = engine.visibility({0, 0});
  check(hole_center.ok(), "hole center result ok");
  check(hole_center.polygon.size() == 8, "hole center has eight canonical vertices");
  check(nearly_equal(hole_center.area, 352.0, 1e-12), "hole center area 352");
  check(is_simple_ccw_polygon(hole_center.polygon), "hole center polygon simple");

  VisibilityResult edge_mid = engine.visibility({2, 0});
  check(edge_mid.ok(), "hole edge midpoint result ok");
  check(nearly_equal(edge_mid.area, 240.0, 1e-12), "hole edge midpoint area 240");
  check(is_simple_ccw_polygon(edge_mid.polygon), "hole edge polygon simple");

  VisibilityResult vertex = engine.visibility({2, 1});
  check(vertex.ok(), "hole vertex result ok");
  check(nearly_equal(vertex.area, 312.0, 1e-12), "hole vertex area 312");
  check(is_simple_ccw_polygon(vertex.polygon), "hole vertex polygon simple");

  VisibilityResult outside = engine.visibility({20, 0});
  check(outside.status == VisibilityStatus::OutsideOuterBoundary, "outside rejected");
  VisibilityResult inside = engine.visibility({2.5, 0});
  check(inside.status == VisibilityStatus::InsideHole, "hole interior rejected");
  VisibilityResult nonfinite = engine.visibility(
      {std::numeric_limits<double>::quiet_NaN(), 0.0});
  check(nonfinite.status == VisibilityStatus::NonFiniteCoordinate, "NaN rejected");
}

void test_invalid_scenes() {
  Scene self_intersecting;
  self_intersecting.outer = {{0, 0}, {10, 0}, {0, 10}, {8, 8}};
  VisibilityEngine engine(self_intersecting);
  check(!engine.valid(), "self-intersecting ring rejected");
  check(engine.error().find("self-intersecting") != std::string::npos,
        "self-intersection diagnostic is specific");

  Scene nonfinite_scene;
  nonfinite_scene.outer = {{0, 0}, {10, 0}, {10, 10},
                          {0, std::numeric_limits<double>::infinity()}};
  VisibilityEngine bad_engine(nonfinite_scene);
  check(!bad_engine.valid(), "non-finite scene rejected");

  std::string validation_error;
  check(!validate_scene(self_intersecting, &validation_error),
        "validate_scene reports invalid scene");
  check(!validation_error.empty(), "validation error string populated");
}

void test_pair_predicates() {
  Scene scene = known_hole_scene();
  VisibilityEngine engine(scene);
  check(engine.visible({-9, 0}, {-6, 0}, PairPolicy::ClosedBoundaryIntersectionBlocks),
        "free horizontal pair is visible");
  check(!engine.visible({0, 0}, {5, 0}, PairPolicy::ClosedBoundaryIntersectionBlocks),
        "pair through hole is blocked under closed boundary policy");
  check(!engine.visible({0, 0}, {2, 1}, PairPolicy::ClosedBoundaryIntersectionBlocks),
        "tangent vertex contact blocks under strict closed policy");
  check(engine.visible({0, 0}, {2, 1}, PairPolicy::InteriorPenetrationBlocks),
        "tangent vertex contact is allowed without interior penetration");
  check(engine.visible({2, 0}, {2, 1}, PairPolicy::InteriorPenetrationBlocks),
        "travel along hole boundary is allowed by interior-penetration policy");
  check(!engine.visible({2, 0}, {2, 1}, PairPolicy::ClosedBoundaryIntersectionBlocks),
        "boundary travel blocks under closed policy");

  std::mt19937_64 rng(987654321ULL);
  std::uniform_real_distribution<double> coordinate(-9.0, 9.0);
  std::vector<PairQuery> queries;
  for (int i = 0; i < 300; ++i) {
    Point a{coordinate(rng), coordinate(rng)};
    Point b{coordinate(rng), coordinate(rng)};
    queries.push_back({a, b});
    const bool engine_closed =
        engine.visible(a, b, PairPolicy::ClosedBoundaryIntersectionBlocks);
    const bool brute_closed = brute_closed_visible(scene, a, b);
    check(engine_closed == brute_closed,
          "random closed pair matches exhaustive edge predicate");
  }
  std::vector<std::uint8_t> batch = engine.batch_visible(queries);
  check(batch.size() == queries.size(), "batch output size");
  for (std::size_t i = 0; i < queries.size(); ++i) {
    check(batch[i] == engine.visible(queries[i].a, queries[i].b),
          "batch agrees with single query default policy");
  }
}

Scene random_scene(std::uint64_t seed) {
  std::mt19937_64 rng(seed);
  Scene scene;
  scene.outer = {{-20, -20}, {20, -20}, {20, 20}, {-20, 20}};
  const Point centers[4] = {{-10, -10}, {10, -10}, {-10, 10}, {10, 10}};
  const int hole_count = 1 + static_cast<int>(rng() % 4);
  for (int h = 0; h < hole_count; ++h) {
    const Point center = centers[h];
    const int vertices = 5 + static_cast<int>(rng() % 5);
    const double radius = 2.6 + 1.4 * std::uniform_real_distribution<double>(0, 1)(rng);
    Ring hole;
    for (int i = 0; i < vertices; ++i) {
      const double angle = 2.0 * 3.14159265358979323846 * i / vertices;
      const double radial = radius * (0.72 + 0.5 * std::uniform_real_distribution<double>(0, 1)(rng));
      hole.push_back({center.x + radial * std::cos(angle),
                      center.y + radial * std::sin(angle)});
    }
    scene.holes.push_back(std::move(hole));
  }
  return scene;
}

void test_differential_areas() {
  const Point viewpoints[5] = {{0, 0}, {0, 8}, {0, -8}, {8, 0}, {-8, 0}};
  for (std::uint64_t seed = 1; seed <= 24; ++seed) {
    Scene scene = random_scene(seed * 1009ULL);
    VisibilityEngine engine(scene);
    check(engine.valid(), "random differential scene valid");
    for (const Point& p : viewpoints) {
      VisibilityResult result = engine.visibility(p);
      check(result.ok(), "random differential viewpoint succeeds");
      if (!result.ok()) continue;
      check(is_simple_ccw_polygon(result.polygon), "differential polygon simple");
      const double reference = reference_visibility_area(scene, p);
      check(reference > 0.0, "reference area positive");
      check(nearly_equal(result.area, reference, 1e-11),
            "engine area matches independent angular oracle");
    }
  }
}

void test_collinear_and_narrow_gap() {
  Scene scene;
  scene.outer = {{-10, -10}, {10, -10}, {10, 10}, {-10, 10}};
  scene.holes.push_back({{3, 0}, {4, 1}, {5, 0}, {4, -1}});
  scene.holes.push_back({{7, 0}, {8, 0.8}, {9, 0}, {8, -0.8}});
  VisibilityEngine engine(scene);
  check(engine.valid(), "collinear scene valid");
  VisibilityResult result = engine.visibility({0, 0});
  check(result.ok(), "strict collinear vertex rays succeed");
  check(is_simple_ccw_polygon(result.polygon), "collinear polygon simple");
  const double reference = reference_visibility_area(scene, {0, 0});
  check(nearly_equal(result.area, reference, 1e-11), "collinear area matches oracle");

  Scene slit;
  slit.outer = {{-10, -10}, {10, -10}, {10, 10}, {-10, 10}};
  slit.holes.push_back({{5.0, -1.0}, {5.0 + 1e-6, -1.0},
                        {5.0 + 1e-6, 1.0}, {5.0, 1.0}});
  VisibilityEngine slit_engine(slit);
  check(slit_engine.valid(), "micron slit scene valid");
  VisibilityResult slit_result = slit_engine.visibility({0, 0});
  check(slit_result.ok(), "micron slit viewpoint succeeds");
  check(is_simple_ccw_polygon(slit_result.polygon), "micron slit polygon simple");
  check(slit_result.area > 0.0, "micron slit area positive");
}

}  // namespace

int main() {
  test_known_areas_and_topology();
  test_invalid_scenes();
  test_pair_predicates();
  test_differential_areas();
  test_collinear_and_narrow_gap();
  if (g_failures == 0) {
    std::printf("all gsb visibility tests passed\n");
    return 0;
  }
  std::printf("%d gsb visibility test failures\n", g_failures);
  return 1;
}
