#pragma once

#include <array>

#include "math_util.h"

namespace cnested::detail {

// ---------- point to primitive distances ----------

inline real point_seg_dist(Vec2 p, Vec2 a, Vec2 b) noexcept {
    Vec2 ab = b - a;
    real len2 = norm2(ab);
    if (len2 <= EPS * EPS) return dist(p, a);
    real t = clamp(dot(p - a, ab) / len2, 0.0L, 1.0L);
    return dist(p, a + ab * t);
}

// Distance from point to arc; on_arc optionally returns the closest circle
// point when the radial projection lies on the sweep.
inline real point_arc_dist(Vec2 p, const Curve& c, Vec2* closest = nullptr) noexcept {
    Vec2 d = p - c.center;
    real r = arc_radius(c);
    real best = std::min(dist(p, c.a), dist(p, c.b));
    Vec2 best_pt = dist(p, c.a) <= dist(p, c.b) ? c.a : c.b;
    real dd = norm(d);
    if (dd > EPS) {
        real theta = atan2_angle(d);
        real start, end, span;
        arc_angles(c, start, end, span);
        if (angle_in_arc(theta, start, end, c.sweep)) {
            Vec2 q = c.center + d * (r / dd);
            real dq = dist(p, q);
            if (dq < best) { best = dq; best_pt = q; }
        }
    }
    if (closest) *closest = best_pt;
    return best;
}

inline real seg_seg_dist(Vec2 p1, Vec2 p2, Vec2 p3, Vec2 p4) noexcept {
    return std::min({point_seg_dist(p1, p3, p4), point_seg_dist(p2, p3, p4),
                     point_seg_dist(p3, p1, p2), point_seg_dist(p4, p1, p2)});
}

inline real seg_arc_dist(Vec2 s0, Vec2 s1, const Curve& c) noexcept {
    real best = std::min(point_arc_dist(s0, c), point_arc_dist(s1, c));
    // Closest point on the segment to the circle centre, then radial point.
    Vec2 ab = s1 - s0;
    real len2 = norm2(ab);
    if (len2 > EPS * EPS) {
        real t = clamp(dot(c.center - s0, ab) / len2, 0.0L, 1.0L);
        Vec2 q = s0 + ab * t;
        Vec2 d = q - c.center;
        real dd = norm(d);
        if (dd > EPS) {
            real theta = atan2_angle(d);
            real start, end, span;
            arc_angles(c, start, end, span);
            if (angle_in_arc(theta, start, end, c.sweep)) {
                real r = arc_radius(c);
                Vec2 qarc = c.center + d * (r / dd);
                best = std::min(best, dist(q, qarc));
            }
        }
    }
    return best;
}

inline real arc_arc_dist(const Curve& c1, const Curve& c2) noexcept {
    real best = std::min({point_arc_dist(c1.a, c2), point_arc_dist(c1.b, c2),
                          point_arc_dist(c2.a, c1), point_arc_dist(c2.b, c1)});
    Vec2 d = c2.center - c1.center;
    real dd = norm(d);
    real r1 = arc_radius(c1), r2 = arc_radius(c2);
    real s1, e1, sp1, s2, e2, sp2;
    arc_angles(c1, s1, e1, sp1);
    arc_angles(c2, s2, e2, sp2);
    if (dd > EPS) {
        Vec2 u = d / dd;
        // External tangency: centres -> outward same direction.
        Vec2 p1 = c1.center + u * r1;
        Vec2 p2 = c2.center - u * r2;
        if (angle_in_arc(atan2_angle(p1 - c1.center), s1, e1, c1.sweep) &&
            angle_in_arc(atan2_angle(p2 - c2.center), s2, e2, c2.sweep))
            best = std::min(best, dist(p1, p2));
        // Internal tangency: same radial direction.
        Vec2 q1 = c1.center + u * r1;
        Vec2 q2 = c2.center + u * r2;
        if (angle_in_arc(atan2_angle(q1 - c1.center), s1, e1, c1.sweep) &&
            angle_in_arc(atan2_angle(q2 - c2.center), s2, e2, c2.sweep))
            best = std::min(best, dist(q1, q2));
    }
    return best;
}

inline real min_curve_distance(const Curve& c1, const Curve& c2) noexcept {
    if (!c1.is_arc && !c2.is_arc)
        return seg_seg_dist(c1.a, c1.b, c2.a, c2.b);
    if (c1.is_arc && c2.is_arc)
        return arc_arc_dist(c1, c2);
    const Curve& arc = c1.is_arc ? c1 : c2;
    Vec2 s0 = c1.is_arc ? c2.a : c1.a;
    Vec2 s1 = c1.is_arc ? c2.b : c1.b;
    return seg_arc_dist(s0, s1, arc);
}

// ---------- transverse (area creating) intersection tests ----------
// Tangent / endpoint contacts return false (they are zero-area touches and
// are governed by the minimum distance / clearance check).

inline bool seg_seg_cross(Vec2 p1, Vec2 p2, Vec2 p3, Vec2 p4) noexcept {
    Vec2 r = p2 - p1, s = p4 - p3, q = p3 - p1;
    real denom = cross(r, s);
    real scale = std::max({norm(r), norm(s), real(1)});
    if (std::abs(denom) <= tol(scale * scale)) return false;  // parallel
    real t = cross(q, s) / denom;
    real u = cross(q, r) / denom;
    const real m = 1.0e-9L;  // strict interior margin
    return t > m && t < 1 - m && u > m && u < 1 - m;
}

// Intersection parameters t along segment s0->s1 with the arc's circle.
inline int line_circle_roots(Vec2 s0, Vec2 s1, const Curve& c,
                             std::array<real, 2>& roots) noexcept {
    Vec2 d = s1 - s0, f = s0 - c.center;
    real A = dot(d, d);
    real B = 2 * dot(f, d);
    real C = dot(f, f) - arc_radius(c) * arc_radius(c);
    if (A <= EPS * EPS) return 0;
    real disc = B * B - 4 * A * C;
    if (disc < -tol(A)) return 0;
    disc = std::max(real(0), disc);
    real sq = std::sqrt(disc);
    roots[0] = (-B - sq) / (2 * A);
    roots[1] = (-B + sq) / (2 * A);
    return disc <= tol(A) ? 1 : 2;
}

inline bool point_on_arc_interior(Vec2 p, const Curve& c) noexcept {
    if (std::abs(dist(p, c.center) - arc_radius(c)) > tol(arc_radius(c)))
        return false;
    real start, end, span;
    arc_angles(c, start, end, span);
    real theta = atan2_angle(p - c.center);
    if (!angle_in_arc(theta, start, end, c.sweep)) return false;
    // Reject the arc endpoints.
    if (dist(p, c.a) <= EPS || dist(p, c.b) <= EPS) return false;
    return true;
}

inline bool seg_arc_cross(Vec2 s0, Vec2 s1, const Curve& c) noexcept {
    std::array<real, 2> roots{};
    int n = line_circle_roots(s0, s1, c, roots);
    if (n == 0) return false;
    const real m = 1.0e-9L;
    int inside = 0;
    int lim = n == 1 ? 1 : 2;
    for (int i = 0; i < lim; ++i) {
        real t = roots[i];
        if (t <= m || t >= 1 - m) continue;
        Vec2 p = s0 + (s1 - s0) * t;
        if (point_on_arc_interior(p, c)) ++inside;
    }
    return inside >= 2;
}

inline bool arc_arc_cross(const Curve& c1, const Curve& c2) noexcept {
    Vec2 d = c2.center - c1.center;
    real dd = norm(d);
    real r1 = arc_radius(c1), r2 = arc_radius(c2);
    real s1, e1, sp1, s2, e2, sp2;
    arc_angles(c1, s1, e1, sp1);
    arc_angles(c2, s2, e2, sp2);
    if (dd <= EPS) return false;  // concentric: no transverse crossing
    // Intersection points of the two full circles.
    real x = (dd * dd + r1 * r1 - r2 * r2) / (2 * dd);
    real h2 = r1 * r1 - x * x;
    if (h2 < -tol(r1 * r1)) return 0;
    if (h2 <= tol(r1 * r1)) return false;  // single contact => tangent
    real h = std::sqrt(std::max(real(0), h2));
    Vec2 u = d / dd;
    Vec2 v = perp(u);
    Vec2 base = c1.center + u * x;
    std::array<Vec2, 2> pts = {base + v * h, base - v * h};
    int count = 0;
    for (Vec2 p : pts) {
        if (point_on_arc_interior(p, c1) && point_on_arc_interior(p, c2))
            ++count;
    }
    return count >= 2;
}

inline bool curves_cross(const Curve& c1, const Curve& c2) noexcept {
    if (!c1.is_arc && !c2.is_arc)
        return seg_seg_cross(c1.a, c1.b, c2.a, c2.b);
    if (c1.is_arc && c2.is_arc)
        return arc_arc_cross(c1, c2);
    const Curve& arc = c1.is_arc ? c1 : c2;
    Vec2 s0 = c1.is_arc ? c2.a : c1.a;
    Vec2 s1 = c1.is_arc ? c2.b : c1.b;
    return seg_arc_cross(s0, s1, arc);
}

// Positive overlap length when two segments are collinear and share a
// non-degenerate interval; zero otherwise. Distinguishes a mere endpoint
// touch (zero length) from genuine edge coincidence (area overlap risk).
inline real seg_collinear_overlap(Vec2 p1, Vec2 p2, Vec2 p3, Vec2 p4) noexcept {
    Vec2 r = p2 - p1;
    real rlen2 = norm2(r);
    if (rlen2 <= EPS * EPS) return 0;
    Vec2 q = p3 - p1;
    real scale = std::max({norm(r), norm(p4 - p3), real(1)});
    if (std::abs(cross(r, q)) > tol(scale * scale)) return 0;  // not collinear
    // Project all endpoints onto the line of (p1,p2).
    real t1 = 0;
    real t2 = dot(r, r) / rlen2;  // = 1
    real t3 = dot(p3 - p1, r) / rlen2;
    real t4 = dot(p4 - p1, r) / rlen2;
    real lo = std::max(std::min(t1, t2), std::min(t3, t4));
    real hi = std::min(std::max(t1, t2), std::max(t3, t4));
    real span = hi - lo;
    if (span <= 1.0e-12L) return 0;
    return span * std::sqrt(rlen2);
}

}  // namespace cnested::detail
