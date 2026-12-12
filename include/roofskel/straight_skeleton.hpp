#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace roofskel {

struct Point {
  double x = 0.0;
  double y = 0.0;
};

using Vec2 = Point;

inline bool operator==(const Point& a, const Point& b) noexcept {
  return a.x == b.x && a.y == b.y;
}

inline bool operator!=(const Point& a, const Point& b) noexcept {
  return !(a == b);
}

struct Polygon {
  std::vector<Point> outer;
  std::vector<std::vector<Point>> holes;
};

using PolygonWithHoles = Polygon;

enum class ErrorCode : std::uint8_t {
  none = 0,
  non_finite_coordinate,
  too_few_vertices,
  degenerate_edge,
  degenerate_polygon,
  self_intersection,
  overlapping_contours,
  invalid_hole_nesting,
  negative_offset,
  non_finite_offset,
  numeric_failure,
  event_limit,
  allocation_failure
};

const char* error_message(ErrorCode code) noexcept;

struct Status {
  ErrorCode code = ErrorCode::none;
  std::string message;

  [[nodiscard]] bool ok() const noexcept { return code == ErrorCode::none; }
  explicit operator bool() const noexcept { return ok(); }
};

struct SkeletonNode {
  std::size_t id = 0;
  Point point;
  double time = 0.0;
};

struct SkeletonEdge {
  std::size_t from = 0;
  std::size_t to = 0;
  int face_left = -1;
  int face_right = -1;
  double birth_time = 0.0;
  double death_time = 0.0;
};

struct OffsetRing {
  std::vector<Point> vertices;
  double signed_area = 0.0;
  bool is_hole = false;
};

struct OffsetPolygon {
  double distance = 0.0;
  std::vector<OffsetRing> rings;
  double area = 0.0;
};

struct Skeleton {
  std::vector<SkeletonNode> nodes;
  std::vector<SkeletonEdge> edges;
  std::vector<OffsetPolygon> offsets;
  double collapse_time = 0.0;
  bool complete = false;
};

struct Options {
  bool validate_input = true;
  bool validate_output = false;
  double tolerance = 0.0;
  std::size_t max_events = 1000000;
};

struct BuildResult {
  Status status;
  Skeleton skeleton;

  [[nodiscard]] bool ok() const noexcept { return status.ok(); }
  explicit operator bool() const noexcept { return ok(); }
};

using Result = BuildResult;
using StraightSkeleton = Skeleton;

// Builds the complete straight-skeleton graph and snapshots the inward offset
// region at every requested non-negative distance.  Coordinates are treated as
// doubles on input/output; all predicates and constructions use extended
// precision internally.
BuildResult build(const Polygon& polygon,
                  const std::vector<double>& offset_distances = {},
                  const Options& options = {});

BuildResult build_straight_skeleton(
    const Polygon& polygon,
    const std::vector<double>& offset_distances = {},
    const Options& options = {});

BuildResult compute(const Polygon& polygon,
                    const std::vector<double>& offset_distances = {},
                    const Options& options = {});

// Convenience wrapper when only offset rings are needed.
BuildResult offset_polygon(const Polygon& polygon,
                           const std::vector<double>& offset_distances,
                           const Options& options = {});

// Signed area of a ring.  Positive is counter-clockwise.
double signed_area(const std::vector<Point>& ring) noexcept;

}  // namespace roofskel
