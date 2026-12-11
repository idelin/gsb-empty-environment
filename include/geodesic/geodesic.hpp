#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace geodesic {

struct Vec3 {
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
};

struct Triangle {
  std::uint32_t a = 0;
  std::uint32_t b = 0;
  std::uint32_t c = 0;
};

enum class Status : std::uint8_t {
  ok = 0,
  invalid_argument,
  invalid_vertex_index,
  invalid_face_index,
  non_manifold_edge,
  non_orientable,
  degenerate_triangle,
  invalid_source,
  invalid_query,
  resource_limit,
  numeric_failure,
  unreachable
};

const char* statusMessage(Status status);

struct PointOnSurface {
  std::uint32_t face = std::numeric_limits<std::uint32_t>::max();
  std::uint32_t vertex = std::numeric_limits<std::uint32_t>::max();
  double b0 = 0.0;
  double b1 = 0.0;
  double b2 = 0.0;

  static PointOnSurface fromVertex(std::uint32_t vertex);
  static PointOnSurface fromBarycentric(std::uint32_t face,
                                        double b0,
                                        double b1,
                                        double b2);
};

struct Source {
  PointOnSurface point;
  std::uint32_t id = 0;
};

struct GeodesicOptions {
  // A triangle is rejected only when its double-precision area is numerically
  // zero. The default therefore accepts very thin, valid triangles.
  double degenerateAreaEpsilon = 0.0;

  // Windows are merged when their distance functions differ by at most this
  // relative amount. This affects only redundant work, not the reported answer.
  double envelopeTolerance = 1.0e-14;

  // A safety valve for hostile inputs. Reaching it returns resource_limit
  // instead of silently degrading accuracy.
  std::size_t maxWindows = 3'000'000;

  // Distances closer than this relative amount are considered ties.
  double vertexTolerance = 1.0e-14;

  // Seed geodesics that pass through reflex vertices. Interior vertices with
  // angle > 2*pi and boundary vertices with angle > pi are reflex.
  bool handleSaddleVertices = true;
};

struct DistanceResult {
  Status status = Status::ok;
  std::string message;
  std::vector<double> distances;
  std::vector<std::uint8_t> reachable;
  std::vector<std::int32_t> nearestSource;
  std::vector<std::int32_t> component;
};

struct PathResult {
  Status status = Status::ok;
  std::string message;
  double length = std::numeric_limits<double>::infinity();
  // Continuous surface polyline. Consecutive points are joined by a segment
  // that lies in the triangle given by segmentTriangles[i].
  std::vector<Vec3> points;
  std::vector<std::uint32_t> segmentTriangles;
};

class SurfaceGeodesic {
 public:
  SurfaceGeodesic(std::vector<Vec3> vertices,
                  std::vector<Triangle> triangles,
                  GeodesicOptions options = {});
  ~SurfaceGeodesic();

  SurfaceGeodesic(SurfaceGeodesic&&) noexcept;
  SurfaceGeodesic& operator=(SurfaceGeodesic&&) noexcept;
  SurfaceGeodesic(const SurfaceGeodesic&) = delete;
  SurfaceGeodesic& operator=(const SurfaceGeodesic&) = delete;

  Status status() const noexcept;
  const std::string& message() const noexcept;
  std::size_t vertexCount() const noexcept;
  std::size_t triangleCount() const noexcept;

  DistanceResult computeDistances(const std::vector<Source>& sources) const;
  DistanceResult computeDistancesFromVertices(
      const std::vector<std::uint32_t>& sourceVertices) const;

  PathResult shortestPath(const PointOnSurface& from,
                          const PointOnSurface& to) const;

  std::vector<PathResult> shortestPaths(
      const std::vector<std::pair<PointOnSurface, PointOnSurface>>& queries)
      const;

  Vec3 pointPosition(const PointOnSurface& point) const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace geodesic
