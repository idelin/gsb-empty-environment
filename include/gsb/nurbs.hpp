#pragma once

#include "gsb/math.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace gsb {

struct TrimLoop {
    std::vector<Vec2> points;

    bool valid() const {
        if (points.size() < 3) return false;
        for (const Vec2& p : points) {
            if (!p.finite()) return false;
        }
        return true;
    }
};

struct NurbsSurface {
    int degreeU = 2;
    int degreeV = 2;
    std::vector<double> knotsU;
    std::vector<double> knotsV;
    int controlU = 0;
    int controlV = 0;
    std::vector<Vec3> controlPoints;
    std::vector<double> weights;
    std::vector<TrimLoop> trimLoops;
    std::string name;

    int index(int i, int j) const { return i * controlV + j; }
    Vec2 domainU() const { return {knotsU.empty() ? 0.0 : knotsU[degreeU],
                                   knotsU.size() <= static_cast<size_t>(controlU)
                                       ? 0.0 : knotsU[controlU]}; }
    Vec2 domainV() const { return {knotsV.empty() ? 0.0 : knotsV[degreeV],
                                   knotsV.size() <= static_cast<size_t>(controlV)
                                       ? 0.0 : knotsV[controlV]}; }
    bool hasTrims() const { return !trimLoops.empty(); }

    Box3 controlBounds() const {
        Box3 box;
        for (const Vec3& p : controlPoints) box.add(p);
        return box;
    }
};

struct ValidationError {
    bool ok = false;
    std::string message;
};

inline ValidationError validateSurface(const NurbsSurface& s) {
    auto fail = [](const char* message) {
        return ValidationError{false, message};
    };
    if (s.degreeU < 1 || s.degreeU > 5 || s.degreeV < 1 || s.degreeV > 5) {
        return fail("NURBS degree must be in [1, 5]");
    }
    if (s.controlU < s.degreeU + 1 || s.controlV < s.degreeV + 1) {
        return fail("NURBS control grid is too small for its degree");
    }
    const size_t expectedU = static_cast<size_t>(s.controlU) + s.degreeU + 1;
    const size_t expectedV = static_cast<size_t>(s.controlV) + s.degreeV + 1;
    if (s.knotsU.size() != expectedU || s.knotsV.size() != expectedV) {
        return fail("NURBS knot vector length does not match control count and degree");
    }
    if (s.controlPoints.size() != static_cast<size_t>(s.controlU) * s.controlV ||
        s.weights.size() != s.controlPoints.size()) {
        return fail("NURBS control point or weight array size mismatch");
    }
    for (size_t i = 0; i < s.knotsU.size(); ++i) {
        if (!finite_double(s.knotsU[i])) return fail("non-finite U knot");
        if (i > 0 && s.knotsU[i] < s.knotsU[i - 1]) return fail("U knot vector is not non-decreasing");
    }
    for (size_t i = 0; i < s.knotsV.size(); ++i) {
        if (!finite_double(s.knotsV[i])) return fail("non-finite V knot");
        if (i > 0 && s.knotsV[i] < s.knotsV[i - 1]) return fail("V knot vector is not non-decreasing");
    }
    const Vec2 du = s.domainU();
    const Vec2 dv = s.domainV();
    if (!(du.x < du.y) || !(dv.x < dv.y)) return fail("NURBS parameter domain has zero or negative span");
    for (const Vec3& p : s.controlPoints) {
        if (!p.finite()) return fail("non-finite NURBS control point");
    }
    for (double w : s.weights) {
        if (!finite_double(w) || !(w > 0.0)) return fail("NURBS weights must be finite and positive");
    }
    for (const TrimLoop& loop : s.trimLoops) {
        if (!loop.valid()) return fail("invalid trim loop: at least three finite points are required");
    }
    return ValidationError{true, {}};
}

struct BasisDerivatives {
    int span = 0;
    int base = 0;
    std::array<double, 6> n{};
    std::array<double, 6> dn{};
    std::array<double, 6> d2n{};
};

inline int findKnotSpan(const std::vector<double>& knots, int degree, int controlCount, double u) {
    const double lowDomain = knots[static_cast<size_t>(degree)];
    const double highDomain = knots[static_cast<size_t>(controlCount)];
    if (u <= lowDomain) return degree;
    if (u >= highDomain) return controlCount - 1;
    auto begin = knots.begin() + degree;
    auto end = knots.begin() + controlCount + 1;
    auto it = std::upper_bound(begin, end, u);
    int span = static_cast<int>(it - knots.begin()) - 1;
    return clamp_double(span, degree, controlCount - 1);
}

