#include "geodesic/geodesic.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* what) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

void checkNear(double actual, double expected, double relative,
               const char* what) {
  const double tol = relative * std::max({1.0, std::abs(actual),
                                          std::abs(expected)});
  if (!(std::abs(actual - expected) <= tol)) {
    std::fprintf(stderr, "FAIL: %s: got %.17g expected %.17g (tol %.3g)\n",
                 what, actual, expected, tol);
    ++failures;
  }
}

void checkStatus(geodesic::Status actual, geodesic::Status expected,
                 const char* what) {
  if (actual != expected) {
    std::fprintf(stderr, "FAIL: %s: got %s expected %s\n", what,
                 geodesic::statusMessage(actual),
                 geodesic::statusMessage(expected));
    ++failures;
  }
}

std::vector<geodesic::Vec3> square(double ox = 0.0, double oy = 0.0,
                                   double oz = 0.0) {
  return {{ox, oy, oz},
          {ox + 1.0, oy, oz},
          {ox + 1.0, oy + 1.0, oz},
          {ox, oy + 1.0, oz}};
}

std::vector<geodesic::Triangle> squareTriangles() {
  return {{0, 1, 2}, {0, 2, 3}};
}

void testPlane() {
  geodesic::SurfaceGeodesic geo(square(), squareTriangles());
  checkStatus(geo.status(), geodesic::Status::ok, "plane mesh status");
  auto d = geo.computeDistancesFromVertices({0});
  checkStatus(d.status, geodesic::Status::ok, "plane distances status");
  checkNear(d.distances[0], 0.0, 1e-15, "plane d0");
  checkNear(d.distances[1], 1.0, 1e-13, "plane d1");
  checkNear(d.distances[2], std::sqrt(2.0), 1e-13, "plane d2");
  checkNear(d.distances[3], 1.0, 1e-13, "plane d3");
  check(d.reachable[2] != 0, "plane reachable");

  auto p = geo.shortestPath(geodesic::PointOnSurface::fromVertex(0),
                            geodesic::PointOnSurface::fromVertex(2));
  checkStatus(p.status, geodesic::Status::ok, "plane path status");
  checkNear(p.length, std::sqrt(2.0), 1e-12, "plane path length");
  check(p.points.size() >= 2, "plane path points");
}

void testFarTranslation() {
  geodesic::SurfaceGeodesic geo(square(1.0e7, -2.0e7, 3.0e7),
                                squareTriangles());
  checkStatus(geo.status(), geodesic::Status::ok, "translated mesh status");
  auto d = geo.computeDistancesFromVertices({0});
  checkStatus(d.status, geodesic::Status::ok, "translated distances status");
  checkNear(d.distances[2], std::sqrt(2.0), 1e-12, "translated d2");
  auto p = geo.shortestPath(geodesic::PointOnSurface::fromVertex(0),
                            geodesic::PointOnSurface::fromVertex(2));
  checkStatus(p.status, geodesic::Status::ok, "translated path status");
  checkNear(p.length, std::sqrt(2.0), 1e-12, "translated path length");
}

void testBarycentricPath() {
  geodesic::SurfaceGeodesic geo(square(), squareTriangles());
  auto a = geodesic::PointOnSurface::fromVertex(0);
  auto b =
      geodesic::PointOnSurface::fromBarycentric(0, 0.0, 0.25, 0.75);
  auto p = geo.shortestPath(a, b);
  checkStatus(p.status, geodesic::Status::ok, "bary path status");
  checkNear(p.length, std::hypot(1.0, 0.75), 1e-12, "bary path length");
  auto q = geo.pointPosition(b);
  checkNear(q.x, 1.0, 1e-15, "bary point x");
  checkNear(q.y, 0.75, 1e-15, "bary point y");

  auto c = geodesic::PointOnSurface::fromBarycentric(0, 0.2, 0.3, 0.5);
  auto e = geodesic::PointOnSurface::fromBarycentric(1, 0.1, 0.2, 0.7);
  auto cp = geo.pointPosition(c);
  auto ep = geo.pointPosition(e);
  auto cross = geo.shortestPath(c, e);
  checkStatus(cross.status, geodesic::Status::ok, "cross bary path status");
  checkNear(cross.length, std::hypot(ep.x - cp.x, ep.y - cp.y), 2e-12,
            "cross bary path length");
}

