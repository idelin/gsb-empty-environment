#pragma once

#include <algorithm>
#include <cmath>

#include "cnested/nesting.h"

namespace cnested::detail {

using cnested::real;
using cnested::Vec2;

constexpr real PI = 3.141592653589793238462643383279502884L;
constexpr real TWO_PI = 2.0L * PI;

// Absolute geometric tolerance. long double has ~18 decimal digits; for
// coordinate magnitudes typical of sheet nesting this keeps residual
// interference well below 1e-11.
constexpr real EPS = 1.0e-12L;
// Relative tolerance scaled by local feature size.
constexpr real REPS = 1.0e-14L;

inline Vec2 operator+(Vec2 u, Vec2 v) noexcept { return {u.x + v.x, u.y + v.y}; }
inline Vec2 operator-(Vec2 u, Vec2 v) noexcept { return {u.x - v.x, u.y - v.y}; }
inline Vec2 operator-(Vec2 u) noexcept { return {-u.x, -u.y}; }
inline Vec2 operator*(Vec2 u, real s) noexcept { return {u.x * s, u.y * s}; }
inline Vec2 operator*(real s, Vec2 u) noexcept { return u * s; }
inline Vec2 operator/(Vec2 u, real s) noexcept { return {u.x / s, u.y / s}; }
inline Vec2& operator+=(Vec2& u, Vec2 v) noexcept { u = u + v; return u; }
inline Vec2& operator-=(Vec2& u, Vec2 v) noexcept { u = u - v; return u; }

inline real dot(Vec2 u, Vec2 v) noexcept { return u.x * v.x + u.y * v.y; }
inline real cross(Vec2 u, Vec2 v) noexcept { return u.x * v.y - u.y * v.x; }
inline real cross(Vec2 o, Vec2 a, Vec2 b) noexcept {
    return cross(a - o, b - o);
}
inline real norm2(Vec2 u) noexcept { return dot(u, u); }
inline real norm(Vec2 u) noexcept { return std::sqrt(norm2(u)); }
inline Vec2 perp(Vec2 u) noexcept { return {-u.y, u.x}; }  // +90 deg

inline Vec2 normalize(Vec2 u) noexcept {
    real n = norm(u);
    return n > 0 ? u / n : Vec2{0, 0};
}

inline real dist(Vec2 u, Vec2 v) noexcept { return norm(u - v); }

// Scale-aware tolerance around a feature of size `scale`.
inline real tol(real scale) noexcept {
    return EPS + REPS * std::max(real(1), std::abs(scale));
}

inline real clamp(real v, real lo, real hi) noexcept {
    return std::min(hi, std::max(lo, v));
}

inline real normalize_angle(real a) noexcept {
    a = std::fmod(a, TWO_PI);
    if (a < 0) a += TWO_PI;
    return a;
}

// Angle of vector (x,y) in [0, 2pi).
inline real atan2_angle(Vec2 v) noexcept {
    return normalize_angle(std::atan2(v.y, v.x));
}

// Whether angle t lies inside the angular sweep of an arc.
// start/end are absolute polar angles; sweep selects CCW (true) arc.
inline bool angle_in_arc(real t, real start, real end, bool sweep) noexcept {
    t = normalize_angle(t);
    start = normalize_angle(start);
    end = normalize_angle(end);
    real span;
    if (sweep) {
        span = normalize_angle(end - start);
        real dt = normalize_angle(t - start);
        return dt <= span + EPS;
    } else {
        // Clockwise arc: equivalent to CCW from end to start.
        span = normalize_angle(start - end);
        real dt = normalize_angle(t - end);
        return dt <= span + EPS;
    }
}

// Rotate a point by angle a.
inline Vec2 rotate(Vec2 p, real ca, real sa) noexcept {
    return {ca * p.x - sa * p.y, sa * p.x + ca * p.y};
}
inline Vec2 rotate(Vec2 p, real angle) noexcept {
    return rotate(p, std::cos(angle), std::sin(angle));
}

// Radius of an arc curve.
inline real arc_radius(const Curve& c) noexcept {
    return dist(c.a, c.center);
}

// Point at angular parameter theta (absolute) on the arc's circle.
inline Vec2 circle_point(const Curve& c, real theta) noexcept {
    real r = arc_radius(c);
    return c.center + Vec2{r * std::cos(theta), r * std::sin(theta)};
}

// Signed polar start/end angles of an arc and its (positive) CCW span.
inline void arc_angles(const Curve& c, real& start, real& end, real& span) noexcept {
    start = atan2_angle(c.a - c.center);
    end = atan2_angle(c.b - c.center);
    if (c.sweep) {
        span = normalize_angle(end - start);
    } else {
        span = normalize_angle(start - end);
    }
}

// Midpoint of any curve (exact for arcs).
inline Vec2 curve_midpoint(const Curve& c) noexcept {
    if (!c.is_arc) return (c.a + c.b) * 0.5L;
    real start, end, span;
    arc_angles(c, start, end, span);
    real mid = c.sweep ? normalize_angle(start + span * 0.5L)
                       : normalize_angle(end + span * 0.5L);
    return circle_point(c, mid);
}

// Sample n+1 points along a curve, including both endpoints.
inline std::vector<Vec2> sample_curve(const Curve& c, int n) {
    std::vector<Vec2> pts;
    pts.reserve(n + 1);
    if (!c.is_arc) {
        for (int i = 0; i <= n; ++i) {
            real t = real(i) / real(n);
            pts.push_back(c.a + (c.b - c.a) * t);
        }
        return pts;
    }
    real start, end, span;
    arc_angles(c, start, end, span);
    for (int i = 0; i <= n; ++i) {
        real t = real(i) / real(n);
        real theta = c.sweep ? normalize_angle(start + span * t)
                             : normalize_angle(end + span * t);
        pts.push_back(circle_point(c, theta));
    }
    return pts;
}

// Transform a curve by rotation (cos/sin) then translation.
inline Curve transform_curve(const Curve& c, real ca, real sa, Vec2 tr) {
    Curve out = c;
    out.a = rotate(c.a, ca, sa) + tr;
    out.b = rotate(c.b, ca, sa) + tr;
    if (c.is_arc) out.center = rotate(c.center, ca, sa) + tr;
    return out;
}

// Axis aligned bounding box.
struct BBox {
    real minx = 0, miny = 0, maxx = 0, maxy = 0;
    void add(Vec2 p) noexcept {
        minx = std::min(minx, p.x); maxx = std::max(maxx, p.x);
        miny = std::min(miny, p.y); maxy = std::max(maxy, p.y);
    }
    void add(const BBox& o) noexcept {
        minx = std::min(minx, o.minx); maxx = std::max(maxx, o.maxx);
        miny = std::min(miny, o.miny); maxy = std::max(maxy, o.maxy);
    }
    real width() const noexcept { return maxx - minx; }
    real height() const noexcept { return maxy - miny; }
    bool valid = false;
};

inline BBox curve_bbox(const Curve& c) {
    BBox b;
    auto eat = [&](Vec2 p) {
        if (!b.valid) { b.minx = b.maxx = p.x; b.miny = b.maxy = p.y; b.valid = true; }
        else b.add(p);
    };
    eat(c.a);
    eat(c.b);
    if (c.is_arc) {
        real start, end, span;
        arc_angles(c, start, end, span);
        real r = arc_radius(c);
        // Include circle extrema that fall inside the sweep.
        const real card[4] = {0, PI * 0.5L, PI, PI * 1.5L};
        for (real theta : card) {
            if (angle_in_arc(theta, start, end, c.sweep))
                eat(c.center + Vec2{r * std::cos(theta), r * std::sin(theta)});
        }
    }
    return b;
}

}  // namespace cnested::detail