inline BasisDerivatives evaluateBasis(const std::vector<double>& knots, int degree,
                                    int controlCount, double u,
                                    bool computeSecondDerivatives = false) {
    BasisDerivatives result;
    result.span = findKnotSpan(knots, degree, controlCount, u);
    result.base = result.span - degree;

    double level[6][8] = {};
    level[0][degree] = 1.0;
    for (int deg = 1; deg <= degree; ++deg) {
        for (int offset = 0; offset <= degree; ++offset) {
            const int i = result.base + offset;
            const double leftDen = knots[static_cast<size_t>(i + deg)] -
                                   knots[static_cast<size_t>(i)];
            const double rightDen = knots[static_cast<size_t>(i + deg + 1)] -
                                    knots[static_cast<size_t>(i + 1)];
            double value = 0.0;
            if (leftDen > 0.0) {
                value += (u - knots[static_cast<size_t>(i)]) / leftDen * level[deg - 1][offset];
            }
            if (rightDen > 0.0) {
                value += (knots[static_cast<size_t>(i + deg + 1)] - u) / rightDen *
                         level[deg - 1][offset + 1];
            }
            level[deg][offset] = value;
        }
    }
    for (int offset = 0; offset <= degree; ++offset) {
        result.n[offset] = std::max(0.0, level[degree][offset]);
        const int i = result.base + offset;
        const double leftDen = knots[static_cast<size_t>(i + degree)] -
                               knots[static_cast<size_t>(i)];
        const double rightDen = knots[static_cast<size_t>(i + degree + 1)] -
                                knots[static_cast<size_t>(i + 1)];
        double first = 0.0;
        if (leftDen > 0.0) first += static_cast<double>(degree) / leftDen * level[degree - 1][offset];
        if (rightDen > 0.0)
            first -= static_cast<double>(degree) / rightDen * level[degree - 1][offset + 1];
        result.dn[offset] = first;

        if (computeSecondDerivatives && degree >= 2) {
            auto derivativeAt = [&](int targetOffset, int targetIndex) {
                const int q = degree - 1;
                const double dl = knots[static_cast<size_t>(targetIndex + q)] -
                                  knots[static_cast<size_t>(targetIndex)];
                const double dr = knots[static_cast<size_t>(targetIndex + q + 1)] -
                                  knots[static_cast<size_t>(targetIndex + 1)];
                double d1 = 0.0;
                if (dl > 0.0) d1 += static_cast<double>(q) / dl * level[q - 1][targetOffset];
                if (dr > 0.0)
                    d1 -= static_cast<double>(q) / dr * level[q - 1][targetOffset + 1];
                return d1;
            };
            const double dLeft = derivativeAt(offset, i);
            const double dRight = derivativeAt(offset + 1, i + 1);
            double second = 0.0;
            if (leftDen > 0.0) second += static_cast<double>(degree) / leftDen * dLeft;
            if (rightDen > 0.0) second -= static_cast<double>(degree) / rightDen * dRight;
            result.d2n[offset] = second;
        }
    }
    return result;
}

struct SurfaceEvaluation {
    Vec3 position;
    Vec3 du;
    Vec3 dv;
    Vec3 duu;
    Vec3 duv;
    Vec3 dvv;
    double weightSum = 0.0;
    bool valid = false;
};

