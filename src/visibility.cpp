#include "gsb/visibility.h"

#include "index.hpp"

#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <numeric>
#include <string>
#include <vector>

namespace gsb {

using detail::BvhIndex;
using detail::Edge;
using detail::RayHit;
using detail::SegmentRelation;
using detail::operator+;
using detail::operator-;
using detail::operator*;
using detail::closed_segments_intersect;
using detail::cross;
using detail::dot;
using detail::finite_point;
using detail::length;
using detail::length_squared;
using detail::orient_sign;
using detail::point_on_segment;
using detail::segment_relation;

namespace {

constexpr double kPi = 3.14159265358979323846264338327950288;

struct Gap {
  int edge = -1;
  Point start{};
  Point end{};
  bool blocked = false;
};

struct RayGroup {
  Point direction{};
  uint32_t representative = 0;
  uint32_t order_begin = 0;
  uint32_t order_count = 1;
};

double ring_signed_area2(const Ring& ring) {
  double sum = 0.0;
  const std::size_t n = ring.size();
  for (std::size_t i = 0; i < n; ++i) {
    const Point& a = ring[i];
    const Point& b = ring[(i + 1) % n];
    sum += a.x * b.y - a.y * b.x;
  }
  return sum;
}

Ring normalize_ring(const Ring& input, bool is_outer, std::string& error) {
  Ring ring;
  ring.reserve(input.size() + 1);
  for (const Point& p : input) {
    if (!finite_point(p)) {
      error = "ring contains a non-finite coordinate";
      return {};
    }
    if (ring.empty() || !(p.x == ring.back().x && p.y == ring.back().y)) {
      ring.push_back(p);
    }
  }
  if (ring.size() > 1 && ring.front().x == ring.back().x &&
      ring.front().y == ring.back().y) {
    ring.pop_back();
  }
  if (ring.size() < 3) {
    error = is_outer ? "outer boundary ring must contain at least three points"
                     : "hole ring must contain at least three points";
    return {};
  }
  const double area2 = ring_signed_area2(ring);
  if (area2 == 0.0) {
    error = "boundary ring has zero signed area";
    return {};
  }
  const bool is_ccw = area2 > 0.0;
  if (is_ccw != is_outer) std::reverse(ring.begin(), ring.end());
  return ring;
}

uint32_t angular_key(double x, double y) {
  const double ax = std::fabs(x);
  const double ay = std::fabs(y);
  const double denominator = ax + ay;
  double ratio = 0.0;
  uint32_t quadrant = 0;
  if (y >= 0.0) {
    if (x >= 0.0) {
      quadrant = 0;
      ratio = denominator == 0.0 ? 0.0 : ay / denominator;
    } else {
      quadrant = 1;
      ratio = denominator == 0.0 ? 0.0 : ax / denominator;
    }
  } else if (x < 0.0) {
    quadrant = 2;
    ratio = ay / denominator;
  } else {
    quadrant = 3;
    ratio = ax / denominator;
  }
  uint32_t fraction = static_cast<uint32_t>(ratio * 1073741824.0);
  if (fraction >= (1u << 30)) fraction = (1u << 30) - 1;
  return (quadrant << 30) | fraction;
}

void radix_sort_positions(const std::vector<uint32_t>& keys,
                          std::vector<uint32_t>& order,
                          std::vector<uint32_t>& temporary) {
  for (int shift = 0; shift < 32; shift += 8) {
    uint32_t counts[256]{};
    for (uint32_t position : order) {
      ++counts[(keys[position] >> shift) & 255u];
    }
    uint32_t positions[256];
    uint32_t sum = 0;
    for (int digit = 0; digit < 256; ++digit) {
      positions[digit] = sum;
      sum += counts[digit];
    }
    for (uint32_t position : order) {
      const uint32_t digit = (keys[position] >> shift) & 255u;
      temporary[positions[digit]++] = position;
    }
    order.swap(temporary);
  }
}

Point gap_probe_direction(const Point& a, const Point& b) {
  const double cr = cross(a, b);
  const double length_squared_product = dot(a, a) * dot(b, b);
  const bool nearly_same_direction =
      dot(a, b) > 0.0 &&
      cr * cr <= 1e-24 * std::max(1.0, length_squared_product);
  if (nearly_same_direction) {
    return a + b;
  }
  if (cr > 0.0) {
    const Point sum = a + b;
    if (sum.x != 0.0 || sum.y != 0.0) return sum;
  }
  double angle = std::atan2(cr, dot(a, b));
  if (angle < 0.0) angle += 2.0 * kPi;
  const double half_angle = angle * 0.5;
  const double c = std::cos(half_angle);
  const double s = std::sin(half_angle);
  return {a.x * c - a.y * s, a.x * s + a.y * c};
}

bool redundant_collinear_point(const Point& previous, const Point& current,
                               const Point& next, double coordinate_scale) {
  const Point incoming = current - previous;
  const Point outgoing = next - current;
  const double incoming_length = length(incoming);
  const double outgoing_length = length(outgoing);
  if (incoming_length == 0.0 || outgoing_length == 0.0) return true;
  const double cr = cross(incoming, outgoing);
  const double scale = std::max(1.0, incoming_length * outgoing_length);
  const double tolerance = 256.0 * std::numeric_limits<double>::epsilon() * scale;
  return std::fabs(cr) <= tolerance;
}

std::vector<Point> clean_polygon(std::vector<Point> polygon,
                                 double coordinate_scale,
                                 bool simplify_collinear) {
  const double duplicate_tolerance =
      32.0 * std::numeric_limits<double>::epsilon() * std::max(1.0, coordinate_scale);
  std::vector<Point> cleaned;
  cleaned.reserve(polygon.size());
  for (const Point& p : polygon) {
    if (cleaned.empty() || length(p - cleaned.back()) > duplicate_tolerance) {
      cleaned.push_back(p);
    }
  }
  if (cleaned.size() >= 2 &&
      length(cleaned.front() - cleaned.back()) <= duplicate_tolerance) {
    cleaned.pop_back();
  }

  if (!simplify_collinear || cleaned.size() < 4) return cleaned;

  bool changed = true;
  while (changed && cleaned.size() > 3) {
    changed = false;
    std::vector<Point> next;
    next.reserve(cleaned.size());
    const std::size_t n = cleaned.size();
    for (std::size_t i = 0; i < n; ++i) {
      const Point& previous = cleaned[(i + n - 1) % n];
      const Point& current = cleaned[i];
      const Point& following = cleaned[(i + 1) % n];
      if (redundant_collinear_point(previous, current, following, coordinate_scale)) {
        changed = true;
        continue;
      }
      next.push_back(current);
    }
    if (next.size() < 3) break;
    cleaned.swap(next);
  }

  // A final duplicate removal can be needed after collinear deletion.
  std::vector<Point> final_polygon;
  final_polygon.reserve(cleaned.size());
  for (const Point& p : cleaned) {
    if (final_polygon.empty() ||
        length(p - final_polygon.back()) > duplicate_tolerance) {
      final_polygon.push_back(p);
    }
  }
  if (final_polygon.size() >= 2 &&
      length(final_polygon.front() - final_polygon.back()) <= duplicate_tolerance) {
    final_polygon.pop_back();
  }
  return final_polygon;
}

double positive_area(const std::vector<Point>& polygon) {
  if (polygon.size() < 3) return 0.0;
  const Point origin = polygon.front();
  double sum = 0.0;
  double compensation = 0.0;
  for (std::size_t i = 0; i < polygon.size(); ++i) {
    const Point a = polygon[i] - origin;
    const Point b = polygon[(i + 1) % polygon.size()] - origin;
    const double term = cross(a, b);
    const double adjusted = term - compensation;
    const double new_sum = sum + adjusted;
    compensation = (new_sum - sum) - adjusted;
    sum = new_sum;
  }
  return std::fabs(sum) * 0.5;
}

double segment_parameter(const Point& a, const Point& b,
                        const Point& c, const Point& d) {
  const Point query = b - a;
  const Point edge = d - c;
  const double denominator = cross(query, edge);
  if (denominator != 0.0) {
    return cross(c - a, edge) / denominator;
  }
  const double query_length_squared = length_squared(query);
  if (query_length_squared == 0.0) return 0.0;
  return dot(c - a, query) / query_length_squared;
}

}  // namespace

struct VisibilityEngine::Impl {
  struct RingInfo {
    int start = 0;
    int count = 0;
    int ring_index = 0;
  };

