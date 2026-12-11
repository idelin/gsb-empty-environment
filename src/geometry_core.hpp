#pragma once

#include "gsb/path_planner.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace gsb::geo {

using gsb::Point;

inline double cross(const Point& a, const Point& b, const Point& c) {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

inline double dot(const Point& a, const Point& b, const Point& c) {
    return (b.x - a.x) * (c.x - a.x) + (b.y - a.y) * (c.y - a.y);
}

inline double distance(const Point& a, const Point& b) {
    return std::hypot(b.x - a.x, b.y - a.y);
}

inline bool finite_point(const Point& p) {
    return std::isfinite(p.x) && std::isfinite(p.y);
}

inline bool integer_coordinate(double value, long long& out) {
    if (!std::isfinite(value)) return false;
    const double rounded = std::floor(value);
    if (value != rounded) return false;
    if (rounded < -9'000'000'000'000'000'000.0 ||
        rounded > 9'000'000'000'000'000'000.0) {
        return false;
    }
    out = static_cast<long long>(rounded);
    return true;
}

// Returns -1, 0, or +1.  Integer-valued benchmark coordinates use an exact
// __int128 predicate, which makes collinear/tangent cases independent of
// floating-point cancellation at the 1e8 coordinate span.
inline int orientation_sign(const Point& a, const Point& b, const Point& c) {
    long long ax = 0, ay = 0, bx = 0, by = 0, cx = 0, cy = 0;
    if (integer_coordinate(a.x, ax) && integer_coordinate(a.y, ay) &&
        integer_coordinate(b.x, bx) && integer_coordinate(b.y, by) &&
        integer_coordinate(c.x, cx) && integer_coordinate(c.y, cy)) {
#ifdef __SIZEOF_INT128__
        using i128 = __int128_t;
        const i128 dx1 = static_cast<i128>(bx) - ax;
        const i128 dy1 = static_cast<i128>(by) - ay;
        const i128 dx2 = static_cast<i128>(cx) - ax;
        const i128 dy2 = static_cast<i128>(cy) - ay;
        const i128 value = dx1 * dy2 - dy1 * dx2;
        return (value > 0) - (value < 0);
#else
        const double value = cross(a, b, c);
        return (value > 0.0) - (value < 0.0);
#endif
    }

    const long double dx1 = static_cast<long double>(b.x) - static_cast<long double>(a.x);
    const long double dy1 = static_cast<long double>(b.y) - static_cast<long double>(a.y);
    const long double dx2 = static_cast<long double>(c.x) - static_cast<long double>(a.x);
    const long double dy2 = static_cast<long double>(c.y) - static_cast<long double>(a.y);
    const long double product1 = dx1 * dy2;
    const long double product2 = dy1 * dx2;
    const long double value = product1 - product2;
    // Floating coordinates at a 1e8 span have absolute quantization near
    // 1e-8.  Use a coordinate-magnitude distance tolerance in addition to the
    // determinant rounding bound.  Integer-valued inputs take the exact
    // __int128 branch above; this only softens binary floating degeneracies.
    long double coordinate_scale = 1.0L;
    for (const Point* p : {&a, &b, &c}) {
        coordinate_scale = std::max({coordinate_scale,
                                     std::fabsl(static_cast<long double>(p->x)),
                                     std::fabsl(static_cast<long double>(p->y))});
    }
    const long double edge_length = std::sqrt(dx1 * dx1 + dy1 * dy1);
    const long double distance_tolerance =
        64.0L * std::numeric_limits<long double>::epsilon() * coordinate_scale;
    const long double determinant_rounding =
        128.0L * std::numeric_limits<long double>::epsilon() *
        (std::fabsl(product1) + std::fabsl(product2) +
         std::max({1.0L, std::fabsl(value)}));
    const long double zero_tolerance = std::max(
        determinant_rounding, distance_tolerance * std::max(1.0L, edge_length));
    if (std::fabsl(value) <= zero_tolerance) return 0;
    return value > 0.0L ? 1 : -1;
}

inline bool same_point(const Point& a, const Point& b) {
    return a.x == b.x && a.y == b.y;
}

inline bool on_segment(const Point& p, const Point& a, const Point& b) {
    if (orientation_sign(a, b, p) != 0) return false;
    const double min_x = std::min(a.x, b.x);
    const double max_x = std::max(a.x, b.x);
    const double min_y = std::min(a.y, b.y);
    const double max_y = std::max(a.y, b.y);
    return p.x >= min_x && p.x <= max_x && p.y >= min_y && p.y <= max_y;
}

inline bool point_in_triangle_closed(const Point& p, const Point& a,
                                     const Point& b, const Point& c) {
    const int side = orientation_sign(a, b, c);
    if (side == 0) {
        return on_segment(p, a, b) || on_segment(p, b, c) ||
               on_segment(p, c, a);
    }
    const int o1 = orientation_sign(a, b, p);
    const int o2 = orientation_sign(b, c, p);
    const int o3 = orientation_sign(c, a, p);
    if (side > 0) return o1 >= 0 && o2 >= 0 && o3 >= 0;
    return o1 <= 0 && o2 <= 0 && o3 <= 0;
}

inline double polygon_signed_area2(const std::vector<Point>& ring) {
    double area2 = 0.0;
    const std::size_t n = ring.size();
    for (std::size_t i = 0; i < n; ++i) {
        const Point& a = ring[i];
        const Point& b = ring[(i + 1) % n];
        area2 += a.x * b.y - b.x * a.y;
    }
    return area2;
}

inline bool ring_is_simple_enough(const std::vector<Point>& ring) {
    if (ring.size() < 3) return false;
    for (const Point& p : ring) {
        if (!finite_point(p)) return false;
    }
    if (std::abs(polygon_signed_area2(ring)) <=
        1e-18 * std::max(1.0, std::max(std::abs(ring.front().x),
                                       std::abs(ring.front().y)))) {
        return false;
    }
    return true;
}

// Ray casting.  Boundary points are handled by the caller first; the strict
// ray rule uses the conventional half-open edge test.
inline bool point_in_polygon_ray(const Point& p,
                                 const std::vector<Point>& ring) {
    bool inside = false;
    const std::size_t n = ring.size();
    for (std::size_t i = 0; i < n; ++i) {
        const Point& a = ring[i];
        const Point& b = ring[(i + 1) % n];
        if ((a.y > p.y) != (b.y > p.y)) {
            const double x_intersect =
                a.x + (p.y - a.y) * (b.x - a.x) / (b.y - a.y);
            if (x_intersect > p.x) inside = !inside;
        }
    }
    return inside;
}

inline bool on_polygon_boundary(const Point& p,
                                const std::vector<Point>& ring) {
    const std::size_t n = ring.size();
    for (std::size_t i = 0; i < n; ++i) {
        if (on_segment(p, ring[i], ring[(i + 1) % n])) return true;
    }
    return false;
}

inline bool point_in_closed_ring(const Point& p,
                                const std::vector<Point>& ring) {
    return on_polygon_boundary(p, ring) || point_in_polygon_ray(p, ring);
}

inline bool point_in_closed_domain(const gsb::Domain& domain, const Point& p) {
    if (!point_in_closed_ring(p, domain.outer.vertices)) return false;
    for (const gsb::Polygon& hole : domain.holes) {
        const auto& ring = hole.vertices;
        if (on_polygon_boundary(p, ring)) continue;
        if (point_in_polygon_ray(p, ring)) return false;
    }
    return true;
}

enum class SegmentRelation {
    kNone,
    kProperCrossing,
    kTouch,
    kCollinearOverlap
};

inline SegmentRelation classify_segments(const Point& a, const Point& b,
                                         const Point& c, const Point& d) {
    const int o1 = orientation_sign(a, b, c);
    const int o2 = orientation_sign(a, b, d);
    const int o3 = orientation_sign(c, d, a);
    const int o4 = orientation_sign(c, d, b);

    if (o1 == 0 && on_segment(c, a, b)) return SegmentRelation::kTouch;
    if (o2 == 0 && on_segment(d, a, b)) return SegmentRelation::kTouch;
    if (o3 == 0 && on_segment(a, c, d)) return SegmentRelation::kTouch;
    if (o4 == 0 && on_segment(b, c, d)) return SegmentRelation::kTouch;

    const bool ab_cross = (o1 > 0 && o2 < 0) || (o1 < 0 && o2 > 0);
    const bool cd_cross = (o3 > 0 && o4 < 0) || (o3 < 0 && o4 > 0);
    if (ab_cross && cd_cross) return SegmentRelation::kProperCrossing;

    if (o1 == 0 && o2 == 0 && o3 == 0 && o4 == 0) {
        const double overlap_x0 = std::max(std::min(a.x, b.x), std::min(c.x, d.x));
        const double overlap_x1 = std::min(std::max(a.x, b.x), std::max(c.x, d.x));
        const double overlap_y0 = std::max(std::min(a.y, b.y), std::min(c.y, d.y));
        const double overlap_y1 = std::min(std::max(a.y, b.y), std::max(c.y, d.y));
        if (overlap_x0 <= overlap_x1 && overlap_y0 <= overlap_y1) {
            return SegmentRelation::kCollinearOverlap;
        }
    }
    return SegmentRelation::kNone;
}

inline bool proper_segments_cross(const Point& a, const Point& b,
                                  const Point& c, const Point& d) {
    return classify_segments(a, b, c, d) == SegmentRelation::kProperCrossing;
}

}  // namespace gsb::geo
