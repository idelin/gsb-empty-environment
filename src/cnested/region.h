#pragma once

#include "distance.h"

namespace cnested::detail {

// Signed area of a closed loop via the line integral
// A = 1/2 oint (x dy - y dx). Arcs contribute analytically.
inline real loop_signed_area(const Loop& loop) noexcept {
    real twice = 0;
    for (const Curve& c : loop.curves) {
        // Chord contribution (a -> b).
        twice += cross(c.a, c.b);
        if (c.is_arc) {
            real r2 = norm2(c.a - c.center);
            real start, end, span;
            arc_angles(c, start, end, span);
            real dtheta = c.sweep ? span : -span;
            // Circular segment term between chord and arc.
            twice += r2 * (dtheta - std::sin(dtheta));
        }
    }
    return twice * 0.5L;
}

// Distance from a point to a loop boundary.
inline real point_loop_distance(Vec2 p, const Loop& loop) noexcept {
    real best = std::numeric_limits<real>::infinity();
    for (const Curve& c : loop.curves) {
        if (!c.is_arc) best = std::min(best, point_seg_dist(p, c.a, c.b));
        else best = std::min(best, point_arc_dist(p, c));
    }
    return best;
}

// Parity containment for one simple closed loop (works for arcs).
// Returns true for points strictly inside; boundary points return false.
inline bool point_in_loop(Vec2 p, const Loop& loop) noexcept {
    if (point_loop_distance(p, loop) <= EPS) return false;
    // Winding number computed by ray integration. A boundary crossing that
    // moves upward (curve y passes p.y going +) contributes +1, downward -1;
    // only crossings with the curve to the right of p are counted. This is
    // robust for arcs and avoids double counting tangencies/endpoints.
    int winding = 0;
    for (const Curve& c : loop.curves) {
        if (!c.is_arc) {
            const Vec2& a = c.a;
            const Vec2& b = c.b;
            if (a.y <= p.y && b.y > p.y) {  // upward crossing
                real xint = a.x + (p.y - a.y) * (b.x - a.x) / (b.y - a.y);
                if (xint > p.x) ++winding;
            } else if (a.y > p.y && b.y <= p.y) {  // downward crossing
                real xint = a.x + (p.y - a.y) * (b.x - a.x) / (b.y - a.y);
                if (xint > p.x) --winding;
            }
            continue;
        }
        real r = arc_radius(c);
        real dy = p.y - c.center.y;
        if (std::abs(dy) > r) continue;
        real off = std::sqrt(std::max(real(0), r * r - dy * dy));
        if (off <= EPS) continue;  // horizontal tangent: no crossing
        real start, end, span;
        arc_angles(c, start, end, span);
        const Vec2 hits[2] = {
            Vec2{c.center.x - off, p.y},
            Vec2{c.center.x + off, p.y}};
        for (Vec2 hit : hits) {
            if (hit.x <= p.x) continue;  // ray points toward +x
            real theta = atan2_angle(hit - c.center);
            if (!angle_in_arc(theta, start, end, c.sweep)) continue;
            // Direction of travel along the arc at this point.
            Vec2 tangent = c.sweep ? perp(hit - c.center)
                                   : -perp(hit - c.center);
            if (tangent.y > 0) ++winding;
            else if (tangent.y < 0) --winding;
        }
    }
    return winding != 0;
}

// Material test for a transformed part represented by outer + hole loops.
// Boundary points count as material (relevant for tangency classification).
struct SolidPart {
    const Loop* outer = nullptr;
    std::vector<const Loop*> holes;
};

inline bool point_on_solid_boundary(Vec2 p, const SolidPart& s) noexcept {
    if (point_loop_distance(p, *s.outer) <= EPS) return true;
    for (const Loop* h : s.holes)
        if (point_loop_distance(p, *h) <= EPS) return true;
    return false;
}

inline bool point_in_material(Vec2 p, const SolidPart& s) noexcept {
    // Boundary points are not interior material. External tangency must not
    // be reported as overlap; area overlap is decided by strict enclosure.
    if (!point_in_loop(p, *s.outer)) return false;
    for (const Loop* h : s.holes) {
        if (point_in_loop(p, *h)) return false;
    }
    return true;
}

// Strictly inside the outer boundary, ignoring holes (boundary => false).
inline bool point_in_outer(Vec2 p, const SolidPart& s) noexcept {
    return point_in_loop(p, *s.outer);
}

// A representative interior material point: midpoint of the first curve is
// guaranteed inside the outer loop for a well-formed part; nudge if needed.
inline Vec2 representative_material_point(const SolidPart& s) noexcept {
    Vec2 q = curve_midpoint(s.outer->curves.front());
    if (point_in_material(q, s)) return q;
    real sx = 0, sy = 0, n = 0;
    for (const Curve& c : s.outer->curves) {
        Vec2 m = curve_midpoint(c);
        sx += m.x; sy += m.y; ++n;
    }
    Vec2 centroid{sx / n, sy / n};
    for (int i = 1; i <= 64; ++i) {
        real t = real(i) / 64.0L;
        Vec2 cand = q + (centroid - q) * t;
        if (point_in_material(cand, s)) return cand;
    }
    return centroid;
}

// Robust area-overlap test between two solids. With no transverse boundary
// crossing, an area overlap exists exactly when some boundary vertex of
// either region lies strictly inside the other's material.
inline bool solids_area_overlap(const SolidPart& a, const SolidPart& b) {
    // Cheap representative-point test handles containment and coincidence;
    // deep interior points never lie on a boundary.
    if (point_in_material(representative_material_point(a), b) ||
        point_in_material(representative_material_point(b), a))
        return true;

    // With no transverse crossing (checked by the caller), area overlap exists
    // iff some boundary vertex is strictly inside the other material. A vertex
    // exactly on the boundary is not interior, so edge/corner contact is
    // correctly treated as zero-area touch.
    auto vertices = [](const SolidPart& s) {
        std::vector<Vec2> v;
        for (const Curve& c : s.outer->curves)
            v.push_back(c.a);
        for (const Loop* h : s.holes)
            for (const Curve& c : h->curves)
                v.push_back(c.a);
        return v;
    };
    auto inside = [&](const std::vector<Vec2>& vs, const SolidPart& s) {
        for (Vec2 v : vs)
            if (point_in_material(v, s)) return true;
        return false;
    };
    return inside(vertices(a), b) || inside(vertices(b), a);
}

}  // namespace cnested::detail