inline SurfaceEvaluation evaluateSurface(const NurbsSurface& surface, double u, double v,
                                       bool withSecondDerivatives = false) {
    SurfaceEvaluation result;
    if (!finite_double(u) || !finite_double(v)) return result;
    const Vec2 duDomain = surface.domainU();
    const Vec2 dvDomain = surface.domainV();
    if (u < duDomain.x || u > duDomain.y || v < dvDomain.x || v > dvDomain.y) return result;

    const BasisDerivatives bu = evaluateBasis(surface.knotsU, surface.degreeU, surface.controlU,
                                             u, withSecondDerivatives);
    const BasisDerivatives bv = evaluateBasis(surface.knotsV, surface.degreeV, surface.controlV,
                                             v, withSecondDerivatives);

    double wSum = 0.0, wu = 0.0, wv = 0.0, wuu = 0.0, wvv = 0.0;
    Vec3 qSum, quSum, qvSum, quuSum, quvSum, qvvSum;
    for (int iu = 0; iu <= surface.degreeU; ++iu) {
        const int controlI = bu.base + iu;
        const double nu = bu.n[iu];
        const double dnu = bu.dn[iu];
        const double d2nu = bu.d2n[iu];
        for (int iv = 0; iv <= surface.degreeV; ++iv) {
            const int controlJ = bv.base + iv;
            const int id = surface.index(controlI, controlJ);
            const double w = surface.weights[static_cast<size_t>(id)];
            const Vec3& p = surface.controlPoints[static_cast<size_t>(id)];
            const double nv = bv.n[iv];
            const double dnv = bv.dn[iv];
            const double d2nv = bv.d2n[iv];
            const double b = nu * nv;
            const double buv = dnu * nv;
            const double bvu = nu * dnv;
            wSum += w * b;
            wu += w * buv;
            wv += w * bvu;
            qSum += p * (w * b);
            quSum += p * (w * buv);
            qvSum += p * (w * bvu);
            if (withSecondDerivatives) {
                wuu += w * d2nu * nv;
                wvv += w * nu * d2nv;
                quuSum += p * (w * d2nu * nv);
                quvSum += p * (w * dnu * dnv);
                qvvSum += p * (w * nu * d2nv);
            }
        }
    }
    if (!(wSum > 0.0) || !finite_double(wSum)) return result;
    result.weightSum = wSum;
    result.position = qSum * (1.0 / wSum);
    const double a = wu / wSum;
    const double b = wv / wSum;
    result.du = quSum * (1.0 / wSum) - result.position * a;
    result.dv = qvSum * (1.0 / wSum) - result.position * b;
    if (withSecondDerivatives) {
        result.duu = quuSum * (1.0 / wSum) - result.du * (2.0 * a) -
                     result.position * (wuu / wSum);
        result.dvv = qvvSum * (1.0 / wSum) - result.dv * (2.0 * b) -
                     result.position * (wvv / wSum);
        result.duv = quvSum * (1.0 / wSum) - result.du * b - result.dv * a;
    }
    result.valid = result.position.finite() && result.du.finite() && result.dv.finite();
    return result;
}

inline bool pointOnSegment2(const Vec2& p, const Vec2& a, const Vec2& b, double eps) {
    const Vec2 ab = b - a;
    const Vec2 ap = p - a;
    const double length2 = ab.norm2();
    if (length2 <= 0.0) return (p - a).norm() <= eps;
    const double crossDistance = std::abs(ab.cross(ap)) / std::sqrt(length2);
    const double projection = ap.dot(ab) / length2;
    return crossDistance <= eps && projection >= -eps && projection <= 1.0 + eps;
}

inline bool pointInTrimLoop(const Vec2& p, const std::vector<Vec2>& loop, double eps = 1.0e-11) {
    if (loop.size() < 3) return false;
    bool inside = false;
    const double rayEps = eps;
    for (size_t i = 0, j = loop.size() - 1; i < loop.size(); j = i, ++i) {
        const Vec2& a = loop[j];
        const Vec2& b = loop[i];
        if (pointOnSegment2(p, a, b, rayEps)) return true;
        if ((a.y > p.y) != (b.y > p.y)) {
            const double xIntersection = a.x + (b.x - a.x) * (p.y - a.y) / (b.y - a.y);
            if (xIntersection > p.x) inside = !inside;
        }
    }
    return inside;
}

inline bool insideTrimDomain(const NurbsSurface& surface, const Vec2& uv) {
    const Vec2 domain = surface.domainU();
    const Vec2 domainV = surface.domainV();
    const double eps = 1.0e-12;
    if (uv.x < domain.x - eps || uv.x > domain.y + eps ||
        uv.y < domainV.x - eps || uv.y > domainV.y + eps) {
        return false;
    }
    if (surface.trimLoops.empty()) return true;
    bool onBoundary = false;
    bool inside = false;
    for (const TrimLoop& loop : surface.trimLoops) {
        const std::vector<Vec2>& polygon = loop.points;
        for (size_t i = 0, j = polygon.size() - 1; i < polygon.size(); j = i, ++i) {
            const Vec2& a = polygon[j];
            const Vec2& b = polygon[i];
            if (pointOnSegment2(uv, a, b, 1.0e-11)) onBoundary = true;
            if ((a.y > uv.y) != (b.y > uv.y)) {
                const double xIntersection = a.x + (b.x - a.x) * (uv.y - a.y) / (b.y - a.y);
                if (xIntersection > uv.x) inside = !inside;
            }
        }
    }
    return onBoundary || inside;
}

} // namespace gsb
