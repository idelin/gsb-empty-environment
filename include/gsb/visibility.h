#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace gsb {

struct Point {
  double x = 0.0;
  double y = 0.0;
};

using Ring = std::vector<Point>;

// The outer ring is the first boundary.  Holes are the remaining rings.
// Ring winding is normalized internally; callers may supply either orientation.
struct Scene {
  Ring outer;
  std::vector<Ring> holes;
};

enum class VisibilityStatus : std::uint8_t {
  Ok = 0,
  InvalidScene,
  NonFiniteCoordinate,
  OutsideOuterBoundary,
  InsideHole,
  DegenerateVisibility
};

enum class PairPolicy : std::uint8_t {
  // A grazing contact with or travel along a closed boundary is allowed when
  // the segment never enters the interior of an obstacle/exterior region.
  InteriorPenetrationBlocks = 0,

  // The result must agree with a closed-segment/closed-boundary intersection
  // test: every endpoint, vertex, edge-touch and collinear overlap blocks.
  ClosedBoundaryIntersectionBlocks = 1
};

struct VisibilityOptions {
  // Default matches the task's strict closed-segment/no-penetration definition:
  // any endpoint, vertex touch, collinear overlap or crossing blocks visibility.
  PairPolicy pair_policy = PairPolicy::ClosedBoundaryIntersectionBlocks;

  // Remove collinear subdivision points and repeated closing points.  The
  // geometric boundary and area are unchanged to floating-point precision.
  bool simplify_collinear = true;

  // BVH leaf capacity.  Larger leaves reduce tree depth at the cost of more
  // candidate segment tests.
  std::size_t bvh_leaf_size = 4;
};

struct VisibilityResult {
  VisibilityStatus status = VisibilityStatus::InvalidScene;
  std::string error;

  // Counter-clockwise, closed polygon represented by its distinct vertices.
  // The last vertex is not repeated as the first one.
  std::vector<Point> polygon;
  double area = 0.0;

  bool ok() const noexcept { return status == VisibilityStatus::Ok; }
};

struct PairQuery {
  Point a;
  Point b;
};

class VisibilityEngine {
public:
  VisibilityEngine();
  explicit VisibilityEngine(Scene scene, VisibilityOptions options = {});
  ~VisibilityEngine();
  VisibilityEngine(VisibilityEngine&&) noexcept;
  VisibilityEngine& operator=(VisibilityEngine&&) noexcept;
  VisibilityEngine(const VisibilityEngine&) = delete;
  VisibilityEngine& operator=(const VisibilityEngine&) = delete;

  bool valid() const noexcept;
  const std::string& error() const noexcept;
  std::size_t edge_count() const noexcept;
  std::size_t vertex_count() const noexcept;
  std::size_t memory_bytes() const noexcept;

  // Returns an error result for invalid scenes/query points.  A legal point on
  // an outer/hole boundary is supported and produces the boundary-aware region.
  VisibilityResult visibility(const Point& viewpoint) const;

  // Single pair query using the engine's configured default policy.
  bool visible(const Point& a, const Point& b) const;
  bool visible(const Point& a, const Point& b, PairPolicy policy) const;

  // Batch overloads.  The output vector has one byte per query and is packed
  // as 0/1.  The batch path is the intended high-throughput entry point.
  std::vector<std::uint8_t> batch_visible(const std::vector<PairQuery>& queries) const;
  std::vector<std::uint8_t> batch_visible(const std::vector<PairQuery>& queries,
                                          PairPolicy policy) const;
  std::vector<std::uint8_t> batch_visible(
      const std::vector<Point>& a,
      const std::vector<Point>& b,
      PairPolicy policy = PairPolicy::InteriorPenetrationBlocks) const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Convenience validation entry point.  It performs finite-coordinate, ring
// size and simple-ring checks and reports the first structural problem.
bool validate_scene(const Scene& scene, std::string* error = nullptr);

// Shoelace area of a simple ring/polygon.  The returned value is positive for
// either orientation; callers needing signed area can use signed_area2.
double polygon_area(const std::vector<Point>& polygon);
double signed_area2(const std::vector<Point>& polygon);

}  // namespace gsb