void testCube() {
  std::vector<geodesic::Vec3> v = {
      {0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0},
      {0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}};
  std::vector<geodesic::Triangle> t = {
      {0, 2, 1}, {0, 3, 2},  // bottom
      {4, 5, 6}, {4, 6, 7},  // top
      {0, 1, 5}, {0, 5, 4},  // front
      {1, 2, 6}, {1, 6, 5},  // right
      {2, 3, 7}, {2, 7, 6},  // back
      {3, 0, 4}, {3, 4, 7}}; // left
  geodesic::SurfaceGeodesic geo(v, t);
  checkStatus(geo.status(), geodesic::Status::ok, "cube mesh status");
  auto d = geo.computeDistancesFromVertices({0});
  checkStatus(d.status, geodesic::Status::ok, "cube distances status");
  checkNear(d.distances[6], std::sqrt(5.0), 2e-12, "cube opposite");
  checkNear(d.distances[1], 1.0, 1e-12, "cube edge");
  checkNear(d.distances[5], std::sqrt(2.0), 1e-12, "cube face diagonal");
  auto p = geo.shortestPath(geodesic::PointOnSurface::fromVertex(0),
                            geodesic::PointOnSurface::fromVertex(6));
  checkStatus(p.status, geodesic::Status::ok, "cube path status");
  checkNear(p.length, std::sqrt(5.0), 2e-12, "cube path length");
  check(p.segmentTriangles.size() + 1 == p.points.size(),
        "cube path topology");
}

void testCylinder() {
  constexpr int rings = 10;
  constexpr int segments = 40;
  constexpr double radius = 2.0;
  constexpr double height = 5.0;
  std::vector<geodesic::Vec3> v;
  for (int r = 0; r <= rings; ++r) {
    for (int s = 0; s < segments; ++s) {
      const double theta =
          2.0 * 3.14159265358979323846 * s / segments;
      v.push_back({radius * std::cos(theta), radius * std::sin(theta),
                   height * r / rings});
    }
  }
  std::vector<geodesic::Triangle> t;
  for (int r = 0; r < rings; ++r) {
    for (int s = 0; s < segments; ++s) {
      const int s1 = (s + 1) % segments;
      const auto a = static_cast<std::uint32_t>(r * segments + s);
      const auto b = static_cast<std::uint32_t>(r * segments + s1);
      const auto c = static_cast<std::uint32_t>((r + 1) * segments + s);
      const auto d = static_cast<std::uint32_t>((r + 1) * segments + s1);
      t.push_back({a, b, d});
      t.push_back({a, d, c});
    }
  }
  geodesic::SurfaceGeodesic geo(v, t);
  checkStatus(geo.status(), geodesic::Status::ok, "cylinder status");
  auto d = geo.computeDistancesFromVertices({0});
  checkStatus(d.status, geodesic::Status::ok, "cylinder distances status");
  const int r = 7;
  const int s = 5;
  const int target = r * segments + s;
  const double sideWidth =
      2.0 * radius * std::sin(3.14159265358979323846 / segments);
  const double expected = std::hypot(sideWidth * s, height * r / rings);
  checkNear(d.distances[target], expected, 2e-12, "prism distance");
  auto p = geo.shortestPath(geodesic::PointOnSurface::fromVertex(0),
                            geodesic::PointOnSurface::fromVertex(target));
  if (p.status != geodesic::Status::ok) {
    std::fprintf(stderr, "cylinder path message: %s\n", p.message.c_str());
  }
  checkStatus(p.status, geodesic::Status::ok, "cylinder path status");
  checkNear(p.length, expected, 2e-12, "prism path length");
}

