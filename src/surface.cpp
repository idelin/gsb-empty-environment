#include "freesurface/intersection.hpp"

#include "internal.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <stdexcept>

namespace freesurface {

using detail::Vec4;

double dot(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3 cross(const Vec3& a, const Vec3& b) {
    return {a.y * b.z - a.z * b.y,
            a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}

double normSquared(const Vec3& value) {
    return dot(value, value);
}

double norm(const Vec3& value) {
    return std::sqrt(normSquared(value));
}

NurbsSurface::NurbsSurface(int degree_u,
                           int degree_v,
                           std::vector<double> knot_vector_u,
                           std::vector<double> knot_vector_v,
                           std::vector<Vec3> control_points,
                           std::vector<double> control_weights)
    : degreeU(degree_u),
      degreeV(degree_v),
      knotsU(std::move(knot_vector_u)),
      knotsV(std::move(knot_vector_v)),
      controlPoints(std::move(control_points)),
      weights(std::move(control_weights)) {}

std::size_t NurbsSurface::countU() const {
    if (knotsU.size() <= static_cast<std::size_t>(degreeU) + 1u) {
        return 0;
    }
    return knotsU.size() - static_cast<std::size_t>(degreeU) - 1u;
}

std::size_t NurbsSurface::countV() const {
    if (knotsV.size() <= static_cast<std::size_t>(degreeV) + 1u) {
        return 0;
    }
    return knotsV.size() - static_cast<std::size_t>(degreeV) - 1u;
}

namespace {

bool validateKnotVector(int degree,
                        const std::vector<double>& knots,
                        const char* name,
                        std::string* error) {
    if (degree < 1 || degree > 7) {
        if (error != nullptr) {
            *error = std::string(name) + ": degree must be in [1, 7]";
        }
        return false;
    }
    const std::size_t minimumSize = 2u * static_cast<std::size_t>(degree) + 2u;
    if (knots.size() < minimumSize) {
        if (error != nullptr) {
            *error = std::string(name) + ": knot vector is too short";
        }
        return false;
    }
    for (double knot : knots) {
        if (!std::isfinite(knot)) {
            if (error != nullptr) {
                *error = std::string(name) + ": knot values must be finite";
            }
            return false;
        }
    }
    for (std::size_t i = 1; i < knots.size(); ++i) {
        if (knots[i] < knots[i - 1]) {
            if (error != nullptr) {
                *error = std::string(name) + ": knots must be nondecreasing";
            }
            return false;
        }
    }
    if (!(knots.front() < knots.back())) {
        if (error != nullptr) {
            *error = std::string(name) + ": knot domain must have positive length";
        }
        return false;
    }
    const std::size_t domainEndIndex =
        knots.size() - static_cast<std::size_t>(degree) - 1u;
    if (!(knots[static_cast<std::size_t>(degree)] <
          knots[domainEndIndex])) {
        if (error != nullptr) {
            *error = std::string(name) + ": active knot domain is empty";
        }
        return false;
    }
    return true;
}

}  // namespace

bool NurbsSurface::validate(std::string* error) const {
    if (!validateKnotVector(degreeU, knotsU, "knotsU", error)) {
        return false;
    }
    if (!validateKnotVector(degreeV, knotsV, "knotsV", error)) {
        return false;
    }

    const std::size_t nu = countU();
    const std::size_t nv = countV();
    if (nu < static_cast<std::size_t>(degreeU) + 1u ||
        nv < static_cast<std::size_t>(degreeV) + 1u) {
        if (error != nullptr) {
            *error = "surface has fewer control points than required by degree";
        }
        return false;
    }
    if (controlPoints.size() != nu * nv) {
        if (error != nullptr) {
            std::ostringstream message;
            message << "control point dimension mismatch: expected " << nu
                    << " x " << nv << " = " << nu * nv << ", got "
                    << controlPoints.size();
            *error = message.str();
        }
        return false;
    }
    if (weights.size() != controlPoints.size()) {
        if (error != nullptr) {
            std::ostringstream message;
            message << "weight matrix dimension mismatch: expected "
                    << controlPoints.size() << ", got " << weights.size();
            *error = message.str();
        }
        return false;
    }

    for (std::size_t i = 0; i < controlPoints.size(); ++i) {
        if (!detail::finite(controlPoints[i])) {
            if (error != nullptr) {
                *error = "control points must be finite";
            }
            return false;
        }
        if (!std::isfinite(weights[i]) || !(weights[i] > 0.0)) {
            if (error != nullptr) {
                *error = "all weights must be finite and strictly positive";
            }
            return false;
        }
    }
    return true;
}

void NurbsSurface::validateOrThrow() const {
    std::string error;
    if (!validate(&error)) {
        throw std::invalid_argument(error);
    }
}

Vec3 NurbsSurface::evaluate(double u, double v) const {
    return evaluateDerivatives(u, v).point;
}

SurfaceDerivatives NurbsSurface::evaluateDerivatives(double u, double v) const {
    const int p = degreeU;
    const int q = degreeV;
    const std::size_t nu = countU();
    const std::size_t nv = countV();

    const double uBegin = knotsU[static_cast<std::size_t>(p)];
    const double uEnd = knotsU[knotsU.size() - static_cast<std::size_t>(p) - 1u];
    const double vBegin = knotsV[static_cast<std::size_t>(q)];
    const double vEnd = knotsV[knotsV.size() - static_cast<std::size_t>(q) - 1u];
    u = std::max(uBegin, std::min(uEnd, u));
    v = std::max(vBegin, std::min(vEnd, v));

    const int spanU = detail::findSpan(p, knotsU, nu, u);
    const int spanV = detail::findSpan(q, knotsV, nv, v);

    Vec4 numerator;
    Vec4 derivativeU;
    Vec4 derivativeV;
    double denominator = 0.0;
    double denominatorU = 0.0;
    double denominatorV = 0.0;

    for (int iu = 0; iu <= p; ++iu) {
        const int globalU = spanU - p + iu;
        const double basisU = detail::basisValue(globalU, p, u, knotsU);
        const double basisDU = detail::basisDerivative1(globalU, p, u, knotsU);
        for (int iv = 0; iv <= q; ++iv) {
            const int globalV = spanV - q + iv;
            const double basisV = detail::basisValue(globalV, q, v, knotsV);
            const double basisDV = detail::basisDerivative1(globalV, q, v, knotsV);
            const std::size_t index =
                static_cast<std::size_t>(globalU) * nv +
                static_cast<std::size_t>(globalV);
            const Vec3& point = controlPoints[index];
            const double weight = weights[index];
            const double product = basisU * basisV * weight;

            numerator.x += product * point.x;
            numerator.y += product * point.y;
            numerator.z += product * point.z;
            numerator.w += product;
            denominator += product;

            const double productU = basisDU * basisV * weight;
            derivativeU.x += productU * point.x;
            derivativeU.y += productU * point.y;
            derivativeU.z += productU * point.z;
            derivativeU.w += productU;
            denominatorU += productU;

            const double productV = basisU * basisDV * weight;
            derivativeV.x += productV * point.x;
            derivativeV.y += productV * point.y;
            derivativeV.z += productV * point.z;
            derivativeV.w += productV;
            denominatorV += productV;
        }
    }

    const Vec3 point = detail::dehomogenize(numerator);
    const Vec3 numeratorU{derivativeU.x, derivativeU.y, derivativeU.z};
    const Vec3 numeratorV{derivativeV.x, derivativeV.y, derivativeV.z};

    SurfaceDerivatives result;
    result.point = point;
    result.du = (numeratorU - point * denominatorU) / denominator;
    result.dv = (numeratorV - point * denominatorV) / denominator;
    return result;
}

}  // namespace freesurface

namespace freesurface::detail {

int findSpan(int degree,
             const std::vector<double>& knots,
             std::size_t controlCount,
             double parameter) {
    if (controlCount == 0) {
        return 0;
    }
    const int n = static_cast<int>(controlCount) - 1;
    const double domainEnd =
        knots[static_cast<std::size_t>(n) + 1u];
    if (parameter >= domainEnd) {
        return n;
    }
    const double domainBegin = knots[static_cast<std::size_t>(degree)];
    if (parameter <= domainBegin) {
        return degree;
    }

    int low = degree;
    int high = n + 1;
    int middle = (low + high) / 2;
    while (parameter < knots[static_cast<std::size_t>(middle)] ||
           parameter >= knots[static_cast<std::size_t>(middle) + 1u]) {
        if (parameter < knots[static_cast<std::size_t>(middle)]) {
            high = middle;
        } else {
            low = middle;
        }
        middle = (low + high) / 2;
        if (middle <= degree) {
            return degree;
        }
        if (middle >= n) {
            return n;
        }
    }
    return middle;
}

double basisValue(int index,
                  int degree,
                  double parameter,
                  const std::vector<double>& knots) {
    if (index < 0 || static_cast<std::size_t>(index + degree + 1) >= knots.size()) {
        return 0.0;
    }
    if (degree == 0) {
        const double left = knots[static_cast<std::size_t>(index)];
        const double right = knots[static_cast<std::size_t>(index) + 1u];
        if ((parameter >= left && parameter < right) ||
            (parameter == knots.back() && right == parameter)) {
            return 1.0;
        }
        return 0.0;
    }

    double value = 0.0;
    const double leftDenominator =
        knots[static_cast<std::size_t>(index + degree)] -
        knots[static_cast<std::size_t>(index)];
    if (leftDenominator > 0.0) {
        value += (parameter - knots[static_cast<std::size_t>(index)]) /
                 leftDenominator * basisValue(index, degree - 1, parameter, knots);
    }
    const double rightDenominator =
        knots[static_cast<std::size_t>(index + degree + 1)] -
        knots[static_cast<std::size_t>(index + 1)];
    if (rightDenominator > 0.0) {
        value +=
            (knots[static_cast<std::size_t>(index + degree + 1)] - parameter) /
            rightDenominator *
            basisValue(index + 1, degree - 1, parameter, knots);
    }
    return value;
}

double basisDerivative1(int index,
                        int degree,
                        double parameter,
                        const std::vector<double>& knots) {
    if (degree <= 0) {
        return 0.0;
    }
    double derivative = 0.0;
    const double leftDenominator =
        knots[static_cast<std::size_t>(index + degree)] -
        knots[static_cast<std::size_t>(index)];
    if (leftDenominator > 0.0) {
        derivative += static_cast<double>(degree) *
                      basisValue(index, degree - 1, parameter, knots) /
                      leftDenominator;
    }
    const double rightDenominator =
        knots[static_cast<std::size_t>(index + degree + 1)] -
        knots[static_cast<std::size_t>(index + 1)];
    if (rightDenominator > 0.0) {
        derivative -= static_cast<double>(degree) *
                      basisValue(index + 1, degree - 1, parameter, knots) /
                      rightDenominator;
    }
    return derivative;
}

std::vector<Vec4> insertedControlPoints(
    int degree,
    double knot,
    const std::vector<double>& knots,
    const std::vector<Vec4>& controlPoints) {
    if (controlPoints.empty()) {
        return {};
    }
    const int n = static_cast<int>(controlPoints.size()) - 1;
    const int k = findSpan(degree, knots, controlPoints.size(), knot);
    std::vector<Vec4> inserted(static_cast<std::size_t>(n) + 2u);

    for (int i = 0; i <= k - degree; ++i) {
        inserted[static_cast<std::size_t>(i)] =
            controlPoints[static_cast<std::size_t>(i)];
    }
    for (int i = k - degree + 1; i <= k; ++i) {
        const double denominator =
            knots[static_cast<std::size_t>(i + degree)] -
            knots[static_cast<std::size_t>(i)];
        const double alpha =
            denominator > 0.0
                ? (knot - knots[static_cast<std::size_t>(i)]) / denominator
                : 0.0;
        inserted[static_cast<std::size_t>(i)] =
            controlPoints[static_cast<std::size_t>(i)] * alpha +
            controlPoints[static_cast<std::size_t>(i) - 1u] * (1.0 - alpha);
    }
    for (int i = k + 1; i <= n + 1; ++i) {
        inserted[static_cast<std::size_t>(i)] =
            controlPoints[static_cast<std::size_t>(i) - 1u];
    }
    return inserted;
}

void insertKnot(int degree,
                double knot,
                std::vector<double>& knots,
                std::vector<Vec4>& controlPoints) {
    const int k = findSpan(degree, knots, controlPoints.size(), knot);
    controlPoints = insertedControlPoints(degree, knot, knots, controlPoints);
    knots.insert(knots.begin() + k + 1, knot);
}

Vec3 dehomogenize(const Vec4& point) {
    if (point.w == 0.0) {
        return {point.x, point.y, point.z};
    }
    return {point.x / point.w, point.y / point.w, point.z / point.w};
}

std::vector<double> bernstein(int degree, double parameter) {
    std::vector<double> values(static_cast<std::size_t>(degree) + 1u, 0.0);
    if (degree < 0) {
        return values;
    }
    parameter = clamp01(parameter);
    if (parameter == 0.0) {
        values[0] = 1.0;
        return values;
    }
    if (parameter == 1.0) {
        values[static_cast<std::size_t>(degree)] = 1.0;
        return values;
    }
    double binomial = 1.0;
    for (int i = 0; i <= degree; ++i) {
        values[static_cast<std::size_t>(i)] =
            binomial * std::pow(parameter, i) *
            std::pow(1.0 - parameter, degree - i);
        binomial *= static_cast<double>(degree - i) /
                    static_cast<double>(i + 1);
    }
    return values;
}

Aabb BezierPatch::bounds() const {
    Aabb box;
    for (const Vec4& homogeneous : controlPoints) {
        box.include(dehomogenize(homogeneous));
    }
    return box;
}

namespace {

void splitPatchU(const BezierPatch& patch,
                 double fraction,
                 BezierPatch& left,
                 BezierPatch& right) {
    left = patch;
    right = patch;
    left.u1 = patch.u0 + (patch.u1 - patch.u0) * fraction;
    right.u0 = left.u1;
    const std::size_t rows = patch.countU();
    const std::size_t columns = patch.countV();
    left.controlPoints.assign(rows * columns, Vec4{});
    right.controlPoints.assign(rows * columns, Vec4{});

    std::vector<std::vector<Vec4>> levels(rows);
    for (std::size_t j = 0; j < columns; ++j) {
        levels[0].resize(rows);
        for (std::size_t i = 0; i < rows; ++i) {
            levels[0][i] = patch.at(i, j);
        }
        for (std::size_t level = 1; level < rows; ++level) {
            levels[level].resize(rows - level);
            for (std::size_t i = 0; i < rows - level; ++i) {
                levels[level][i] =
                    lerp(levels[level - 1][i], levels[level - 1][i + 1], fraction);
            }
        }
        for (std::size_t i = 0; i < rows; ++i) {
            left.at(i, j) = levels[i][0];
            right.at(i, j) = levels[rows - 1u - i][i];
        }
    }
}

void splitPatchV(const BezierPatch& patch,
                 double fraction,
                 BezierPatch& left,
                 BezierPatch& right) {
    left = patch;
    right = patch;
    left.v1 = patch.v0 + (patch.v1 - patch.v0) * fraction;
    right.v0 = left.v1;
    const std::size_t rows = patch.countU();
    const std::size_t columns = patch.countV();
    left.controlPoints.assign(rows * columns, Vec4{});
    right.controlPoints.assign(rows * columns, Vec4{});

    std::vector<std::vector<Vec4>> levels(columns);
    for (std::size_t i = 0; i < rows; ++i) {
        levels[0].resize(columns);
        for (std::size_t j = 0; j < columns; ++j) {
            levels[0][j] = patch.at(i, j);
        }
        for (std::size_t level = 1; level < columns; ++level) {
            levels[level].resize(columns - level);
            for (std::size_t j = 0; j < columns - level; ++j) {
                levels[level][j] =
                    lerp(levels[level - 1][j], levels[level - 1][j + 1], fraction);
            }
        }
        for (std::size_t j = 0; j < columns; ++j) {
            left.at(i, j) = levels[j][0];
            right.at(i, j) = levels[columns - 1u - j][j];
        }
    }
}

}  // namespace

BezierPatch splitBezierU(const BezierPatch& patch,
                         double fraction,
                         BezierPatch& right) {
    BezierPatch left;
    splitPatchU(patch, fraction, left, right);
    return left;
}

BezierPatch splitBezierV(const BezierPatch& patch,
                         double fraction,
                         BezierPatch& right) {
    BezierPatch left;
    splitPatchV(patch, fraction, left, right);
    return left;
}

Vec3 Curve::evaluate(double parameter) const {
    const double begin = domainBegin();
    const double end = domainEnd();
    parameter = std::max(begin, std::min(end, parameter));
    const int span = findSpan(degree, knots, controlPoints.size(), parameter);
    Vec4 homogeneous;
    for (int i = 0; i <= degree; ++i) {
        const int index = span - degree + i;
        const double basis =
            basisValue(index, degree, parameter, knots);
        homogeneous = homogeneous +
                      controlPoints[static_cast<std::size_t>(index)] * basis;
    }
    return dehomogenize(homogeneous);
}

Vec3 Curve::derivative(double parameter) const {
    const double begin = domainBegin();
    const double end = domainEnd();
    parameter = std::max(begin, std::min(end, parameter));
    const int span = findSpan(degree, knots, controlPoints.size(), parameter);
    Vec4 numerator;
    Vec4 numeratorDerivative;
    for (int i = 0; i <= degree; ++i) {
        const int index = span - degree + i;
        const double basis =
            basisValue(index, degree, parameter, knots);
        const double derivative =
            basisDerivative1(index, degree, parameter, knots);
        numerator = numerator +
                    controlPoints[static_cast<std::size_t>(index)] * basis;
        numeratorDerivative =
            numeratorDerivative +
            controlPoints[static_cast<std::size_t>(index)] * derivative;
    }
    const Vec3 point = dehomogenize(numerator);
    const Vec3 derivativePoint{numeratorDerivative.x,
                               numeratorDerivative.y,
                               numeratorDerivative.z};
    return (derivativePoint - point * numeratorDerivative.w) / numerator.w;
}

Vec3 Curve::secondDerivative(double parameter) const {
    const double begin = domainBegin();
    const double end = domainEnd();
    const double step = std::max(1e-7, (end - begin) * 1e-6);
    const double left = std::max(begin, parameter - step);
    const double right = std::min(end, parameter + step);
    if (right <= left) {
        return {};
    }
    return (derivative(right) - derivative(left)) / (right - left);
}

}  // namespace freesurface::detail
