#include "geodesic/geodesic.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <sys/resource.h>
#include <vector>

int main(int argc, char** argv) {
  const int n = argc > 1 ? std::atoi(argv[1]) : 250;
  const bool wavy = std::getenv("WAVY") != nullptr;
  std::vector<geodesic::Vec3> vertices;
  vertices.reserve(static_cast<std::size_t>(n + 1) * (n + 1));
  for (int y = 0; y <= n; ++y) {
    for (int x = 0; x <= n; ++x) {
      const double u = static_cast<double>(x) / n;
      const double v = static_cast<double>(y) / n;
      vertices.push_back(
          {u, v, wavy ? 0.12 * std::sin(6.0 * u) * std::cos(5.0 * v) : 0.0});
    }
  }
  std::vector<geodesic::Triangle> triangles;
  triangles.reserve(static_cast<std::size_t>(n) * n * 2);
  for (int y = 0; y < n; ++y) {
    for (int x = 0; x < n; ++x) {
      const auto a = static_cast<std::uint32_t>(y * (n + 1) + x);
      const auto b = a + 1;
      const auto c = a + static_cast<std::uint32_t>(n + 1);
      const auto d = c + 1;
      triangles.push_back({a, b, d});
      triangles.push_back({a, d, c});
    }
  }

  const auto t0 = std::chrono::steady_clock::now();
  geodesic::GeodesicOptions opts;
  if (const char* maxw = std::getenv("MAXW")) {
    opts.maxWindows = static_cast<std::size_t>(std::strtoull(maxw, nullptr, 10));
  }
  if (std::getenv("NO_SADDLE")) opts.handleSaddleVertices = false;
  geodesic::SurfaceGeodesic geo(vertices, triangles, opts);
  const auto t1 = std::chrono::steady_clock::now();
  if (geo.status() != geodesic::Status::ok) {
    std::fprintf(stderr, "mesh error: %s\n", geo.message().c_str());
    return 1;
  }
  const bool doPath = argc > 2 && std::string(argv[2]) == "path";
  if (doPath) {
    const int target = n * (n + 1) + n;
    auto path = geo.shortestPath(
        geodesic::PointOnSurface::fromVertex(0),
        geodesic::PointOnSurface::fromVertex(
            static_cast<std::uint32_t>(target)));
    const auto t2 = std::chrono::steady_clock::now();
    if (path.status != geodesic::Status::ok) {
      std::fprintf(stderr, "path error: %s\n", path.message.c_str());
      return 1;
    }
    std::printf("faces=%zu vertices=%zu build=%.3fs path=%.3fs len=%.17g\n",
                triangles.size(), vertices.size(),
                std::chrono::duration<double>(t1 - t0).count(),
                std::chrono::duration<double>(t2 - t1).count(), path.length);
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    std::printf("maxrss=%.1f MiB\n",
                static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0));
    return 0;
  }
  auto result = geo.computeDistancesFromVertices({0});
  const auto t2 = std::chrono::steady_clock::now();
  if (result.status != geodesic::Status::ok) {
    std::fprintf(stderr, "solve error: %s\n", result.message.c_str());
    return 1;
  }
  const int target = n * (n + 1) + n;
  const double expected = std::sqrt(2.0);
  const double actual = result.distances[target];
  std::printf(
      "faces=%zu vertices=%zu build=%.3fs solve=%.3fs d=%.17g err=%.3g\n",
      triangles.size(), vertices.size(),
      std::chrono::duration<double>(t1 - t0).count(),
      std::chrono::duration<double>(t2 - t1).count(), actual,
      std::abs(actual - expected));
  rusage usage{};
  getrusage(RUSAGE_SELF, &usage);
  std::printf("maxrss=%.1f MiB\n",
              static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0));
  return std::abs(actual - expected) < 1e-11 ? 0 : 1;
}
