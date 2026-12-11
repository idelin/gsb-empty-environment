#pragma once

#include <limits>

#include "region.h"

namespace cnested::detail {

struct ValidationReport {
    Status status = Status::Ok;
    real outer_area = 0;  // positive magnitude of outer loop area
};

inline bool endpoints_match(Vec2 p, Vec2 q, real scale) noexcept {
    return dist(p, q) <= tol(scale);
}

// Validate a single simple closed loop. Returns false on any defect.
inline bool validate_loop(const Loop& loop) noexcept {
    if (loop.curves.size() < 2) return false;
    real scale = 0;
    for (const Curve& c : loop.curves) {
        scale = std::max(scale, std::max(norm(c.a), norm(c.b)));
        if (!std::isfinite(c.a.x) || !std::isfinite(c.a.y) ||
            !std::isfinite(c.b.x) || !std::isfinite(c.b.y))
            return false;
        if (c.is_arc) {
            real r1 = dist(c.a, c.center), r2 = dist(c.b, c.center);
            if (r1 <= EPS || !std::isfinite(r1)) return false;
            if (std::abs(r1 - r2) > tol(r1)) return false;
        } else if (dist(c.a, c.b) <= EPS) {
            return false;  // zero length segment
        }
    }
    // Connectivity.
    for (size_t i = 0; i < loop.curves.size(); ++i) {
        const Curve& c = loop.curves[i];
        const Curve& nxt = loop.curves[(i + 1) % loop.curves.size()];
        if (!endpoints_match(c.b, nxt.a, scale)) return false;
    }
    // Non-degenerate enclosed area.
    if (std::abs(loop_signed_area(loop)) <= tol(scale * scale)) return false;
    // Self-intersection. Adjacent curves share exactly one joint endpoint;
    // any transverse crossing or any contact between non-adjacent curves is
    // illegal.
    const size_t m = loop.curves.size();
    for (size_t i = 0; i < m; ++i) {
        for (size_t j = i + 1; j < m; ++j) {
            bool adjacent = (j == i + 1) || (i == 0 && j == m - 1);
            const Curve& ci = loop.curves[i];
            const Curve& cj = loop.curves[j];
            if (curves_cross(ci, cj)) return false;
            if (!adjacent) {
                if (min_curve_distance(ci, cj) <= EPS) return false;
            }
        }
    }
    return true;
}

// Ensure holes are strictly within the outer loop and mutually disjoint.
inline bool validate_hole_topology(const Part& part) noexcept {
    const Loop& outer = part.outer;
    for (const Loop& h : part.holes) {
        if (!validate_loop(h)) return false;
        // A point of the hole must be inside the outer material.
        Vec2 q = curve_midpoint(h.curves.front());
        if (!point_in_loop(q, outer)) return false;
        // Hole boundary must not touch the outer boundary.
        for (const Curve& hc : h.curves)
            for (const Curve& oc : outer.curves)
                if (min_curve_distance(hc, oc) <= EPS) return false;
    }
    for (size_t i = 0; i < part.holes.size(); ++i) {
        for (size_t j = i + 1; j < part.holes.size(); ++j) {
            const Loop& h1 = part.holes[i];
            const Loop& h2 = part.holes[j];
            Vec2 q = curve_midpoint(h2.curves.front());
            if (point_in_loop(q, h1)) return false;  // nested holes
            for (const Curve& c1 : h1.curves)
                for (const Curve& c2 : h2.curves)
                    if (min_curve_distance(c1, c2) <= EPS) return false;
        }
    }
    return true;
}

}  // namespace cnested::detail