void testSaddleVertex() {
  std::vector<geodesic::Vec3> v = {
      {0, 0, 0}, {1, 0, 1}, {0, 1, -1}, {-1, 0, 1}, {0, -1, -1}};
  std::vector<geodesic::Triangle> t = {
      {0, 1, 2}, {0, 2, 3}, {0, 3, 4}, {0, 4, 1}};
  geodesic::SurfaceGeodesic geo(v, t);
  checkStatus(geo.status(), geodesic::Status::ok, "saddle mesh status");
  const double expected = 2.0 * std::sqrt(2.0);
  auto d = geo.computeDistancesFromVertices({1});
  checkStatus(d.status, geodesic::Status::ok, "saddle distances status");
  checkNear(d.distances[3], expected, 5e-12, "saddle distance via vertex");
  auto p = geo.shortestPath(geodesic::PointOnSurface::fromVertex(1),
                            geodesic::PointOnSurface::fromVertex(3));
  checkStatus(p.status, geodesic::Status::ok, "saddle path status");
  checkNear(p.length, expected, 5e-12, "saddle path length");
  bool visitsCenter = false;
  for (const auto& q : p.points) {
    if (std::hypot(q.x, q.y, q.z) < 1e-10) visitsCenter = true;
  }
  check(visitsCenter, "saddle path passes through reflex vertex");
}

void testRegularPolyhedra() {
  {
    const double s3 = std::sqrt(3.0);
    const double h = std::sqrt(2.0 / 3.0);
    std::vector<geodesic::Vec3> v = {
        {0, 0, 0}, {1, 0, 0}, {0.5, s3 / 2.0, 0}, {0.5, s3 / 6.0, h}};
    std::vector<geodesic::Triangle> t = {
        {0, 2, 1}, {0, 1, 3}, {1, 2, 3}, {2, 0, 3}};
    geodesic::SurfaceGeodesic geo(v, t);
    checkStatus(geo.status(), geodesic::Status::ok, "tetra status");
    auto d = geo.computeDistancesFromVertices({0});
    checkStatus(d.status, geodesic::Status::ok, "tetra distances status");
    checkNear(d.distances[1], 1.0, 2e-13, "tetra d1");
    checkNear(d.distances[2], 1.0, 2e-13, "tetra d2");
    checkNear(d.distances[3], 1.0, 2e-13, "tetra d3");
  }
  {
    std::vector<geodesic::Vec3> v = {{-1, 0, 0}, {1, 0, 0}, {0, -1, 0},
                                     {0, 1, 0},  {0, 0, -1}, {0, 0, 1}};
    std::vector<geodesic::Triangle> t = {
        {0, 2, 5}, {2, 1, 5}, {1, 3, 5}, {3, 0, 5},
        {2, 0, 4}, {1, 2, 4}, {3, 1, 4}, {0, 3, 4}};
    geodesic::SurfaceGeodesic geo(v, t);
    checkStatus(geo.status(), geodesic::Status::ok, "octa status");
    auto d = geo.computeDistancesFromVertices({0});
    checkStatus(d.status, geodesic::Status::ok, "octa distances status");
    checkNear(d.distances[1], std::sqrt(6.0), 2e-12, "octa opposite");
    checkNear(d.distances[2], std::sqrt(2.0), 2e-12, "octa adjacent");
    auto p = geo.shortestPath(geodesic::PointOnSurface::fromVertex(0),
                              geodesic::PointOnSurface::fromVertex(1));
    checkStatus(p.status, geodesic::Status::ok, "octa path status");
    checkNear(p.length, std::sqrt(6.0), 2e-12, "octa path length");
  }
}