  enum class Location { Outside, Boundary, Free, Hole };

  VisibilityOptions options;
  Scene canonical_scene;
  std::vector<Point> vertices;
  std::vector<RingInfo> rings;
  std::vector<Edge> edges;
  std::vector<std::vector<int>> vertex_incident;
  std::unique_ptr<BvhIndex> bvh;
  std::string error;
  bool valid = false;
  double min_x = 0.0;
  double min_y = 0.0;
  double max_x = 0.0;
  double max_y = 0.0;
  double coordinate_scale = 1.0;

  Impl() = default;

  Impl(Scene input, VisibilityOptions supplied_options)
      : options(supplied_options) {
    std::string ring_error;
    canonical_scene.outer = normalize_ring(input.outer, true, ring_error);
    if (!ring_error.empty()) {
      error = "invalid outer boundary: " + ring_error;
      return;
    }
    canonical_scene.holes.reserve(input.holes.size());
    for (std::size_t i = 0; i < input.holes.size(); ++i) {
      Ring hole = normalize_ring(input.holes[i], false, ring_error);
      if (!ring_error.empty()) {
        error = "invalid hole ring " + std::to_string(i) + ": " + ring_error;
        return;
      }
      canonical_scene.holes.push_back(std::move(hole));
    }

    min_x = min_y = std::numeric_limits<double>::infinity();
    max_x = max_y = -std::numeric_limits<double>::infinity();
    coordinate_scale = 1.0;

    auto add_ring = [&](const Ring& ring, int ring_index) {
      RingInfo info;
      info.start = static_cast<int>(vertices.size());
      info.count = static_cast<int>(ring.size());
      info.ring_index = ring_index;
      rings.push_back(info);
      for (const Point& p : ring) {
        vertices.push_back(p);
        min_x = std::min(min_x, p.x);
        min_y = std::min(min_y, p.y);
        max_x = std::max(max_x, p.x);
        max_y = std::max(max_y, p.y);
        coordinate_scale = std::max(
            {coordinate_scale, std::fabs(p.x), std::fabs(p.y)});
      }
      for (int k = 0; k < info.count; ++k) {
        const int va = info.start + k;
        const int vb = info.start + (k + 1) % info.count;
        Edge edge;
        edge.a = vertices[va];
        edge.b = vertices[vb];
        edge.id = static_cast<int>(edges.size());
        edge.ring = ring_index;
        edge.local_index = k;
        edge.vertex_a = va;
        edge.vertex_b = vb;
        edge.min_x = std::min(edge.a.x, edge.b.x);
        edge.min_y = std::min(edge.a.y, edge.b.y);
        edge.max_x = std::max(edge.a.x, edge.b.x);
        edge.max_y = std::max(edge.a.y, edge.b.y);
        edges.push_back(edge);
      }
    };

    add_ring(canonical_scene.outer, 0);
    for (std::size_t i = 0; i < canonical_scene.holes.size(); ++i) {
      add_ring(canonical_scene.holes[i], static_cast<int>(i + 1));
    }

    bvh = std::make_unique<BvhIndex>(std::move(edges), options.bvh_leaf_size);
    vertex_incident.assign(vertices.size(), {});
    for (const Edge& edge : bvh->edges()) {
      vertex_incident[static_cast<std::size_t>(edge.vertex_a)].push_back(edge.id);
      vertex_incident[static_cast<std::size_t>(edge.vertex_b)].push_back(edge.id);
    }
    if (!validate_topology()) return;
    valid = true;
  }

