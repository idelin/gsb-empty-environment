#pragma once

#include "freesurface/intersection.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

namespace freesurface::detail {

constexpr double kInfinity = std::numeric_limits<double>::infinity();

struct Vec4 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    double w = 0.0;

    Vec4 operator+(const Vec4& rhs) const {
        return {x + rhs.x, y + rhs.y, z + rhs.z, w + rhs.w};
    }
    Vec4 operator-(const Vec4& rhs) const {
        return {x - rhs.x, y - rhs.y, z - rhs.z, w - rhs.w};
    }
    Vec4 operator*(double scalar) const {
        return {x * scalar, y * scalar, z * scalar, w * scalar};
    }
};

inline Vec4 lerp(const Vec4& a, const Vec4& b, double t) {
    return a * (1.0 - t) + b * t;
}

inline Vec3 lerp(const Vec3& a, const Vec3& b, double t) {
    return a * (1.0 - t) + b * t;
}

inline bool finite(double value) {
    return std::isfinite(value);
}

inline bool finite(const Vec3& value) {
    return finite(value.x) && finite(value.y) && finite(value.z);
}

inline double clamp01(double value) {
    return std::max(0.0, std::min(1.0, value));
}

inline double safeDivide(double numerator, double denominator) {
    return denominator == 0.0 ? 0.0 : numerator / denominator;
}

int findSpan(int degree,
             const std::vector<double>& knots,
             std::size_t controlCount,
             double parameter);

double basisValue(int index,
                  int degree,
                  double parameter,
                  const std::vector<double>& knots);

double basisDerivative1(int index,
                        int degree,
                        double parameter,
                        const std::vector<double>& knots);

// Homogeneous B-spline knot insertion for one knot value.  The control point
// vector and the knot vector are updated in place.
std::vector<Vec4> insertedControlPoints(int degree,
                                        double knot,
                                        const std::vector<double>& knots,
                                        const std::vector<Vec4>& controlPoints);

void insertKnot(int degree,
                double knot,
                std::vector<double>& knots,
                std::vector<Vec4>& controlPoints);

struct Curve {
    int degree = 0;
    std::vector<double> knots;
    std::vector<Vec4> controlPoints;

    double domainBegin() const { return knots[static_cast<std::size_t>(degree)]; }
    double domainEnd() const {
        return knots[knots.size() - static_cast<std::size_t>(degree) - 1];
    }
    Vec3 evaluate(double parameter) const;
    Vec3 derivative(double parameter) const;
    Vec3 secondDerivative(double parameter) const;
};

struct Aabb {
    Vec3 minimum{kInfinity, kInfinity, kInfinity};
    Vec3 maximum{-kInfinity, -kInfinity, -kInfinity};

    bool empty() const {
        return minimum.x > maximum.x || minimum.y > maximum.y ||
               minimum.z > maximum.z;
    }

    void include(const Vec3& point) {
        minimum.x = std::min(minimum.x, point.x);
        minimum.y = std::min(minimum.y, point.y);
        minimum.z = std::min(minimum.z, point.z);
        maximum.x = std::max(maximum.x, point.x);
        maximum.y = std::max(maximum.y, point.y);
        maximum.z = std::max(maximum.z, point.z);
    }

    void expand(double amount) {
        minimum.x -= amount;
        minimum.y -= amount;
        minimum.z -= amount;
        maximum.x += amount;
        maximum.y += amount;
        maximum.z += amount;
    }

    Vec3 diagonal() const { return maximum - minimum; }

    double diagonalLength() const { return norm(diagonal()); }

    bool overlaps(const Aabb& other, double padding = 0.0) const {
        return minimum.x <= other.maximum.x + padding &&
               maximum.x + padding >= other.minimum.x &&
               minimum.y <= other.maximum.y + padding &&
               maximum.y + padding >= other.minimum.y &&
               minimum.z <= other.maximum.z + padding &&
               maximum.z + padding >= other.minimum.z;
    }
};

struct BezierPatch {
    int degreeU = 0;
    int degreeV = 0;
    std::vector<Vec4> controlPoints;
    double u0 = 0.0;
    double u1 = 1.0;
    double v0 = 0.0;
    double v1 = 1.0;

    std::size_t countU() const {
        return static_cast<std::size_t>(degreeU) + 1u;
    }
    std::size_t countV() const {
        return static_cast<std::size_t>(degreeV) + 1u;
    }

    const Vec4& at(std::size_t i, std::size_t j) const {
        return controlPoints[i * countV() + j];
    }
    Vec4& at(std::size_t i, std::size_t j) {
        return controlPoints[i * countV() + j];
    }

    Aabb bounds() const;
};

std::vector<double> bernstein(int degree, double parameter);

Vec3 dehomogenize(const Vec4& point);

// Split a homogeneous Bezier patch in one parameter direction.  The returned
// patch is the left child; right receives the right child.
BezierPatch splitBezierU(const BezierPatch& patch,
                         double fraction,
                         BezierPatch& right);
BezierPatch splitBezierV(const BezierPatch& patch,
                         double fraction,
                         BezierPatch& right);

}  // namespace freesurface::detail