void testSlenderTriangles() {
  {
    std::vector<geodesic::Vec3> v = {
        {0, 0, 0}, {1, 0, 0}, {0.5, 1.0e-9, 0}};
    std::vector<geodesic::Triangle> t = {{0, 1, 2}};
    geodesic::SurfaceGeodesic geo(v, t);
    checkStatus(geo.status(), geodesic::Status::ok, "slender status");
    auto d = geo.computeDistancesFromVertices({0});
    checkStatus(d.status, geodesic::Status::ok, "slender distances status");
    checkNear(d.distances[1], 1.0, 1e-14, "slender long edge");
    checkNear(d.distances[2], 0.5, 1e-14, "slender short distance");
  }
  {
    constexpr int n = 80;
    constexpr double h = 1.0e-10;
    std::vector<geodesic::Vec3> v;
    for (int i = 0; i <= n; ++i) {
      v.push_back({static_cast<double>(i), 0, 0});
      v.push_back({static_cast<double>(i) + 0.5, h, 0});
    }
    std::vector<geodesic::Triangle> t;
    for (int i = 0; i < n; ++i) {
      const auto a = static_cast<std::uint32_t>(2 * i);
      const auto b = a + 1;
      const auto c = a + 2;
      const auto d = a + 3;
      t.push_back({a, b, c});
      t.push_back({b, d, c});
    }
    geodesic::SurfaceGeodesic geo(v, t);
    checkStatus(geo.status(), geodesic::Status::ok, "slender strip status");
    auto d = geo.computeDistancesFromVertices({0});
    checkStatus(d.status, geodesic::Status::ok,
                "slender strip distances status");
    checkNear(d.distances[2 * n], static_cast<double>(n), 2e-12,
              "slender strip length");
    checkNear(d.distances[2 * n + 1], std::hypot(n + 0.5, h), 2e-12,
              "slender strip tip");
    auto p = geo.shortestPath(geodesic::PointOnSurface::fromVertex(0),
                              geodesic::PointOnSurface::fromVertex(2 * n));
    checkStatus(p.status, geodesic::Status::ok, "slender strip path status");
    checkNear(p.length, static_cast<double>(n), 2e-12,
              "slender strip path length");
  }
}

void testJitteredPlane() {
  constexpr int n = 14;
  std::vector<double> xs(n + 1);
  std::vector<double> ys(n + 1);
  for (int i = 0; i <= n; ++i) {
    xs[i] = i + 0.17 * std::sin(0.7 * i);
    ys[i] = i + 0.13 * std::cos(0.9 * i);
  }
  std::vector<geodesic::Vec3> v;
  for (int j = 0; j <= n; ++j) {
    for (int i = 0; i <= n; ++i) {
      const double x = xs[i];
      const double y = ys[j];
      v.push_back({x, y, 0.0});
    }
  }
  std::vector<geodesic::Triangle> t;
  for (int j = 0; j < n; ++j) {
    for (int i = 0; i < n; ++i) {
      const auto a = static_cast<std::uint32_t>(j * (n + 1) + i);
      const auto b = a + 1;
      const auto c = a + static_cast<std::uint32_t>(n + 1);
      const auto d = c + 1;
      if ((i + j) % 2 == 0) {
        t.push_back({a, b, d});
        t.push_back({a, d, c});
      } else {
        t.push_back({a, b, c});
        t.push_back({b, d, c});
      }
    }
  }
  geodesic::SurfaceGeodesic geo(v, t);
  checkStatus(geo.status(), geodesic::Status::ok, "jittered plane status");
  auto d = geo.computeDistancesFromVertices({0});
  checkStatus(d.status, geodesic::Status::ok,
              "jittered plane distances status");
  for (std::size_t i = 1; i < v.size(); ++i) {
    const double expected =
        std::hypot(v[i].x - v[0].x, v[i].y - v[0].y);
    checkNear(d.distances[i], expected, 2e-12, "jittered plane distance");
    if (i % 37 == 0) {
      auto p = geo.shortestPath(
          geodesic::PointOnSurface::fromVertex(0),
          geodesic::PointOnSurface::fromVertex(
              static_cast<std::uint32_t>(i)));
      checkStatus(p.status, geodesic::Status::ok,
                  "jittered plane path status");
      checkNear(p.length, expected, 2e-11, "jittered plane path length");
    }
  }
}