  bool adjacent_edges_overlap(const Edge& first, const Edge& second) const {
    Point second_other = second.b;
    if ((second.a.x == first.a.x && second.a.y == first.a.y) ||
        (second.a.x == first.b.x && second.a.y == first.b.y)) {
      second_other = second.b;
    } else {
      second_other = second.a;
    }
    if (point_on_segment(second_other, first.a, first.b)) return true;

    Point first_other = first.b;
    if ((first.a.x == second.a.x && first.a.y == second.a.y) ||
        (first.a.x == second.b.x && first.a.y == second.b.y)) {
      first_other = first.b;
    } else {
      first_other = first.a;
    }
    if (point_on_segment(first_other, second.a, second.b)) return true;
    return false;
  }

  bool validate_topology() {
    for (const RingInfo& ring : rings) {
      for (int k = 0; k < ring.count; ++k) {
        const Edge& edge = bvh->edges()[ring.start + k];
        std::string problem;
        const bool bad = bvh->any_segment_candidate(
            edge.a, edge.b, [&](const Edge& candidate) -> bool {
              if (candidate.id == edge.id) return false;
              if (candidate.ring == ring.ring_index) {
                const bool adjacent =
                    candidate.local_index == (k + 1) % ring.count ||
                    k == (candidate.local_index + 1) % ring.count;
                if (adjacent) {
                  if (adjacent_edges_overlap(edge, candidate)) {
                    problem = "overlapping adjacent boundary edges";
                    return true;
                  }
                  return false;
                }
                if (closed_segments_intersect(edge.a, edge.b, candidate.a, candidate.b)) {
                  problem = "self-intersecting boundary ring";
                  return true;
                }
              } else if (closed_segments_intersect(edge.a, edge.b,
                                                   candidate.a, candidate.b)) {
                problem = "boundary rings intersect";
                return true;
              }
              return false;
            });
        if (bad) {
          error = "invalid scene: " + problem + " at edge " + std::to_string(edge.id);
          return false;
        }
      }
    }
    return true;
  }