void testWavySurfacePathConsistency() {
  constexpr int n = 22;
  std::vector<geodesic::Vec3> v;
  for (int j = 0; j <= n; ++j) {
    for (int i = 0; i <= n; ++i) {
      const double u = static_cast<double>(i) / n;
      const double w = static_cast<double>(j) / n;
      v.push_back({u, w, 0.08 * std::sin(5.0 * u) * std::cos(4.0 * w)});
    }
  }
  std::vector<geodesic::Triangle> t;
  for (int j = 0; j < n; ++j) {
    for (int i = 0; i < n; ++i) {
      const auto a = static_cast<std::uint32_t>(j * (n + 1) + i);
      const auto b = a + 1;
      const auto c = a + static_cast<std::uint32_t>(n + 1);
      const auto d = c + 1;
      t.push_back({a, b, d});
      t.push_back({a, d, c});
    }
  }
  geodesic::SurfaceGeodesic geo(v, t);
  checkStatus(geo.status(), geodesic::Status::ok, "wavy status");
  const int target = n * (n + 1) + n;
  auto d = geo.computeDistancesFromVertices({0});
  checkStatus(d.status, geodesic::Status::ok, "wavy distances status");
  auto p = geo.shortestPath(
      geodesic::PointOnSurface::fromVertex(0),
      geodesic::PointOnSurface::fromVertex(
          static_cast<std::uint32_t>(target)));
  checkStatus(p.status, geodesic::Status::ok, "wavy path status");
  checkNear(p.length, d.distances[target], 2e-11, "wavy path consistency");
  check(p.segmentTriangles.size() + 1 == p.points.size(),
        "wavy path topology");
}

void testBoundaryHole() {
  constexpr int n = 4;
  std::vector<geodesic::Vec3> v;
  for (int j = 0; j <= n; ++j) {
    for (int i = 0; i <= n; ++i) {
      v.push_back({static_cast<double>(i), static_cast<double>(j), 0.0});
    }
  }
  std::vector<geodesic::Triangle> t;
  for (int j = 0; j < n; ++j) {
    for (int i = 0; i < n; ++i) {
      if (i >= 1 && i < 3 && j >= 1 && j < 3) continue;
      const auto a = static_cast<std::uint32_t>(j * (n + 1) + i);
      const auto b = a + 1;
      const auto c = a + static_cast<std::uint32_t>(n + 1);
      const auto d = c + 1;
      t.push_back({a, b, d});
      t.push_back({a, d, c});
    }
  }
  geodesic::SurfaceGeodesic geo(v, t);
  checkStatus(geo.status(), geodesic::Status::ok, "hole status");
  const int target = n * (n + 1) + n;
  auto d = geo.computeDistancesFromVertices({0});
  checkStatus(d.status, geodesic::Status::ok, "hole distances status");
  check(std::isfinite(d.distances[target]), "hole target reachable");
  auto p = geo.shortestPath(
      geodesic::PointOnSurface::fromVertex(0),
      geodesic::PointOnSurface::fromVertex(
          static_cast<std::uint32_t>(target)));
  checkStatus(p.status, geodesic::Status::ok, "hole path status");
  checkNear(p.length, d.distances[target], 2e-11, "hole path consistency");
}