  Location locate(const Point& p, std::vector<int>* winding_storage = nullptr) const {
    if (!finite_point(p)) return Location::Outside;
    if (p.x < min_x || p.x > max_x || p.y < min_y || p.y > max_y) {
      return Location::Outside;
    }

    bool on_boundary = false;
    bvh->any_segment_candidate(p, p, [&](const Edge& edge) -> bool {
      if (point_on_segment(p, edge.a, edge.b)) {
        on_boundary = true;
        return true;
      }
      return false;
    });
    if (on_boundary) return Location::Boundary;

    const double far_x = max_x + std::max(1.0, max_x - min_x);
    std::vector<int> owned_winding;
    std::vector<int>* winding = winding_storage;
    if (winding == nullptr) {
      owned_winding.resize(rings.size());
      winding = &owned_winding;
    } else {
      std::fill(winding->begin(), winding->end(), 0);
    }
    const Point ray_end{far_x, p.y};
    bvh->any_segment_candidate(p, ray_end, [&](const Edge& edge) -> bool {
      const Point& a = edge.a;
      const Point& b = edge.b;
      if (a.y <= p.y) {
        if (b.y > p.y && orient_sign(a, b, p) > 0) {
          ++(*winding)[static_cast<std::size_t>(edge.ring)];
        }
      } else {
        if (b.y <= p.y && orient_sign(a, b, p) < 0) {
          --(*winding)[static_cast<std::size_t>(edge.ring)];
        }
      }
      return false;
    });

    if ((*winding)[0] == 0) return Location::Outside;
    for (std::size_t i = 1; i < winding->size(); ++i) {
      if ((*winding)[i] != 0) return Location::Hole;
    }
    return Location::Free;
  }

  VisibilityResult compute_visibility(const Point& viewpoint) const {
    VisibilityResult result;
    if (!valid) {
      result.status = VisibilityStatus::InvalidScene;
      result.error = error;
      return result;
    }
    if (!finite_point(viewpoint)) {
      result.status = VisibilityStatus::NonFiniteCoordinate;
      result.error = "viewpoint coordinates must be finite";
      return result;
    }

    const Location location = locate(viewpoint);
    if (location == Location::Outside) {
      result.status = VisibilityStatus::OutsideOuterBoundary;
      result.error = "viewpoint is outside the outer boundary";
      return result;
    }
    if (location == Location::Hole) {
      result.status = VisibilityStatus::InsideHole;
      result.error = "viewpoint is inside an obstacle hole";
      return result;
    }
    const bool boundary_viewpoint = location == Location::Boundary;

    std::vector<uint32_t> vertex_ids;
    std::vector<uint32_t> keys;
    vertex_ids.reserve(vertices.size());
    keys.reserve(vertices.size());
    for (uint32_t id = 0; id < static_cast<uint32_t>(vertices.size()); ++id) {
      const Point direction = vertices[id] - viewpoint;
      if (direction.x == 0.0 && direction.y == 0.0) continue;
      vertex_ids.push_back(id);
      keys.push_back(angular_key(direction.x, direction.y));
    }
    const uint32_t event_count = static_cast<uint32_t>(vertex_ids.size());
    if (event_count < 3) {
      result.status = VisibilityStatus::DegenerateVisibility;
      result.error = "scene does not provide enough angular events";
      return result;
    }

    std::vector<uint32_t> order(event_count);
    std::vector<uint32_t> order_temporary(event_count);
    std::iota(order.begin(), order.end(), 0u);
    radix_sort_positions(keys, order, order_temporary);

    auto direction_for_position = [&](uint32_t position) {
      return vertices[vertex_ids[position]] - viewpoint;
    };
    auto angular_less = [&](uint32_t left_position, uint32_t right_position) {
      const Point left_direction = direction_for_position(left_position);
      const Point right_direction = direction_for_position(right_position);
      const int left_half =
          (left_direction.y > 0.0 ||
           (left_direction.y == 0.0 && left_direction.x >= 0.0)) ? 0 : 1;
      const int right_half =
          (right_direction.y > 0.0 ||
           (right_direction.y == 0.0 && right_direction.x >= 0.0)) ? 0 : 1;
      if (left_half != right_half) return left_half < right_half;
      const int orientation = orient_sign(
          viewpoint, vertices[vertex_ids[left_position]],
          vertices[vertex_ids[right_position]]);
      if (orientation != 0) return orientation > 0;
      return vertex_ids[left_position] < vertex_ids[right_position];
    };

    // The radix key is a monotone angular approximation.  One insertion pass
    // makes the total order exact while doing one comparison per event in the
    // common already-ordered case.
    for (uint32_t i = 1; i < event_count; ++i) {
      const uint32_t current = order[i];
      int j = static_cast<int>(i);
      while (j > 0 && angular_less(current, order[static_cast<std::size_t>(j - 1)])) {
        order[static_cast<std::size_t>(j)] = order[static_cast<std::size_t>(j - 1)];
        --j;
      }
      order[static_cast<std::size_t>(j)] = current;
    }

    std::vector<RayGroup> ray_groups;
    ray_groups.reserve(event_count);
    for (uint32_t order_index = 0; order_index < event_count; ++order_index) {
      const uint32_t position = order[static_cast<std::size_t>(order_index)];
      const uint32_t vertex_id = vertex_ids[position];
      const Point direction = vertices[vertex_id] - viewpoint;
      if (!ray_groups.empty()) {
        RayGroup& previous_group = ray_groups.back();
        const uint32_t representative = previous_group.representative;
        const Point representative_direction = vertices[representative] - viewpoint;
        const double representative_dot = dot(representative_direction, direction);
        const double representative_cross =
            std::fabs(cross(representative_direction, direction));
        const double representative_length_product_squared =
            dot(representative_direction, representative_direction) *
            dot(direction, direction);
        const double angular_tolerance_squared =
            1e-24 * std::max(1.0, representative_length_product_squared);
        const bool exactly_collinear =
            orient_sign(viewpoint, vertices[representative], vertices[vertex_id]) == 0;
        const bool numerically_same_ray =
            representative_dot > 0.0 &&
            representative_cross * representative_cross <= angular_tolerance_squared;
        if (representative_dot > 0.0 &&
            (exactly_collinear || numerically_same_ray)) {
          ++previous_group.order_count;
          continue;
        }
      }
      ray_groups.push_back({direction, vertex_id, order_index, 1});
    }

    const std::size_t ray_count = ray_groups.size();
    std::vector<Gap> gaps(ray_count);
    const double local_step = 1e-12 * coordinate_scale;
    int current_blocker = -1;
    std::vector<int> boundary_winding(rings.size());
    const double origin_distance_epsilon =
        64.0 * std::numeric_limits<double>::epsilon() * coordinate_scale;
    auto ray_minimum_t = [&](const Point& direction) {
      const double direction_length = length(direction);
      if (!boundary_viewpoint || direction_length == 0.0) return 0.0;
      return origin_distance_epsilon / direction_length;
    };

    for (std::size_t i = 0; i < ray_count; ++i) {
      const std::size_t next = (i + 1) % ray_count;
      const Point& ray_direction = ray_groups[i].direction;
      const Point& next_direction = ray_groups[next].direction;
      const Point probe = gap_probe_direction(ray_direction, next_direction);

      if (boundary_viewpoint) {
        const double probe_length = length(probe);
        if (probe_length > 0.0) {
          const Point sample = viewpoint + probe * (local_step / probe_length);
          const Location sample_location = locate(sample, &boundary_winding);
          if (sample_location == Location::Outside ||
              sample_location == Location::Hole) {
            gaps[i].blocked = true;
            gaps[i].start = viewpoint;
            gaps[i].end = viewpoint;
            current_blocker = -1;
            continue;
          }
        }
      }

      int chosen_blocker = -1;
      double chosen_t = std::numeric_limits<double>::infinity();
      auto consider_candidate = [&](int edge_id) {
        if (edge_id < 0) return;
        const Edge& candidate = bvh->edges()[static_cast<std::size_t>(edge_id)];
        const RayHit candidate_hit =
            bvh->intersect_edge(viewpoint, probe, candidate, ray_minimum_t(probe));
        if (candidate_hit.found && candidate_hit.t < chosen_t) {
          chosen_t = candidate_hit.t;
          chosen_blocker = edge_id;
        }
      };

      if (i == 0 || current_blocker < 0) {
        const RayHit probe_hit =
            bvh->nearest_ray(viewpoint, probe, ray_minimum_t(probe));
        if (probe_hit.found && probe_hit.edge >= 0) {
          chosen_blocker = probe_hit.edge;
          chosen_t = probe_hit.t;
        }
      } else {
        consider_candidate(current_blocker);
        const RayGroup& event_group = ray_groups[i];
        const uint32_t begin = event_group.order_begin;
        const uint32_t end = begin + event_group.order_count;
        for (uint32_t order_index = begin; order_index < end; ++order_index) {
          const uint32_t position = order[static_cast<std::size_t>(order_index)];
          const uint32_t vertex_id = vertex_ids[position];
          for (int incident_edge :
               vertex_incident[static_cast<std::size_t>(vertex_id)]) {
            consider_candidate(incident_edge);
          }
        }
        if (chosen_blocker < 0) {
          const RayHit probe_hit =
              bvh->nearest_ray(viewpoint, probe, ray_minimum_t(probe));
          if (probe_hit.found && probe_hit.edge >= 0) {
            chosen_blocker = probe_hit.edge;
            chosen_t = probe_hit.t;
          }
        }
      }

      if (chosen_blocker < 0) {
        result.status = VisibilityStatus::DegenerateVisibility;
        result.error = "no coherent boundary intersection for angular gap";
        return result;
      }

      int placement_edge = chosen_blocker;
      RayHit start_hit = bvh->intersect_edge(
          viewpoint, ray_direction,
          bvh->edges()[static_cast<std::size_t>(placement_edge)],
          ray_minimum_t(ray_direction));
      RayHit end_hit = bvh->intersect_edge(
          viewpoint, next_direction,
          bvh->edges()[static_cast<std::size_t>(placement_edge)],
          ray_minimum_t(next_direction));
      if (!start_hit.found || !end_hit.found) {
        const RayHit recovery_hit =
            bvh->nearest_ray(viewpoint, probe, ray_minimum_t(probe));
        if (recovery_hit.found && recovery_hit.edge >= 0) {
          placement_edge = recovery_hit.edge;
          const Edge& recovery_edge =
              bvh->edges()[static_cast<std::size_t>(placement_edge)];
          start_hit = bvh->intersect_edge(
              viewpoint, ray_direction, recovery_edge, ray_minimum_t(ray_direction));
          end_hit = bvh->intersect_edge(
              viewpoint, next_direction, recovery_edge, ray_minimum_t(next_direction));
        }
      }
      const Edge& blocker = bvh->edges()[static_cast<std::size_t>(placement_edge)];
      if (!start_hit.found || !end_hit.found) {
        result.status = VisibilityStatus::DegenerateVisibility;
        char buffer[256];
        std::snprintf(buffer, sizeof(buffer),
                      "failed to place gap %zu/%zu blocker=%d start=%d end=%d "
                      "probe=(%.17g,%.17g) ray=(%.17g,%.17g) next=(%.17g,%.17g)",
                      i, ray_count, placement_edge, static_cast<int>(start_hit.found),
                      static_cast<int>(end_hit.found), probe.x, probe.y,
                      ray_direction.x, ray_direction.y, next_direction.x, next_direction.y);
        result.error = buffer;
        return result;
      }
      gaps[i].edge = blocker.id;
      gaps[i].start = start_hit.point;
      gaps[i].end = end_hit.point;
      current_blocker = placement_edge;
    }

    std::vector<Point> raw;
    raw.reserve(2 * ray_count + 2);
    auto append_unique = [&](const Point& p) {
      if (raw.empty() || !(p.x == raw.back().x && p.y == raw.back().y)) {
        raw.push_back(p);
      }
    };
    for (const Gap& gap : gaps) {
      append_unique(gap.start);
      append_unique(gap.end);
    }

    std::vector<Point> polygon =
        clean_polygon(std::move(raw), coordinate_scale, options.simplify_collinear);
    if (polygon.size() < 3) {
      result.status = VisibilityStatus::DegenerateVisibility;
      result.error = "visibility polygon collapsed";
      return result;
    }
    if (ring_signed_area2(polygon) < 0.0) std::reverse(polygon.begin(), polygon.end());
    const double area = positive_area(polygon);
    if (!std::isfinite(area) || area <= 0.0) {
      result.status = VisibilityStatus::DegenerateVisibility;
      result.error = "visibility area is not positive";
      return result;
    }

    result.status = VisibilityStatus::Ok;
    result.polygon = std::move(polygon);
    result.area = area;
    return result;
  }