void testDisconnectedAndErrors() {
  {
    std::vector<geodesic::Vec3> v = square();
    std::vector<geodesic::Triangle> t = squareTriangles();
    v.push_back({3, 0, 0});
    v.push_back({4, 0, 0});
    v.push_back({3, 1, 0});
    t.push_back({4, 5, 6});
    geodesic::SurfaceGeodesic geo(v, t);
    checkStatus(geo.status(), geodesic::Status::ok, "disconnected mesh status");
    auto d = geo.computeDistancesFromVertices({0});
    check(d.reachable[1] != 0, "disconnected reachable source component");
    check(d.reachable[4] == 0, "disconnected unreachable component");
    check(!std::isfinite(d.distances[4]), "disconnected distance inf");
    auto p = geo.shortestPath(geodesic::PointOnSurface::fromVertex(0),
                              geodesic::PointOnSurface::fromVertex(4));
    checkStatus(p.status, geodesic::Status::unreachable,
                "disconnected path status");
  }
  {
    std::vector<geodesic::Vec3> v = {{0, 0, 0}, {1, 0, 0}, {2, 0, 0}};
    std::vector<geodesic::Triangle> t = {{0, 1, 2}};
    geodesic::SurfaceGeodesic geo(v, t);
    checkStatus(geo.status(), geodesic::Status::degenerate_triangle,
                "degenerate mesh status");
  }
  {
    std::vector<geodesic::Vec3> v = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0},
                                     {0, -1, 0}, {0, 0, 1}};
    std::vector<geodesic::Triangle> t = {
        {0, 1, 2}, {1, 0, 3}, {0, 1, 4}};
    geodesic::SurfaceGeodesic geo(v, t);
    checkStatus(geo.status(), geodesic::Status::non_manifold_edge,
                "nonmanifold mesh status");
  }
  {
    std::vector<geodesic::Vec3> v = {
        {0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {-1, 0, 0}, {-1, -1, 0}};
    std::vector<geodesic::Triangle> t = {{0, 1, 2}, {0, 3, 4}};
    geodesic::SurfaceGeodesic geo(v, t);
    checkStatus(geo.status(), geodesic::Status::non_manifold_edge,
                "bowtie vertex status");
  }
}

void testEdgeAndFaceSources() {
  geodesic::SurfaceGeodesic geo(square(), squareTriangles());
  geodesic::Source s;
  s.point = geodesic::PointOnSurface::fromBarycentric(0, 0.5, 0.5, 0.0);
  auto d = geo.computeDistances({s});
  checkStatus(d.status, geodesic::Status::ok, "edge source status");
  checkNear(d.distances[0], 0.5, 1e-13, "edge source d0");
  checkNear(d.distances[1], 0.5, 1e-13, "edge source d1");
  checkNear(d.distances[2], std::hypot(0.5, 1.0), 1e-13, "edge source d2");

  std::vector<geodesic::Source> multiple(2);
  multiple[0].point = geodesic::PointOnSurface::fromVertex(0);
  multiple[0].id = 10;
  multiple[1].point = geodesic::PointOnSurface::fromVertex(2);
  multiple[1].id = 20;
  auto md = geo.computeDistances(multiple);
  checkStatus(md.status, geodesic::Status::ok, "multi-source status");
  checkNear(md.distances[1], 1.0, 1e-13, "multi-source d1");
  checkNear(md.distances[3], 1.0, 1e-13, "multi-source d3");
  check(md.nearestSource[0] == 10 || md.nearestSource[0] == 20,
        "multi-source nearest id");
}

}  // namespace

int main() {
  testPlane();
  testFarTranslation();
  testBarycentricPath();
  testCube();
  testCylinder();
  testSaddleVertex();
  testRegularPolyhedra();
  testSlenderTriangles();
  testJitteredPlane();
  testWavySurfacePathConsistency();
  testBoundaryHole();
  testDisconnectedAndErrors();
  testEdgeAndFaceSources();
  if (failures != 0) {
    std::fprintf(stderr, "%d test(s) failed\n", failures);
    return EXIT_FAILURE;
  }
  std::puts("all geodesic tests passed");
  return EXIT_SUCCESS;
}