  bool pair_visible(const Point& a, const Point& b, PairPolicy policy) const {
    if (!valid || !finite_point(a) || !finite_point(b)) return false;
    if (a.x == b.x && a.y == b.y) return true;

    if (policy == PairPolicy::ClosedBoundaryIntersectionBlocks) {
      return !bvh->any_segment_candidate(
          a, b, [&](const Edge& edge) {
            return closed_segments_intersect(a, b, edge.a, edge.b);
          });
    }

    std::vector<double> parameters;
    parameters.reserve(8);
    parameters.push_back(0.0);
    parameters.push_back(1.0);
    bool has_contact = false;
    bool penetrated = false;

    bvh->any_segment_candidate(a, b, [&](const Edge& edge) -> bool {
      const SegmentRelation relation = segment_relation(a, b, edge.a, edge.b);
      if (relation == SegmentRelation::ProperCrossing) {
        penetrated = true;
        return true;
      }
      if (relation == SegmentRelation::EndpointTouch ||
          relation == SegmentRelation::CollinearOverlap) {
        has_contact = true;
        parameters.push_back(segment_parameter(a, b, edge.a, edge.b));
        if (relation == SegmentRelation::CollinearOverlap) {
          const Point query = b - a;
          const double q2 = length_squared(query);
          if (q2 > 0.0) {
            parameters.push_back(dot(edge.a - a, query) / q2);
            parameters.push_back(dot(edge.b - a, query) / q2);
          }
        }
      }
      return false;
    });

    if (penetrated) return false;
    if (!has_contact) return true;

    std::sort(parameters.begin(), parameters.end());
    std::vector<double> unique_parameters;
    unique_parameters.reserve(parameters.size());
    for (double t : parameters) {
      t = std::max(0.0, std::min(1.0, t));
      if (unique_parameters.empty() ||
          std::fabs(t - unique_parameters.back()) > 1e-14) {
        unique_parameters.push_back(t);
      }
    }
    if (unique_parameters.size() < 2) return true;

    const Point query = b - a;
    for (std::size_t i = 0; i + 1 < unique_parameters.size(); ++i) {
      const double middle = 0.5 * (unique_parameters[i] + unique_parameters[i + 1]);
      if (middle <= 0.0 || middle >= 1.0) continue;
      const Point sample = a + query * middle;
      const Location location = locate(sample);
      if (location == Location::Outside || location == Location::Hole) {
        return false;
      }
    }
    return true;
  }
};

VisibilityEngine::VisibilityEngine() : impl_(std::make_unique<Impl>()) {}

VisibilityEngine::VisibilityEngine(Scene scene, VisibilityOptions options)
    : impl_(std::make_unique<Impl>(std::move(scene), options)) {}

VisibilityEngine::~VisibilityEngine() = default;
VisibilityEngine::VisibilityEngine(VisibilityEngine&&) noexcept = default;
VisibilityEngine& VisibilityEngine::operator=(VisibilityEngine&&) noexcept = default;

bool VisibilityEngine::valid() const noexcept { return impl_ && impl_->valid; }

const std::string& VisibilityEngine::error() const noexcept {
  static const std::string empty;
  return impl_ ? impl_->error : empty;
}

std::size_t VisibilityEngine::edge_count() const noexcept {
  return impl_ && impl_->bvh ? impl_->bvh->edge_count() : 0;
}

std::size_t VisibilityEngine::vertex_count() const noexcept {
  return impl_ ? impl_->vertices.size() : 0;
}

std::size_t VisibilityEngine::memory_bytes() const noexcept {
  if (!impl_) return 0;
  std::size_t total = sizeof(Impl);
  total += impl_->vertices.capacity() * sizeof(Point);
  total += impl_->rings.capacity() * sizeof(Impl::RingInfo);
  total += impl_->canonical_scene.outer.capacity() * sizeof(Point);
  for (const Ring& hole : impl_->canonical_scene.holes) {
    total += hole.capacity() * sizeof(Point);
  }
  if (impl_->bvh) total += impl_->bvh->memory_bytes();
  return total;
}

VisibilityResult VisibilityEngine::visibility(const Point& viewpoint) const {
  if (!impl_) {
    VisibilityResult result;
    result.status = VisibilityStatus::InvalidScene;
    result.error = "engine is not initialized";
    return result;
  }
  return impl_->compute_visibility(viewpoint);
}

bool VisibilityEngine::visible(const Point& a, const Point& b) const {
  return visible(a, b, impl_ ? impl_->options.pair_policy
                             : PairPolicy::ClosedBoundaryIntersectionBlocks);
}

bool VisibilityEngine::visible(const Point& a, const Point& b, PairPolicy policy) const {
  if (!impl_) return false;
  return impl_->pair_visible(a, b, policy);
}

std::vector<std::uint8_t> VisibilityEngine::batch_visible(
    const std::vector<PairQuery>& queries) const {
  return batch_visible(queries, impl_ ? impl_->options.pair_policy
                                     : PairPolicy::ClosedBoundaryIntersectionBlocks);
}

std::vector<std::uint8_t> VisibilityEngine::batch_visible(
    const std::vector<PairQuery>& queries, PairPolicy policy) const {
  std::vector<std::uint8_t> result(queries.size(), 0);
  for (std::size_t i = 0; i < queries.size(); ++i) {
    result[i] = visible(queries[i].a, queries[i].b, policy);
  }
  return result;
}

std::vector<std::uint8_t> VisibilityEngine::batch_visible(
    const std::vector<Point>& a, const std::vector<Point>& b, PairPolicy policy) const {
  const std::size_t count = std::min(a.size(), b.size());
  std::vector<std::uint8_t> result(count, 0);
  for (std::size_t i = 0; i < count; ++i) {
    result[i] = visible(a[i], b[i], policy);
  }
  return result;
}

bool validate_scene(const Scene& scene, std::string* error) {
  VisibilityEngine engine(scene);
  if (error) *error = engine.error();
  return engine.valid();
}

double polygon_area(const std::vector<Point>& polygon) { return positive_area(polygon); }

double signed_area2(const std::vector<Point>& polygon) { return ring_signed_area2(polygon); }

}  // namespace gsb
