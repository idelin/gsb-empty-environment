#include "freesurface/intersection.hpp"

#include "internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numeric>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace freesurface {
namespace {

using detail::Aabb;
using detail::BezierPatch;
using detail::Curve;
using detail::Vec4;
using Params = std::array<double, 4>;

constexpr double kTwoPi = 6.283185307179586476925286766559;

struct ParamDomain {
    std::array<double, 4> lower{};
    std::array<double, 4> upper{};
    std::array<double, 4> width{};

    static ParamDomain fromSurfaces(const NurbsSurface& a,
                                    const NurbsSurface& b) {
        ParamDomain domain;
        domain.lower[0] = a.knotsU[static_cast<std::size_t>(a.degreeU)];
        domain.upper[0] =
            a.knotsU[a.knotsU.size() - static_cast<std::size_t>(a.degreeU) - 1u];
        domain.lower[1] = a.knotsV[static_cast<std::size_t>(a.degreeV)];
        domain.upper[1] =
            a.knotsV[a.knotsV.size() - static_cast<std::size_t>(a.degreeV) - 1u];
        domain.lower[2] = b.knotsU[static_cast<std::size_t>(b.degreeU)];
        domain.upper[2] =
            b.knotsU[b.knotsU.size() - static_cast<std::size_t>(b.degreeU) - 1u];
        domain.lower[3] = b.knotsV[static_cast<std::size_t>(b.degreeV)];
        domain.upper[3] =
            b.knotsV[b.knotsV.size() - static_cast<std::size_t>(b.degreeV) - 1u];
        for (std::size_t i = 0; i < 4; ++i) {
            domain.width[i] = domain.upper[i] - domain.lower[i];
        }
        return domain;
    }

    Params toNormalized(const Params& x) const {
        Params y{};
        for (std::size_t i = 0; i < 4; ++i) {
            y[i] = (x[i] - lower[i]) / width[i];
        }
        return y;
    }

    Params toActual(const Params& y) const {
        Params x{};
        for (std::size_t i = 0; i < 4; ++i) {
            x[i] = lower[i] + y[i] * width[i];
        }
        return x;
    }
};

struct EvalState {
    Vec3 difference;
    std::array<Vec3, 4> normalizedColumns;
    SurfaceDerivatives a;
    SurfaceDerivatives b;
    double residual = 0.0;
};

EvalState evaluateState(const NurbsSurface& surfaceA,
                        const NurbsSurface& surfaceB,
                        const ParamDomain& domain,
                        const Params& normalized) {
    const Params actual = domain.toActual(normalized);
    EvalState state;
    state.a = surfaceA.evaluateDerivatives(actual[0], actual[1]);
    state.b = surfaceB.evaluateDerivatives(actual[2], actual[3]);
    state.difference = state.a.point - state.b.point;
    state.residual = norm(state.difference);
    state.normalizedColumns[0] = state.a.du * domain.width[0];
    state.normalizedColumns[1] = state.a.dv * domain.width[1];
    state.normalizedColumns[2] = state.b.du * (-domain.width[2]);
    state.normalizedColumns[3] = state.b.dv * (-domain.width[3]);
    return state;
}

bool solveLinearSystem(std::vector<std::vector<double>> matrix,
                       std::vector<double> rhs,
                       std::vector<double>& solution) {
    const std::size_t n = rhs.size();
    solution.assign(n, 0.0);
    if (n == 0 || matrix.size() != n) {
        return false;
    }
    double maximum = 0.0;
    for (const auto& row : matrix) {
        for (double value : row) {
            maximum = std::max(maximum, std::abs(value));
        }
    }
    if (!(maximum > 0.0) || !std::isfinite(maximum)) {
        return false;
    }
    const double pivotFloor = maximum * 1e-15;

    for (std::size_t column = 0; column < n; ++column) {
        std::size_t pivot = column;
        double pivotValue = std::abs(matrix[column][column]);
        for (std::size_t row = column + 1; row < n; ++row) {
            const double candidate = std::abs(matrix[row][column]);
            if (candidate > pivotValue) {
                pivotValue = candidate;
                pivot = row;
            }
        }
        if (!(pivotValue > pivotFloor) || !std::isfinite(pivotValue)) {
            return false;
        }
        if (pivot != column) {
            std::swap(matrix[pivot], matrix[column]);
            std::swap(rhs[pivot], rhs[column]);
        }
        const double diagonal = matrix[column][column];
        for (std::size_t row = column + 1; row < n; ++row) {
            const double factor = matrix[row][column] / diagonal;
            if (factor == 0.0) {
                continue;
            }
            matrix[row][column] = 0.0;
            for (std::size_t j = column + 1; j < n; ++j) {
                matrix[row][j] -= factor * matrix[column][j];
            }
            rhs[row] -= factor * rhs[column];
        }
    }

    for (std::size_t reverseIndex = n; reverseIndex-- > 0;) {
        double value = rhs[reverseIndex];
        for (std::size_t j = reverseIndex + 1; j < n; ++j) {
            value -= matrix[reverseIndex][j] * solution[j];
        }
        solution[reverseIndex] = value / matrix[reverseIndex][reverseIndex];
        if (!std::isfinite(solution[reverseIndex])) {
            return false;
        }
    }
    return true;
}

struct RefineOutcome {
    bool ok = false;
    double residual = std::numeric_limits<double>::infinity();
    int iterations = 0;
};

RefineOutcome refinePoint(const NurbsSurface& surfaceA,
                          const NurbsSurface& surfaceB,
                          const ParamDomain& domain,
                          Params& normalized,
                          unsigned fixedMask,
                          const IntersectionOptions& options,
                          int maximumIterations,
                          bool clampToDomain) {
    RefineOutcome outcome;
    const double target =
        std::max(1e-14, options.geometryTolerance * 0.04);
    const double accept =
        std::max(target, options.geometryTolerance * 0.85);

    std::array<int, 4> freeIndices{};
    int freeCount = 0;
    for (int i = 0; i < 4; ++i) {
        if ((fixedMask & (1u << i)) == 0u) {
            freeIndices[static_cast<std::size_t>(freeCount++)] = i;
        }
    }

    double lambdaScale = 0.0;
    for (int iteration = 0; iteration < maximumIterations; ++iteration) {
        outcome.iterations = iteration + 1;
        if (clampToDomain) {
            for (std::size_t i = 0; i < 4; ++i) {
                if ((fixedMask & (1u << i)) == 0u) {
                    normalized[i] = detail::clamp01(normalized[i]);
                }
            }
        }
        const EvalState state =
            evaluateState(surfaceA, surfaceB, domain, normalized);
        outcome.residual = state.residual;
        if (state.residual <= target) {
            outcome.ok = true;
            return outcome;
        }
        if (freeCount == 0) {
            outcome.ok = state.residual <= accept;
            return outcome;
        }

        std::vector<std::vector<double>> normal(
            static_cast<std::size_t>(freeCount),
            std::vector<double>(static_cast<std::size_t>(freeCount), 0.0));
        std::vector<double> rhs(static_cast<std::size_t>(freeCount), 0.0);
        double diagonalMaximum = 0.0;
        for (int row = 0; row < freeCount; ++row) {
            const Vec3& rowVector =
                state.normalizedColumns[static_cast<std::size_t>(
                    freeIndices[static_cast<std::size_t>(row)])];
            rhs[static_cast<std::size_t>(row)] =
                -dot(rowVector, state.difference);
            for (int column = 0; column < freeCount; ++column) {
                const Vec3& columnVector =
                    state.normalizedColumns[static_cast<std::size_t>(
                        freeIndices[static_cast<std::size_t>(column)])];
                const double value = dot(rowVector, columnVector);
                normal[static_cast<std::size_t>(row)]
                      [static_cast<std::size_t>(column)] = value;
                if (row == column) {
                    diagonalMaximum = std::max(diagonalMaximum, std::abs(value));
                }
            }
        }
        if (!(diagonalMaximum > 0.0) || !std::isfinite(diagonalMaximum)) {
            outcome.ok = state.residual <= accept;
            return outcome;
        }
        if (lambdaScale <= 0.0) {
            lambdaScale = std::max(1e-14, diagonalMaximum * 1e-12);
        }

        std::vector<double> step;
        bool solved = false;
        double lambda = lambdaScale;
        for (int attempt = 0; attempt < 12; ++attempt) {
            auto damped = normal;
            for (int i = 0; i < freeCount; ++i) {
                const double diagonal =
                    std::max(1.0, std::abs(
                        normal[static_cast<std::size_t>(i)]
                              [static_cast<std::size_t>(i)]));
                damped[static_cast<std::size_t>(i)]
                      [static_cast<std::size_t>(i)] += lambda * diagonal;
            }
            if (solveLinearSystem(damped, rhs, step)) {
                solved = true;
                break;
            }
            lambda *= 100.0;
        }
        if (!solved) {
            outcome.ok = state.residual <= accept;
            return outcome;
        }

        double maximumStep = 0.0;
        for (double value : step) {
            maximumStep = std::max(maximumStep, std::abs(value));
        }
        if (!std::isfinite(maximumStep) || maximumStep < 1e-16) {
            outcome.ok = state.residual <= accept;
            return outcome;
        }
        if (maximumStep > 0.5) {
            const double scale = 0.5 / maximumStep;
            for (double& value : step) {
                value *= scale;
            }
        }

        bool accepted = false;
        Params candidate = normalized;
        double candidateResidual = state.residual;
        for (int lineSearch = 0; lineSearch < 14; ++lineSearch) {
            const double alpha = std::ldexp(1.0, -lineSearch);
            candidate = normalized;
            for (int i = 0; i < freeCount; ++i) {
                const int index =
                    freeIndices[static_cast<std::size_t>(i)];
                candidate[static_cast<std::size_t>(index)] +=
                    alpha * step[static_cast<std::size_t>(i)];
                if (clampToDomain) {
                    candidate[static_cast<std::size_t>(index)] =
                        detail::clamp01(candidate[static_cast<std::size_t>(index)]);
                }
            }
            const EvalState trial =
                evaluateState(surfaceA, surfaceB, domain, candidate);
            candidateResidual = trial.residual;
            if (std::isfinite(candidateResidual) &&
                (candidateResidual <
                     state.residual * (1.0 - 1e-10) ||
                 candidateResidual <= target)) {
                accepted = true;
                break;
            }
        }
        if (!accepted) {
            if (state.residual <= accept) {
                outcome.ok = true;
                return outcome;
            }
            lambdaScale *= 100.0;
            if (lambdaScale > diagonalMaximum * 1e8) {
                return outcome;
            }
            continue;
        }

        normalized = candidate;
        outcome.residual = candidateResidual;
        lambdaScale = std::max(1e-16, lambdaScale * 0.15);
        if (candidateResidual <= target) {
            outcome.ok = true;
            return outcome;
        }

        double movement = 0.0;
        for (int i = 0; i < freeCount; ++i) {
            movement += std::abs(step[static_cast<std::size_t>(i)]);
        }
        if (movement < options.parameterTolerance * 0.05) {
            outcome.ok = candidateResidual <= accept;
            return outcome;
        }
    }

    outcome.ok = outcome.residual <=
                 std::max(target, options.geometryTolerance * 0.85);
    return outcome;
}

struct Tangent {
    Params direction{};
    double rankMeasure = 0.0;
    bool regular = false;
    Vec3 normalA;
    Vec3 normalB;
};

Tangent computeTangent(const EvalState& state) {
    Tangent tangent;
    tangent.normalA = cross(state.a.du, state.a.dv);
    tangent.normalB = cross(state.b.du, state.b.dv);

    std::array<Vec3, 4> unit = state.normalizedColumns;
    for (Vec3& column : unit) {
        const double length = norm(column);
        if (!(length > 0.0) || !std::isfinite(length)) {
            tangent.rankMeasure = 0.0;
            return tangent;
        }
        column = column / length;
    }

    const Vec3 c1 = cross(unit[2], unit[3]);
    tangent.direction[0] = dot(unit[1], c1);
    tangent.direction[1] = -dot(unit[0], c1);
    tangent.direction[2] =
        dot(unit[0], cross(unit[1], unit[3]));
    tangent.direction[3] =
        -dot(unit[0], cross(unit[1], unit[2]));

    double squared = 0.0;
    for (double value : tangent.direction) {
        squared += value * value;
    }
    tangent.rankMeasure = std::sqrt(squared);
    if (tangent.rankMeasure > 1e-10) {
        for (double& value : tangent.direction) {
            value /= tangent.rankMeasure;
        }
        tangent.regular = tangent.rankMeasure > 1e-6;
    }
    return tangent;
}

double distanceSquared(const Params& a, const Params& b) {
    double value = 0.0;
    for (std::size_t i = 0; i < 4; ++i) {
        const double difference = a[i] - b[i];
        value += difference * difference;
    }
    return value;
}

double dot(const Params& a, const Params& b) {
    double value = 0.0;
    for (std::size_t i = 0; i < 4; ++i) {
        value += a[i] * b[i];
    }
    return value;
}

double pointSegmentDistance(const Params& point,
                            const Params& start,
                            const Params& end) {
    Params direction{};
    Params offset{};
    double lengthSquared = 0.0;
    double projection = 0.0;
    for (std::size_t i = 0; i < 4; ++i) {
        direction[i] = end[i] - start[i];
        offset[i] = point[i] - start[i];
        lengthSquared += direction[i] * direction[i];
        projection += offset[i] * direction[i];
    }
    double parameter = 0.0;
    if (lengthSquared > 0.0) {
        parameter = detail::clamp01(projection / lengthSquared);
    }
    double squared = 0.0;
    for (std::size_t i = 0; i < 4; ++i) {
        const double difference =
            point[i] - (start[i] + parameter * direction[i]);
        squared += difference * difference;
    }
    return std::sqrt(squared);
}

unsigned boundaryMaskFor(const Params& normalized,
                         double tolerance = 1e-8) {
    static constexpr std::array<unsigned, 4> baseBits{
        BoundaryAU0, BoundaryAV0, BoundaryBU0, BoundaryBV0};
    unsigned mask = BoundaryNone;
    for (std::size_t i = 0; i < 4; ++i) {
        if (normalized[i] <= tolerance) {
            mask |= baseBits[i];
        }
        if (normalized[i] >= 1.0 - tolerance) {
            mask |= baseBits[i] << 1u;
        }
    }
    return mask;
}

struct RootPoint {
    Params normalized{};
    Vec3 pointA;
    Vec3 pointB;
    double residual = 0.0;
};

RootPoint makeRootPoint(const NurbsSurface& surfaceA,
                        const NurbsSurface& surfaceB,
                        const ParamDomain& domain,
                        const Params& normalized) {
    const Params actual = domain.toActual(normalized);
    RootPoint root;
    root.normalized = normalized;
    root.pointA = surfaceA.evaluate(actual[0], actual[1]);
    root.pointB = surfaceB.evaluate(actual[2], actual[3]);
    root.residual = norm(root.pointA - root.pointB);
    return root;
}

IntersectionPoint makeIntersectionPoint(const NurbsSurface& surfaceA,
                                        const NurbsSurface& surfaceB,
                                        const ParamDomain& domain,
                                        const Params& normalized) {
    const Params actual = domain.toActual(normalized);
    const Vec3 pointA = surfaceA.evaluate(actual[0], actual[1]);
    const Vec3 pointB = surfaceB.evaluate(actual[2], actual[3]);
    IntersectionPoint point;
    point.point = (pointA + pointB) * 0.5;
    point.uvA = Vec2(actual[0], actual[1]);
    point.uvB = Vec2(actual[2], actual[3]);
    point.residual = norm(pointA - pointB);
    return point;
}

struct HomogeneousNet {
    int degreeU = 0;
    int degreeV = 0;
    std::vector<double> knotsU;
    std::vector<double> knotsV;
    std::vector<Vec4> controlPoints;
    std::size_t countU = 0;
    std::size_t countV = 0;

    Vec4& at(std::size_t i, std::size_t j) {
        return controlPoints[i * countV + j];
    }
    const Vec4& at(std::size_t i, std::size_t j) const {
        return controlPoints[i * countV + j];
    }
};

std::size_t knotMultiplicity(const std::vector<double>& knots, double value) {
    const auto lower =
        std::lower_bound(knots.begin(), knots.end(), value);
    const auto upper =
        std::upper_bound(lower, knots.end(), value);
    return static_cast<std::size_t>(std::distance(lower, upper));
}

void insertKnotU(HomogeneousNet& net, double value) {
    const std::size_t oldCountU = net.countU;
    const std::size_t oldCountV = net.countV;
    const std::vector<double> oldKnots = net.knotsU;
    std::vector<Vec4> updated((oldCountU + 1u) * oldCountV);
    std::vector<Vec4> column(oldCountU);
    for (std::size_t j = 0; j < oldCountV; ++j) {
        for (std::size_t i = 0; i < oldCountU; ++i) {
            column[i] = net.at(i, j);
        }
        const std::vector<Vec4> inserted =
            detail::insertedControlPoints(
                net.degreeU, value, oldKnots, column);
        for (std::size_t i = 0; i < inserted.size(); ++i) {
            updated[i * oldCountV + j] = inserted[i];
        }
    }
    const int span = detail::findSpan(
        net.degreeU, oldKnots, oldCountU, value);
    net.knotsU.insert(net.knotsU.begin() + span + 1, value);
    net.controlPoints.swap(updated);
    net.countU = oldCountU + 1u;
}

void insertKnotV(HomogeneousNet& net, double value) {
    const std::size_t oldCountU = net.countU;
    const std::size_t oldCountV = net.countV;
    const std::vector<double> oldKnots = net.knotsV;
    std::vector<Vec4> updated(oldCountU * (oldCountV + 1u));
    std::vector<Vec4> row(oldCountV);
    for (std::size_t i = 0; i < oldCountU; ++i) {
        for (std::size_t j = 0; j < oldCountV; ++j) {
            row[j] = net.at(i, j);
        }
        const std::vector<Vec4> inserted =
            detail::insertedControlPoints(
                net.degreeV, value, oldKnots, row);
        for (std::size_t j = 0; j < inserted.size(); ++j) {
            updated[i * (oldCountV + 1u) + j] = inserted[j];
        }
    }
    const int span = detail::findSpan(
        net.degreeV, oldKnots, oldCountV, value);
    net.knotsV.insert(net.knotsV.begin() + span + 1, value);
    net.controlPoints.swap(updated);
    net.countV = oldCountV + 1u;
}

void refineKnotVector(HomogeneousNet& net, bool alongU) {
    const int degree = alongU ? net.degreeU : net.degreeV;
    std::vector<double> knots =
        alongU ? net.knotsU : net.knotsV;
    const std::size_t controlCount = alongU ? net.countU : net.countV;
    const double begin = knots[static_cast<std::size_t>(degree)];
    const double end =
        knots[knots.size() - static_cast<std::size_t>(degree) - 1u];

    std::vector<double> interior;
    for (double value : knots) {
        if (value > begin && value < end &&
            (interior.empty() || value != interior.back())) {
            interior.push_back(value);
        }
    }
    for (double value : interior) {
        while (knotMultiplicity(
                   alongU ? net.knotsU : net.knotsV, value) <
               static_cast<std::size_t>(degree)) {
            if (alongU) {
                insertKnotU(net, value);
            } else {
                insertKnotV(net, value);
            }
            if ((alongU ? net.countU : net.countV) > controlCount * 64u + 1024u) {
                break;
            }
        }
    }
    for (double value : {begin, end}) {
        while (knotMultiplicity(
                   alongU ? net.knotsU : net.knotsV, value) <
               static_cast<std::size_t>(degree) + 1u) {
            if (alongU) {
                insertKnotU(net, value);
            } else {
                insertKnotV(net, value);
            }
            if ((alongU ? net.countU : net.countV) > controlCount * 64u + 1024u) {
                break;
            }
        }
    }
}

struct BezierDecomposition {
    std::vector<BezierPatch> patches;
    HomogeneousNet net;
    Aabb bounds;
};

BezierDecomposition decompose(const NurbsSurface& surface) {
    BezierDecomposition result;
    result.net.degreeU = surface.degreeU;
    result.net.degreeV = surface.degreeV;
    result.net.knotsU = surface.knotsU;
    result.net.knotsV = surface.knotsV;
    result.net.countU = surface.countU();
    result.net.countV = surface.countV();
    result.net.controlPoints.resize(surface.controlPoints.size());
    for (std::size_t i = 0; i < surface.controlPoints.size(); ++i) {
        const Vec3& point = surface.controlPoints[i];
        const double weight = surface.weights[i];
        result.net.controlPoints[i] =
            {point.x * weight, point.y * weight, point.z * weight, weight};
    }

    refineKnotVector(result.net, true);
    refineKnotVector(result.net, false);

    const int p = result.net.degreeU;
    const int q = result.net.degreeV;
    for (std::size_t i = static_cast<std::size_t>(p);
         i < result.net.countU;
         ++i) {
        if (!(result.net.knotsU[i] < result.net.knotsU[i + 1u])) {
            continue;
        }
        for (std::size_t j = static_cast<std::size_t>(q);
             j < result.net.countV;
             ++j) {
            if (!(result.net.knotsV[j] < result.net.knotsV[j + 1u])) {
                continue;
            }
            BezierPatch patch;
            patch.degreeU = p;
            patch.degreeV = q;
            patch.u0 = result.net.knotsU[i];
            patch.u1 = result.net.knotsU[i + 1u];
            patch.v0 = result.net.knotsV[j];
            patch.v1 = result.net.knotsV[j + 1u];
            patch.controlPoints.resize(
                (static_cast<std::size_t>(p) + 1u) *
                (static_cast<std::size_t>(q) + 1u));
            for (std::size_t iu = 0; iu <= static_cast<std::size_t>(p); ++iu) {
                for (std::size_t iv = 0;
                     iv <= static_cast<std::size_t>(q);
                     ++iv) {
                    patch.at(iu, iv) =
                        result.net.at(i - static_cast<std::size_t>(p) + iu,
                                      j - static_cast<std::size_t>(q) + iv);
                }
            }
            result.bounds.include(patch.bounds().minimum);
            result.bounds.include(patch.bounds().maximum);
            result.patches.push_back(std::move(patch));
        }
    }
    return result;
}

Curve boundaryCurve(const HomogeneousNet& net,
                    int axis,
                    bool upper) {
    Curve curve;
    if (axis == 0) {
        curve.degree = net.degreeV;
        curve.knots = net.knotsV;
        const std::size_t row = upper ? net.countU - 1u : 0u;
        curve.controlPoints.resize(net.countV);
        for (std::size_t j = 0; j < net.countV; ++j) {
            curve.controlPoints[j] = net.at(row, j);
        }
    } else {
        curve.degree = net.degreeU;
        curve.knots = net.knotsU;
        const std::size_t column = upper ? net.countV - 1u : 0u;
        curve.controlPoints.resize(net.countU);
        for (std::size_t i = 0; i < net.countU; ++i) {
            curve.controlPoints[i] = net.at(i, column);
        }
    }
    return curve;
}

struct CurveProjection {
    double parameter = 0.0;
    double distance = std::numeric_limits<double>::infinity();
};

double squaredDistance(const Vec3& a, const Vec3& b) {
    return normSquared(a - b);
}

CurveProjection projectToCurve(const Curve& curve,
                               const Vec3& point,
                               double initialParameter) {
    const double begin = curve.domainBegin();
    const double end = curve.domainEnd();
    double parameter = std::max(begin, std::min(end, initialParameter));
    double bestSquared = squaredDistance(curve.evaluate(parameter), point);

    for (int iteration = 0; iteration < 60; ++iteration) {
        const Vec3 value = curve.evaluate(parameter);
        const Vec3 first = curve.derivative(parameter);
        const Vec3 second = curve.secondDerivative(parameter);
        const Vec3 offset = value - point;
        const double numerator = dot(first, offset);
        const double denominator = dot(first, first) + dot(second, offset);
        if (!(std::abs(denominator) > 1e-30) ||
            !std::isfinite(denominator)) {
            break;
        }
        double step = -numerator / denominator;
        if (!std::isfinite(step)) {
            break;
        }
        const double range = end - begin;
        step = std::max(-range, std::min(range, step));

        bool improved = false;
        double acceptedParameter = parameter;
        double acceptedSquared = bestSquared;
        for (int lineSearch = 0; lineSearch < 20; ++lineSearch) {
            const double alpha = std::ldexp(1.0, -lineSearch);
            const double candidate =
                std::max(begin, std::min(end, parameter + alpha * step));
            const double candidateSquared =
                squaredDistance(curve.evaluate(candidate), point);
            if (candidateSquared < acceptedSquared) {
                acceptedSquared = candidateSquared;
                acceptedParameter = candidate;
                improved = true;
                break;
            }
        }
        if (!improved) {
            break;
        }
        parameter = acceptedParameter;
        bestSquared = acceptedSquared;
        if (bestSquared < 1e-30) {
            break;
        }
    }
    return {parameter, std::sqrt(std::max(0.0, bestSquared))};
}

CurveProjection closestPointOnCurve(const Curve& curve,
                                    const Vec3& point,
                                    int coarseSamples = 33) {
    const double begin = curve.domainBegin();
    const double end = curve.domainEnd();
    double bestParameter = begin;
    double bestSquared = std::numeric_limits<double>::infinity();
    for (int i = 0; i < coarseSamples; ++i) {
        const double fraction =
            static_cast<double>(i) / static_cast<double>(coarseSamples - 1);
        const double parameter = begin + (end - begin) * fraction;
        const double squared =
            squaredDistance(curve.evaluate(parameter), point);
        if (squared < bestSquared) {
            bestSquared = squared;
            bestParameter = parameter;
        }
    }
    return projectToCurve(curve, point, bestParameter);
}

struct EdgeRef {
    int axis = 0;
    bool upper = false;
    Curve curve;
};

std::vector<IntersectionBranch> detectBoundaryOverlaps(
    const BezierDecomposition& decompositionA,
    const BezierDecomposition& decompositionB,
    const IntersectionOptions& options) {
    std::vector<IntersectionBranch> branches;
    if (!options.detectBoundaryOverlaps) {
        return branches;
    }

    std::array<EdgeRef, 4> edgesA{{
        {0, false, boundaryCurve(decompositionA.net, 0, false)},
        {0, true, boundaryCurve(decompositionA.net, 0, true)},
        {1, false, boundaryCurve(decompositionA.net, 1, false)},
        {1, true, boundaryCurve(decompositionA.net, 1, true)},
    }};
    std::array<EdgeRef, 4> edgesB{{
        {0, false, boundaryCurve(decompositionB.net, 0, false)},
        {0, true, boundaryCurve(decompositionB.net, 0, true)},
        {1, false, boundaryCurve(decompositionB.net, 1, false)},
        {1, true, boundaryCurve(decompositionB.net, 1, true)},
    }};

    const double overlapTolerance =
        std::max(1e-13, options.geometryTolerance * 0.4);
    constexpr int sampleCount = 65;

    for (const EdgeRef& edgeA : edgesA) {
        for (const EdgeRef& edgeB : edgesB) {
            const double beginA = edgeA.curve.domainBegin();
            const double endA = edgeA.curve.domainEnd();

            std::array<bool, sampleCount> hit{};
            std::array<double, sampleCount> parameterB{};
            std::array<Vec3, sampleCount> pointA{};
            std::array<Vec3, sampleCount> pointB{};

            for (int i = 0; i < sampleCount; ++i) {
                const double fraction =
                    static_cast<double>(i) /
                    static_cast<double>(sampleCount - 1);
                const double parameterA = beginA + (endA - beginA) * fraction;
                pointA[static_cast<std::size_t>(i)] =
                    edgeA.curve.evaluate(parameterA);
                const CurveProjection projection =
                    closestPointOnCurve(edgeB.curve,
                                        pointA[static_cast<std::size_t>(i)]);
                parameterB[static_cast<std::size_t>(i)] =
                    projection.parameter;
                pointB[static_cast<std::size_t>(i)] =
                    edgeB.curve.evaluate(projection.parameter);
                hit[static_cast<std::size_t>(i)] =
                    projection.distance <= overlapTolerance;
            }

            int i = 0;
            while (i < sampleCount) {
                if (!hit[static_cast<std::size_t>(i)]) {
                    ++i;
                    continue;
                }
                const int runStart = i;
                while (i < sampleCount &&
                       hit[static_cast<std::size_t>(i)]) {
                    ++i;
                }
                const int runEnd = i - 1;
                if (runEnd - runStart + 1 < 2) {
                    continue;
                }

                auto parameterAt = [&](double fraction) {
                    return beginA + (endA - beginA) * fraction;
                };
                auto evaluateAt = [&](double fraction) {
                    const double parameterA = parameterAt(fraction);
                    const Vec3 a = edgeA.curve.evaluate(parameterA);
                    const CurveProjection projection =
                        closestPointOnCurve(edgeB.curve, a);
                    return std::make_tuple(
                        projection.distance <= overlapTolerance,
                        projection.parameter, a,
                        edgeB.curve.evaluate(projection.parameter));
                };

                double startFraction =
                    static_cast<double>(runStart) /
                    static_cast<double>(sampleCount - 1);
                double endFraction =
                    static_cast<double>(runEnd) /
                    static_cast<double>(sampleCount - 1);

                if (runStart > 0) {
                    double low =
                        static_cast<double>(runStart - 1) /
                        static_cast<double>(sampleCount - 1);
                    double high = startFraction;
                    for (int iteration = 0; iteration < 40; ++iteration) {
                        const double middle = (low + high) * 0.5;
                        if (std::get<0>(evaluateAt(middle))) {
                            high = middle;
                        } else {
                            low = middle;
                        }
                    }
                    startFraction = high;
                }
                if (runEnd < sampleCount - 1) {
                    double low = endFraction;
                    double high =
                        static_cast<double>(runEnd + 1) /
                        static_cast<double>(sampleCount - 1);
                    for (int iteration = 0; iteration < 40; ++iteration) {
                        const double middle = (low + high) * 0.5;
                        if (std::get<0>(evaluateAt(middle))) {
                            low = middle;
                        } else {
                            high = middle;
                        }
                    }
                    endFraction = low;
                }

                IntersectionBranch branch;
                branch.kind = BranchKind::BoundaryOverlap;
                branch.closed = false;
                const int outputSamples =
                    std::max(2, runEnd - runStart + 2);
                for (int index = 0; index < outputSamples; ++index) {
                    const double fraction =
                        startFraction +
                        (endFraction - startFraction) *
                            static_cast<double>(index) /
                            static_cast<double>(outputSamples - 1);
                    const auto evaluated = evaluateAt(fraction);
                    const double parameterA = parameterAt(fraction);
                    const double parameterBValue = std::get<1>(evaluated);
                    const Vec3& a = std::get<2>(evaluated);
                    const Vec3& b = std::get<3>(evaluated);

                    IntersectionPoint point;
                    point.point = (a + b) * 0.5;
                    point.residual = norm(a - b);
                    if (edgeA.axis == 0) {
                        point.uvA = Vec2(
                            edgeA.upper ? decompositionA.net.knotsU.back()
                                        : decompositionA.net.knotsU.front(),
                            parameterA);
                    } else {
                        point.uvA = Vec2(
                            parameterA,
                            edgeA.upper ? decompositionA.net.knotsV.back()
                                        : decompositionA.net.knotsV.front());
                    }
                    if (edgeB.axis == 0) {
                        point.uvB = Vec2(
                            edgeB.upper ? decompositionB.net.knotsU.back()
                                        : decompositionB.net.knotsU.front(),
                            parameterBValue);
                    } else {
                        point.uvB = Vec2(
                            parameterBValue,
                            edgeB.upper ? decompositionB.net.knotsV.back()
                                        : decompositionB.net.knotsV.front());
                    }
                    branch.maxResidual =
                        std::max(branch.maxResidual, point.residual);
                    branch.points.push_back(point);
                }
                if (branch.points.size() < 2u) {
                    continue;
                }
                const unsigned baseA =
                    edgeA.axis == 0
                        ? (edgeA.upper ? BoundaryAU1 : BoundaryAU0)
                        : (edgeA.upper ? BoundaryAV1 : BoundaryAV0);
                const unsigned baseB =
                    edgeB.axis == 0
                        ? (edgeB.upper ? BoundaryBU1 : BoundaryBU0)
                        : (edgeB.upper ? BoundaryBV1 : BoundaryBV0);
                branch.startBoundary = baseA | baseB;
                branch.endBoundary = baseA | baseB;
                if (startFraction <= 0.0) {
                    branch.startBoundary |= edgeA.axis == 0
                                                ? BoundaryAV0
                                                : BoundaryAU0;
                }
                if (endFraction >= 1.0) {
                    branch.endBoundary |= edgeA.axis == 0
                                              ? BoundaryAV1
                                              : BoundaryAU1;
                }
                for (std::size_t index = 1; index < branch.points.size();
                     ++index) {
                    branch.length +=
                        norm(branch.points[index].point -
                             branch.points[index - 1u].point);
                }
                branches.push_back(std::move(branch));
            }
        }
    }
    return branches;
}

struct SeedCollector {
    const NurbsSurface& surfaceA;
    const NurbsSurface& surfaceB;
    const ParamDomain& domain;
    const IntersectionOptions& options;
    double leafSize = 0.0;
    double parameterFloor = 0.0;
    std::vector<RootPoint> roots;
    std::size_t leafCount = 0;
    bool truncated = false;

    void process(const BezierPatch& patchA,
                 const BezierPatch& patchB,
                 int depth) {
        if (truncated) {
            return;
        }
        const Aabb boxA = patchA.bounds();
        const Aabb boxB = patchB.bounds();
        if (!boxA.overlaps(boxB, options.geometryTolerance)) {
            return;
        }

        const double widthA = std::max(patchA.u1 - patchA.u0,
                                       patchA.v1 - patchA.v0);
        const double widthB = std::max(patchB.u1 - patchB.u0,
                                       patchB.v1 - patchB.v0);
        const bool smallEnough =
            std::max(boxA.diagonalLength(), boxB.diagonalLength()) <= leafSize;
        const bool parameterSmallEnough =
            widthA <= parameterFloor && widthB <= parameterFloor;
        if (smallEnough || parameterSmallEnough ||
            depth >= options.maxSubdivisionDepth) {
            addLeaf(patchA, patchB);
            return;
        }

        const double diagonalA = boxA.diagonalLength();
        const double diagonalB = boxB.diagonalLength();
        if (diagonalA >= diagonalB) {
            const double normalizedWidthU =
                (patchA.u1 - patchA.u0) / domain.width[0];
            const double normalizedWidthV =
                (patchA.v1 - patchA.v0) / domain.width[1];
            BezierPatch right;
            if (normalizedWidthU >= normalizedWidthV) {
                BezierPatch left = detail::splitBezierU(patchA, 0.5, right);
                process(left, patchB, depth + 1);
                process(right, patchB, depth + 1);
            } else {
                BezierPatch left = detail::splitBezierV(patchA, 0.5, right);
                process(left, patchB, depth + 1);
                process(right, patchB, depth + 1);
            }
        } else {
            const double normalizedWidthU =
                (patchB.u1 - patchB.u0) / domain.width[2];
            const double normalizedWidthV =
                (patchB.v1 - patchB.v0) / domain.width[3];
            BezierPatch right;
            if (normalizedWidthU >= normalizedWidthV) {
                BezierPatch left = detail::splitBezierU(patchB, 0.5, right);
                process(patchA, left, depth + 1);
                process(patchA, right, depth + 1);
            } else {
                BezierPatch left = detail::splitBezierV(patchB, 0.5, right);
                process(patchA, left, depth + 1);
                process(patchA, right, depth + 1);
            }
        }
    }

    void addLeaf(const BezierPatch& patchA, const BezierPatch& patchB) {
        ++leafCount;
        if (leafCount > options.maxLeafCells) {
            truncated = true;
            return;
        }
        Params actual{};
        actual[0] = (patchA.u0 + patchA.u1) * 0.5;
        actual[1] = (patchA.v0 + patchA.v1) * 0.5;
        actual[2] = (patchB.u0 + patchB.u1) * 0.5;
        actual[3] = (patchB.v0 + patchB.v1) * 0.5;
        Params normalized = domain.toNormalized(actual);
        const Params cellCenter = normalized;

        RefineOutcome outcome = refinePoint(
            surfaceA, surfaceB, domain, normalized, 0u, options,
            options.newtonIterations, true);
        if (!outcome.ok) {
            return;
        }
        double extent = 0.0;
        extent = std::max(extent,
                          (patchA.u1 - patchA.u0) / domain.width[0]);
        extent = std::max(extent,
                          (patchA.v1 - patchA.v0) / domain.width[1]);
        extent = std::max(extent,
                          (patchB.u1 - patchB.u0) / domain.width[2]);
        extent = std::max(extent,
                          (patchB.v1 - patchB.v0) / domain.width[3]);
        const double gate = std::max(0.03, extent * 5.0);
        if (std::sqrt(distanceSquared(normalized, cellCenter)) > gate) {
            return;
        }
        for (double value : normalized) {
            if (value < -1e-9 || value > 1.0 + 1e-9) {
                return;
            }
        }
        RootPoint root = makeRootPoint(
            surfaceA, surfaceB, domain, normalized);
        if (!(root.residual <= options.geometryTolerance)) {
            return;
        }
        roots.push_back(root);
    }
};

struct DirectTraceResult {
    std::vector<RootPoint> points;
    bool closed = false;
    bool hitBoundary = false;
    bool singular = false;
    bool incomplete = false;
    unsigned boundaryMask = BoundaryNone;
};

bool findBoundaryEndpoint(const NurbsSurface& surfaceA,
                          const NurbsSurface& surfaceB,
                          const ParamDomain& domain,
                          const Params& current,
                          const Params& predicted,
                          const IntersectionOptions& options,
                          Params& endpoint,
                          unsigned& mask) {
    double fraction = 2.0;
    int crossingIndex = -1;
    for (int i = 0; i < 4; ++i) {
        if (predicted[static_cast<std::size_t>(i)] < 0.0) {
            const double candidate =
                (0.0 - current[static_cast<std::size_t>(i)]) /
                (predicted[static_cast<std::size_t>(i)] -
                 current[static_cast<std::size_t>(i)]);
            if (candidate >= 0.0 && candidate < fraction) {
                fraction = candidate;
                crossingIndex = i;
            }
        } else if (predicted[static_cast<std::size_t>(i)] > 1.0) {
            const double candidate =
                (1.0 - current[static_cast<std::size_t>(i)]) /
                (predicted[static_cast<std::size_t>(i)] -
                 current[static_cast<std::size_t>(i)]);
            if (candidate >= 0.0 && candidate < fraction) {
                fraction = candidate;
                crossingIndex = i;
            }
        }
    }
    if (crossingIndex < 0 || fraction > 1.0) {
        return false;
    }

    endpoint = current;
    for (std::size_t i = 0; i < 4; ++i) {
        endpoint[i] =
            current[i] + fraction * (predicted[i] - current[i]);
        endpoint[i] = detail::clamp01(endpoint[i]);
    }
    mask = 0u;
    for (std::size_t i = 0; i < 4; ++i) {
        if (endpoint[i] <= 1e-11) {
            mask |= 1u << i;
        } else if (endpoint[i] >= 1.0 - 1e-11) {
            mask |= 1u << i;
        }
    }
    mask |= 1u << crossingIndex;

    Params corrected = endpoint;
    RefineOutcome outcome = refinePoint(
        surfaceA, surfaceB, domain, corrected, mask, options,
        options.newtonIterations, true);
    if (!outcome.ok ||
        outcome.residual > options.geometryTolerance) {
        return false;
    }
    for (std::size_t i = 0; i < 4; ++i) {
        if ((mask & (1u << i)) == 0u &&
            (corrected[i] < -1e-10 || corrected[i] > 1.0 + 1e-10)) {
            return false;
        }
    }
    endpoint = corrected;
    return true;
}

void appendRoot(std::vector<RootPoint>& points, const RootPoint& root) {
    if (!points.empty() &&
        distanceSquared(points.back().normalized, root.normalized) < 1e-20) {
        return;
    }
    points.push_back(root);
}

DirectTraceResult traceDirection(const NurbsSurface& surfaceA,
                                 const NurbsSurface& surfaceB,
                                 const ParamDomain& domain,
                                 const RootPoint& seed,
                                 const Params& seedTangent,
                                 double direction,
                                 const IntersectionOptions& options,
                                 std::size_t& remainingSamples) {
    DirectTraceResult result;
    Params tangent = seedTangent;
    for (double& value : tangent) {
        value *= direction;
    }
    Params current = seed.normalized;
    double step = std::max(options.minTraceStep,
                           std::min(options.traceStep, options.maxTraceStep));
    const double cosineLimit =
        std::cos(options.maxTangentAngleDegrees * kTwoPi / 360.0);
    const double closureDistance =
        std::max(1e-5, options.traceStep * 1.2);

    for (int iteration = 0; iteration < options.maxTraceSteps; ++iteration) {
        Params predicted{};
        bool outside = false;
        for (std::size_t i = 0; i < 4; ++i) {
            predicted[i] = current[i] + step * tangent[i];
            if (predicted[i] < -1e-12 || predicted[i] > 1.0 + 1e-12) {
                outside = true;
            }
        }

        if (outside) {
            Params endpoint{};
            unsigned mask = BoundaryNone;
            if (findBoundaryEndpoint(surfaceA, surfaceB, domain, current,
                                     predicted, options, endpoint, mask)) {
                if (std::sqrt(distanceSquared(endpoint, seed.normalized)) >
                    1e-10) {
                    if (remainingSamples == 0u) {
                        result.incomplete = true;
                        return result;
                    }
                    appendRoot(result.points,
                               makeRootPoint(surfaceA, surfaceB, domain,
                                             endpoint));
                    --remainingSamples;
                }
                result.hitBoundary = true;
                result.boundaryMask = mask;
                return result;
            }
            step *= 0.5;
            if (step < options.minTraceStep) {
                result.incomplete = true;
                return result;
            }
            continue;
        }

        Params corrected = predicted;
        RefineOutcome outcome = refinePoint(
            surfaceA, surfaceB, domain, corrected, 0u, options,
            options.newtonIterations, true);
        if (!outcome.ok ||
            outcome.residual > options.geometryTolerance) {
            step *= 0.5;
            if (step < options.minTraceStep) {
                result.incomplete = true;
                return result;
            }
            continue;
        }

        bool inDomain = true;
        for (double value : corrected) {
            if (value < -1e-9 || value > 1.0 + 1e-9) {
                inDomain = false;
                break;
            }
        }
        if (!inDomain) {
            step *= 0.5;
            if (step < options.minTraceStep) {
                result.incomplete = true;
                return result;
            }
            continue;
        }
        for (double& value : corrected) {
            value = detail::clamp01(value);
        }

        const EvalState state =
            evaluateState(surfaceA, surfaceB, domain, corrected);
        const Tangent next = computeTangent(state);
        if (!next.regular) {
            if (remainingSamples == 0u) {
                result.incomplete = true;
                return result;
            }
            appendRoot(result.points,
                       makeRootPoint(surfaceA, surfaceB, domain, corrected));
            --remainingSamples;
            result.singular = true;
            return result;
        }
        Params nextDirection = next.direction;
        if (dot(tangent, nextDirection) < 0.0) {
            for (double& value : nextDirection) {
                value = -value;
            }
        }
        const double alignment = dot(tangent, nextDirection);
        if (alignment < cosineLimit) {
            step *= 0.5;
            if (step < options.minTraceStep) {
                result.incomplete = true;
                return result;
            }
            continue;
        }

        const double movement =
            std::sqrt(distanceSquared(corrected, current));
        if (movement < 1e-13) {
            result.incomplete = true;
            return result;
        }
        if (remainingSamples == 0u) {
            result.incomplete = true;
            return result;
        }
        appendRoot(result.points,
                   makeRootPoint(surfaceA, surfaceB, domain, corrected));
        --remainingSamples;
        current = corrected;
        tangent = nextDirection;

        if (iteration >= 5 &&
            std::sqrt(distanceSquared(current, seed.normalized)) <=
                closureDistance &&
            dot(tangent, seedTangent) * direction > 0.5) {
            result.closed = true;
            return result;
        }

        if (alignment < std::cos(5.0 * kTwoPi / 360.0)) {
            step *= 0.9;
        } else {
            step = std::min(options.maxTraceStep, step * 1.15);
        }
    }
    result.incomplete = true;
    return result;
}

bool nearBoundaryOverlap(const ParamDomain& domain,
                         const Params& normalized,
                         const std::vector<IntersectionBranch>& overlaps,
                         double radius) {
    for (const IntersectionBranch& branch : overlaps) {
        for (const IntersectionPoint& point : branch.points) {
            Params candidate{
                (point.uvA.u - domain.lower[0]) / domain.width[0],
                (point.uvA.v - domain.lower[1]) / domain.width[1],
                (point.uvB.u - domain.lower[2]) / domain.width[2],
                (point.uvB.v - domain.lower[3]) / domain.width[3]};
            if (std::sqrt(distanceSquared(normalized, candidate)) <= radius) {
                return true;
            }
        }
    }
    return false;
}

void recomputeBranchMetrics(IntersectionBranch& branch) {
    branch.length = 0.0;
    branch.maxResidual = 0.0;
    for (std::size_t i = 0; i < branch.points.size(); ++i) {
        branch.maxResidual =
            std::max(branch.maxResidual, branch.points[i].residual);
        if (i > 0) {
            branch.length +=
                norm(branch.points[i].point - branch.points[i - 1u].point);
        }
    }
    if (branch.closed && branch.points.size() > 1u) {
        branch.length +=
            norm(branch.points.front().point - branch.points.back().point);
    }
}

bool sameSingular(const SingularContact& a, const SingularContact& b) {
    const double parameterDistance = std::sqrt(
        (a.uvA.u - b.uvA.u) * (a.uvA.u - b.uvA.u) +
        (a.uvA.v - b.uvA.v) * (a.uvA.v - b.uvA.v) +
        (a.uvB.u - b.uvB.u) * (a.uvB.u - b.uvB.u) +
        (a.uvB.v - b.uvB.v) * (a.uvB.v - b.uvB.v));
    return parameterDistance < 1e-6 &&
           norm(a.point - b.point) < 1e-8;
}

class BranchCoverageGrid {
public:
    explicit BranchCoverageGrid(double cellSize)
        : cellSize_(std::max(cellSize, 1e-12)) {}

    void addSegment(const Params& start, const Params& end) {
        const double length = std::sqrt(distanceSquared(start, end));
        const int divisions =
            std::max(1, static_cast<int>(std::ceil(
                            length / (cellSize_ * 0.5))));
        Params previous = start;
        insert(start);
        for (int i = 1; i <= divisions; ++i) {
            const double fraction =
                static_cast<double>(i) / static_cast<double>(divisions);
            Params point{};
            for (std::size_t axis = 0; axis < 4; ++axis) {
                point[axis] =
                    start[axis] + (end[axis] - start[axis]) * fraction;
            }
            if (distanceSquared(previous, point) > 1e-30) {
                insert(point);
            }
            previous = point;
        }
    }

    bool near(const Params& point) const {
        const std::array<int, 4> center = cellOf(point);
        const double limit = cellSize_ * cellSize_;
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dz = -1; dz <= 1; ++dz) {
                    for (int dw = -1; dw <= 1; ++dw) {
                        const std::array<int, 4> key{
                            center[0] + dx, center[1] + dy,
                            center[2] + dz, center[3] + dw};
                        const auto found = cells_.find(hash(key));
                        if (found == cells_.end()) {
                            continue;
                        }
                        for (const Params& candidate : found->second) {
                            if (distanceSquared(point, candidate) <= limit) {
                                return true;
                            }
                        }
                    }
                }
            }
        }
        return false;
    }

private:
    double cellSize_ = 1.0;
    std::unordered_map<std::uint64_t, std::vector<Params>> cells_;

    std::array<int, 4> cellOf(const Params& point) const {
        std::array<int, 4> result{};
        for (std::size_t axis = 0; axis < 4; ++axis) {
            const double value = detail::clamp01(point[axis]);
            result[axis] =
                static_cast<int>(std::floor(value / cellSize_));
        }
        return result;
    }

    static std::uint64_t hash(const std::array<int, 4>& cell) {
        std::uint64_t value = 0x9e3779b97f4a7c15ULL;
        for (int coordinate : cell) {
            const std::uint64_t mixed =
                static_cast<std::uint64_t>(
                    static_cast<std::int64_t>(coordinate) +
                    0x80000000LL);
            value ^= mixed + 0x9e3779b97f4a7c15ULL +
                     (value << 6u) + (value >> 2u);
        }
        return value;
    }

    void insert(const Params& point) {
        cells_[hash(cellOf(point))].push_back(point);
    }
};

Params normalizedPoint(const ParamDomain& domain,
                       const IntersectionPoint& point) {
    return {
        (point.uvA.u - domain.lower[0]) / domain.width[0],
        (point.uvA.v - domain.lower[1]) / domain.width[1],
        (point.uvB.u - domain.lower[2]) / domain.width[2],
        (point.uvB.v - domain.lower[3]) / domain.width[3]};
}

double distanceToBranch(const ParamDomain& domain,
                        const IntersectionPoint& point,
                        const IntersectionBranch& branch) {
    if (branch.points.empty()) {
        return std::numeric_limits<double>::infinity();
    }
    const Params value = normalizedPoint(domain, point);
    if (branch.points.size() == 1u) {
        return std::sqrt(distanceSquared(
            value, normalizedPoint(domain, branch.points.front())));
    }
    double minimum = std::numeric_limits<double>::infinity();
    for (std::size_t i = 1; i < branch.points.size(); ++i) {
        minimum = std::min(
            minimum,
            pointSegmentDistance(
                value, normalizedPoint(domain, branch.points[i - 1u]),
                normalizedPoint(domain, branch.points[i])));
    }
    if (branch.closed) {
        minimum = std::min(
            minimum,
            pointSegmentDistance(value,
                                 normalizedPoint(domain, branch.points.back()),
                                 normalizedPoint(domain, branch.points.front())));
    }
    return minimum;
}

void removeBranchesCoveredByOverlaps(const ParamDomain& domain,
                                     std::vector<IntersectionBranch>& branches) {
    std::vector<bool> remove(branches.size(), false);
    for (std::size_t i = 0; i < branches.size(); ++i) {
        if (branches[i].kind != BranchKind::OpenBoundary) {
            continue;
        }
        for (std::size_t j = 0; j < branches.size(); ++j) {
            if (i == j || branches[j].kind != BranchKind::BoundaryOverlap) {
                continue;
            }
            std::size_t coveredPoints = 0;
            for (const IntersectionPoint& point : branches[i].points) {
                if (distanceToBranch(domain, point, branches[j]) <= 1e-6) {
                    ++coveredPoints;
                }
            }
            if (!branches[i].points.empty() &&
                coveredPoints * 10u >= branches[i].points.size() * 9u) {
                remove[i] = true;
                break;
            }
        }
    }
    std::vector<IntersectionBranch> filtered;
    filtered.reserve(branches.size());
    for (std::size_t i = 0; i < branches.size(); ++i) {
        if (!remove[i]) {
            filtered.push_back(std::move(branches[i]));
        }
    }
    branches.swap(filtered);
}

Params sequenceTangentFromStart(
    const std::vector<IntersectionPoint>& points,
    const ParamDomain& domain) {
    if (points.size() < 2u) {
        return {};
    }
    const Params first = normalizedPoint(domain, points.front());
    for (std::size_t i = 1; i < points.size(); ++i) {
        Params value = normalizedPoint(domain, points[i]);
        Params direction{};
        double squared = 0.0;
        for (std::size_t axis = 0; axis < 4; ++axis) {
            direction[axis] = value[axis] - first[axis];
            squared += direction[axis] * direction[axis];
        }
        const double length = std::sqrt(squared);
        if (length > 1e-12) {
            for (double& component : direction) {
                component /= length;
            }
            return direction;
        }
    }
    return {};
}

Params sequenceTangentToEnd(
    const std::vector<IntersectionPoint>& points,
    const ParamDomain& domain) {
    if (points.size() < 2u) {
        return {};
    }
    const Params last = normalizedPoint(domain, points.back());
    for (std::size_t reverseIndex = points.size() - 1u;
         reverseIndex-- > 0;) {
        const Params value =
            normalizedPoint(domain, points[reverseIndex]);
        Params direction{};
        double squared = 0.0;
        for (std::size_t axis = 0; axis < 4; ++axis) {
            direction[axis] = last[axis] - value[axis];
            squared += direction[axis] * direction[axis];
        }
        const double length = std::sqrt(squared);
        if (length > 1e-12) {
            for (double& component : direction) {
                component /= length;
            }
            return direction;
        }
    }
    return {};
}

std::vector<IntersectionPoint> mergedSequence(
    const std::vector<IntersectionPoint>& first,
    bool reverseFirst,
    const std::vector<IntersectionPoint>& second,
    bool reverseSecond,
    const ParamDomain& domain) {
    std::vector<IntersectionPoint> output;
    output.reserve(first.size() + second.size());
    auto append = [&](const std::vector<IntersectionPoint>& values,
                      bool reverse) {
        if (!reverse) {
            output.insert(output.end(), values.begin(), values.end());
        } else {
            for (auto iterator = values.rbegin(); iterator != values.rend();
                 ++iterator) {
                output.push_back(*iterator);
            }
        }
    };
    append(first, reverseFirst);
    const Params junction = normalizedPoint(domain, output.back());
    std::size_t beginSecond = 0u;
    if (!second.empty()) {
        const Params candidate = normalizedPoint(
            domain,
            reverseSecond ? second.back() : second.front());
        if (std::sqrt(distanceSquared(junction, candidate)) < 1e-10) {
            beginSecond = 1u;
        }
    }
    if (!reverseSecond) {
        output.insert(output.end(), second.begin() +
                                        static_cast<std::ptrdiff_t>(beginSecond),
                      second.end());
    } else {
        for (std::size_t index = beginSecond; index < second.size(); ++index) {
            output.push_back(second[second.size() - 1u - index]);
        }
    }
    return output;
}

void stitchOpenFragments(const ParamDomain& domain,
                         double modelDiagonal,
                         const IntersectionOptions& options,
                         std::vector<IntersectionBranch>& branches) {
    const double physicalTolerance =
        std::max(1e-8, modelDiagonal * 1e-8);
    const double parameterTolerance =
        std::max({options.leafFraction * 3.0,
                  options.traceStep * 2.0, 1e-5});
    const double cosineLimit =
        std::cos(std::min(80.0,
                          options.maxTangentAngleDegrees * 2.5) *
                 kTwoPi / 360.0);

    bool changed = true;
    while (changed) {
        changed = false;
        for (std::size_t i = 0; i < branches.size() && !changed; ++i) {
            if (branches[i].kind != BranchKind::OpenBoundary ||
                branches[i].points.size() < 2u) {
                continue;
            }
            for (std::size_t j = i + 1; j < branches.size(); ++j) {
                if (branches[j].kind != BranchKind::OpenBoundary ||
                    branches[j].points.size() < 2u) {
                    continue;
                }
                bool found = false;
                double bestDistance = std::numeric_limits<double>::infinity();
                std::vector<IntersectionPoint> bestSequence;

                for (int order = 0; order < 2; ++order) {
                    for (int reverseFirst = 0; reverseFirst < 2;
                         ++reverseFirst) {
                        for (int reverseSecond = 0; reverseSecond < 2;
                             ++reverseSecond) {
                            const auto& first = order == 0 ? branches[i] : branches[j];
                            const auto& second = order == 0 ? branches[j] : branches[i];
                            std::vector<IntersectionPoint> firstSequence;
                            std::vector<IntersectionPoint> secondSequence;
                            if (reverseFirst != 0) {
                                firstSequence.assign(
                                    first.points.rbegin(), first.points.rend());
                            } else {
                                firstSequence = first.points;
                            }
                            if (reverseSecond != 0) {
                                secondSequence.assign(
                                    second.points.rbegin(), second.points.rend());
                            } else {
                                secondSequence = second.points;
                            }
                            const Params firstEnd =
                                normalizedPoint(domain, firstSequence.back());
                            const Params secondStart =
                                normalizedPoint(domain, secondSequence.front());
                            const double parameterDistance =
                                std::sqrt(distanceSquared(firstEnd,
                                                          secondStart));
                            if (parameterDistance > parameterTolerance) {
                                continue;
                            }
                            const double physicalDistance =
                                norm(firstSequence.back().point -
                                     secondSequence.front().point);
                            if (physicalDistance > physicalTolerance) {
                                continue;
                            }
                            const Params firstTangent =
                                sequenceTangentToEnd(firstSequence, domain);
                            const Params secondTangent =
                                sequenceTangentFromStart(secondSequence,
                                                         domain);
                            if (dot(firstTangent, secondTangent) <
                                cosineLimit) {
                                continue;
                            }
                            if (parameterDistance < bestDistance) {
                                bestDistance = parameterDistance;
                                bestSequence = mergedSequence(
                                    first.points, reverseFirst != 0,
                                    second.points, reverseSecond != 0, domain);
                                found = true;
                            }
                        }
                    }
                }
                if (!found) {
                    continue;
                }

                IntersectionBranch merged;
                merged.kind = BranchKind::OpenBoundary;
                merged.points = std::move(bestSequence);
                merged.startBoundary =
                    boundaryMaskFor(normalizedPoint(
                        domain, merged.points.front()));
                merged.endBoundary =
                    boundaryMaskFor(normalizedPoint(
                        domain, merged.points.back()));

                const Params start = normalizedPoint(
                    domain, merged.points.front());
                const Params end = normalizedPoint(
                    domain, merged.points.back());
                const double closureParameter =
                    std::sqrt(distanceSquared(start, end));
                const double closurePhysical =
                    norm(merged.points.front().point -
                         merged.points.back().point);
                if (closureParameter <= parameterTolerance &&
                    closurePhysical <= physicalTolerance) {
                    const Params startTangent =
                        sequenceTangentFromStart(merged.points, domain);
                    const Params endTangent =
                        sequenceTangentToEnd(merged.points, domain);
                    if (dot(startTangent, endTangent) >= cosineLimit) {
                        merged.closed = true;
                        merged.kind = BranchKind::ClosedInterior;
                        merged.startBoundary = BoundaryNone;
                        merged.endBoundary = BoundaryNone;
                        if (merged.points.size() > 2u) {
                            merged.points.pop_back();
                        }
                    }
                }
                recomputeBranchMetrics(merged);
                branches[i] = std::move(merged);
                branches.erase(branches.begin() +
                               static_cast<std::ptrdiff_t>(j));
                changed = true;
                break;
            }
        }
    }
}

struct SegmentClosest {
    Vec3 pointA;
    Vec3 pointB;
    double parameterA = 0.0;
    double parameterB = 0.0;
    double distance = std::numeric_limits<double>::infinity();
};

SegmentClosest closestSegmentPair(const Vec3& p0,
                                  const Vec3& p1,
                                  const Vec3& q0,
                                  const Vec3& q1) {
    const Vec3 directionP = p1 - p0;
    const Vec3 directionQ = q1 - q0;
    const Vec3 offset = p0 - q0;
    const double a = dot(directionP, directionP);
    const double e = dot(directionQ, directionQ);
    const double f = dot(directionQ, offset);
    SegmentClosest result;

    if (a <= 1e-30 && e <= 1e-30) {
        result.pointA = p0;
        result.pointB = q0;
        result.distance = norm(p0 - q0);
        return result;
    }
    if (a <= 1e-30) {
        result.parameterA = 0.0;
        result.parameterB = detail::clamp01(f / e);
    } else {
        const double c = dot(directionP, offset);
        if (e <= 1e-30) {
            result.parameterB = 0.0;
            result.parameterA = detail::clamp01(-c / a);
        } else {
            const double b = dot(directionP, directionQ);
            const double denominator = a * e - b * b;
            double parameterA =
                denominator > 1e-30
                    ? detail::clamp01((b * f - c * e) / denominator)
                    : 0.0;
            double parameterB = (b * parameterA + f) / e;
            if (parameterB < 0.0) {
                parameterB = 0.0;
                parameterA = detail::clamp01(-c / a);
            } else if (parameterB > 1.0) {
                parameterB = 1.0;
                parameterA = detail::clamp01((b - c) / a);
            }
            result.parameterA = parameterA;
            result.parameterB = parameterB;
        }
    }
    result.pointA =
        p0 + directionP * result.parameterA;
    result.pointB =
        q0 + directionQ * result.parameterB;
    result.distance = norm(result.pointA - result.pointB);
    return result;
}

IntersectionPoint interpolatePoint(const IntersectionPoint& a,
                                   const IntersectionPoint& b,
                                   double t) {
    IntersectionPoint point;
    point.point = detail::lerp(a.point, b.point, t);
    point.uvA = Vec2(a.uvA.u + (b.uvA.u - a.uvA.u) * t,
                     a.uvA.v + (b.uvA.v - a.uvA.v) * t);
    point.uvB = Vec2(a.uvB.u + (b.uvB.u - a.uvB.u) * t,
                     a.uvB.v + (b.uvB.v - a.uvB.v) * t);
    return point;
}

void detectBranchJunctions(const NurbsSurface& surfaceA,
                           const NurbsSurface& surfaceB,
                           double modelDiagonal,
                           const IntersectionOptions& options,
                           const std::vector<IntersectionBranch>& branches,
                           std::vector<SingularContact>& contacts) {
    const double tolerance =
        std::max(1e-9, modelDiagonal * 1e-9);
    for (std::size_t i = 0; i < branches.size(); ++i) {
        if (branches[i].kind == BranchKind::SingularContact ||
            branches[i].kind == BranchKind::BoundaryOverlap ||
            branches[i].points.empty()) {
            continue;
        }
        for (std::size_t j = i + 1; j < branches.size(); ++j) {
            if (branches[j].kind == BranchKind::SingularContact ||
                branches[j].kind == BranchKind::BoundaryOverlap ||
                branches[j].points.empty()) {
                continue;
            }
            SegmentClosest best;
            IntersectionPoint pointA;
            IntersectionPoint pointB;
            bool found = false;
            const std::size_t countA = branches[i].points.size();
            const std::size_t countB = branches[j].points.size();
            const std::size_t segmentsA =
                countA > 1u ? countA - 1u + (branches[i].closed ? 1u : 0u)
                            : 1u;
            const std::size_t segmentsB =
                countB > 1u ? countB - 1u + (branches[j].closed ? 1u : 0u)
                            : 1u;
            for (std::size_t si = 0; si < segmentsA; ++si) {
                const IntersectionPoint& a0 =
                    branches[i].points[si % countA];
                const IntersectionPoint& a1 =
                    branches[i].points[(si + 1u) % countA];
                for (std::size_t sj = 0; sj < segmentsB; ++sj) {
                    const IntersectionPoint& b0 =
                        branches[j].points[sj % countB];
                    const IntersectionPoint& b1 =
                        branches[j].points[(sj + 1u) % countB];
                    const SegmentClosest candidate =
                        closestSegmentPair(a0.point, a1.point,
                                           b0.point, b1.point);
                    if (!found || candidate.distance < best.distance) {
                        found = true;
                        best = candidate;
                        pointA = interpolatePoint(
                            a0, a1, candidate.parameterA);
                        pointB = interpolatePoint(
                            b0, b1, candidate.parameterB);
                    }
                }
            }
            if (!found || best.distance > tolerance) {
                continue;
            }
            SingularContact contact;
            contact.point = (best.pointA + best.pointB) * 0.5;
            contact.uvA = pointA.uvA;
            contact.uvB = pointA.uvB;
            SurfaceDerivatives first =
                surfaceA.evaluateDerivatives(pointA.uvA.u, pointA.uvA.v);
            SurfaceDerivatives second =
                surfaceB.evaluateDerivatives(pointA.uvB.u, pointA.uvB.v);
            contact.residual = norm(first.point - second.point);
            contact.normalA = cross(first.du, first.dv);
            contact.normalB = cross(second.du, second.dv);
            bool duplicate = false;
            for (const SingularContact& existing : contacts) {
                if (sameSingular(existing, contact) ||
                    norm(existing.point - contact.point) <
                        std::max(tolerance, options.geometryTolerance * 100.0)) {
                    duplicate = true;
                    break;
                }
            }
            if (!duplicate &&
                contact.residual <= options.geometryTolerance) {
                contacts.push_back(contact);
            }
        }
    }
}

IntersectionResult intersectImpl(const NurbsSurface& surfaceA,
                                 const NurbsSurface& surfaceB,
                                 const IntersectionOptions& options) {
    IntersectionResult result;
    std::string validationError;
    if (!surfaceA.validate(&validationError)) {
        result.ok = false;
        result.error = "surface A: " + validationError;
        return result;
    }
    if (!surfaceB.validate(&validationError)) {
        result.ok = false;
        result.error = "surface B: " + validationError;
        return result;
    }
    if (!std::isfinite(options.geometryTolerance) ||
        !std::isfinite(options.parameterTolerance) ||
        !std::isfinite(options.leafFraction) ||
        !std::isfinite(options.traceStep) ||
        !std::isfinite(options.minTraceStep) ||
        !std::isfinite(options.maxTraceStep) ||
        !(options.geometryTolerance > 0.0) ||
        !(options.parameterTolerance > 0.0) ||
        !(options.leafFraction > 0.0 && options.leafFraction < 1.0) ||
        options.maxSubdivisionDepth < 1 ||
        options.maxLeafCells == 0u ||
        options.newtonIterations < 1 ||
        options.maxTraceSteps < 1 ||
        options.maxOutputSamples < 1u ||
        !(options.minTraceStep > 0.0) ||
        !(options.traceStep >= options.minTraceStep) ||
        !(options.maxTraceStep >= options.traceStep) ||
        !(options.maxTangentAngleDegrees > 0.0 &&
          options.maxTangentAngleDegrees < 90.0)) {
        result.ok = false;
        result.error = "invalid intersection tolerance or tracing option";
        return result;
    }

    const ParamDomain domain = ParamDomain::fromSurfaces(surfaceA, surfaceB);
    const BezierDecomposition decompositionA = decompose(surfaceA);
    const BezierDecomposition decompositionB = decompose(surfaceB);

    Aabb jointBounds = decompositionA.bounds;
    jointBounds.include(decompositionB.bounds.minimum);
    jointBounds.include(decompositionB.bounds.maximum);
    const double modelDiagonal = jointBounds.diagonalLength();
    const double leafSize =
        std::max({modelDiagonal * options.leafFraction,
                  options.geometryTolerance * 100.0, 1e-7});
    const double parameterFloor =
        std::max(options.parameterTolerance * 100.0, 1e-10);

    std::vector<IntersectionBranch> branches =
        detectBoundaryOverlaps(decompositionA, decompositionB, options);

    SeedCollector collector{
        surfaceA, surfaceB, domain, options, leafSize, parameterFloor, {}, 0u,
        false};
    for (const BezierPatch& patchA : decompositionA.patches) {
        for (const BezierPatch& patchB : decompositionB.patches) {
            if (collector.truncated) {
                break;
            }
            collector.process(patchA, patchB, 0);
        }
        if (collector.truncated) {
            break;
        }
    }
    if (collector.truncated) {
        result.topology.warnings.push_back(
            "subdivision leaf limit reached; topology may be incomplete");
    }

    std::sort(collector.roots.begin(), collector.roots.end(),
              [](const RootPoint& lhs, const RootPoint& rhs) {
                  for (std::size_t i = 0; i < 4; ++i) {
                      if (lhs.normalized[i] != rhs.normalized[i]) {
                          return lhs.normalized[i] < rhs.normalized[i];
                      }
                  }
                  return false;
              });
    std::vector<RootPoint> roots;
    roots.reserve(collector.roots.size());
    const double rootMergeDistance =
        std::max(1e-8, options.parameterTolerance * 50.0);
    for (const RootPoint& root : collector.roots) {
        if (!roots.empty() &&
            std::sqrt(distanceSquared(roots.back().normalized,
                                      root.normalized)) <
                rootMergeDistance &&
            norm(roots.back().pointA - root.pointA) <
                1e-8 * std::max(1.0, modelDiagonal)) {
            continue;
        }
        roots.push_back(root);
    }

    std::vector<bool> covered(roots.size(), false);
    bool traceIncomplete = false;
    std::size_t remainingSamples = options.maxOutputSamples;
    for (std::size_t rootIndex = 0; rootIndex < roots.size(); ++rootIndex) {
        const RootPoint& seed = roots[rootIndex];
        if (covered[rootIndex]) {
            continue;
        }
        if (nearBoundaryOverlap(domain, seed.normalized, branches,
                                std::max(1e-4,
                                         options.leafFraction * 2.0))) {
            covered[rootIndex] = true;
            continue;
        }

        const EvalState state =
            evaluateState(surfaceA, surfaceB, domain, seed.normalized);
        const Tangent tangent = computeTangent(state);
        if (!tangent.regular) {
            SingularContact contact;
            contact.point = (state.a.point + state.b.point) * 0.5;
            contact.uvA =
                Vec2(domain.toActual(seed.normalized)[0],
                     domain.toActual(seed.normalized)[1]);
            contact.uvB =
                Vec2(domain.toActual(seed.normalized)[2],
                     domain.toActual(seed.normalized)[3]);
            contact.residual = state.residual;
            contact.normalA = tangent.normalA;
            contact.normalB = tangent.normalB;
            bool duplicate = false;
            for (const SingularContact& existing : result.singularContacts) {
                if (sameSingular(existing, contact)) {
                    duplicate = true;
                    break;
                }
            }
            if (!duplicate && contact.residual <= options.geometryTolerance) {
                result.singularContacts.push_back(contact);
                IntersectionBranch branch;
                branch.kind = BranchKind::SingularContact;
                branch.closed = false;
                branch.points.push_back(
                    makeIntersectionPoint(surfaceA, surfaceB, domain,
                                          seed.normalized));
                branch.points.back().point = contact.point;
                branch.startBoundary =
                    boundaryMaskFor(seed.normalized);
                branch.endBoundary = branch.startBoundary;
                branches.push_back(std::move(branch));
            }
            const double singularRadius =
                std::max(0.01, options.leafFraction * 4.0);
            for (std::size_t other = rootIndex + 1; other < roots.size();
                 ++other) {
                if (std::sqrt(distanceSquared(seed.normalized,
                                              roots[other].normalized)) <
                    singularRadius) {
                    covered[other] = true;
                }
            }
            covered[rootIndex] = true;
            continue;
        }

        DirectTraceResult forward = traceDirection(
            surfaceA, surfaceB, domain, seed, tangent.direction, +1.0,
            options, remainingSamples);
        DirectTraceResult backward;
        if (!forward.closed) {
            backward = traceDirection(
                surfaceA, surfaceB, domain, seed, tangent.direction, -1.0,
                options, remainingSamples);
        }

        std::vector<RootPoint> sequence;
        for (auto iterator = backward.points.rbegin();
             iterator != backward.points.rend(); ++iterator) {
            appendRoot(sequence, *iterator);
        }
        appendRoot(sequence, seed);
        for (const RootPoint& point : forward.points) {
            appendRoot(sequence, point);
        }

        if (forward.closed) {
            while (sequence.size() > 2u &&
                   std::sqrt(distanceSquared(sequence.front().normalized,
                                             sequence.back().normalized)) <
                       std::max(options.traceStep * 1.5, 1e-5)) {
                sequence.pop_back();
            }
        }
        for (std::size_t i = 0; i < sequence.size(); ++i) {
            if (sequence[i].residual > options.geometryTolerance) {
                Params corrected = sequence[i].normalized;
                RefineOutcome refined = refinePoint(
                    surfaceA, surfaceB, domain, corrected, 0u, options,
                    options.newtonIterations, true);
                if (refined.ok &&
                    refined.residual <= options.geometryTolerance) {
                    sequence[i] = makeRootPoint(
                        surfaceA, surfaceB, domain, corrected);
                }
            }
        }

        if (sequence.size() < 2u &&
            (forward.singular || backward.singular ||
             (forward.points.empty() && backward.points.empty() &&
              (forward.incomplete || backward.incomplete)))) {
            const RootPoint& contactRoot = sequence.front();
            SingularContact contact;
            const Params actual = domain.toActual(contactRoot.normalized);
            contact.point = contactRoot.pointA;
            contact.uvA = Vec2(actual[0], actual[1]);
            contact.uvB = Vec2(actual[2], actual[3]);
            contact.residual = contactRoot.residual;
            contact.normalA = tangent.normalA;
            contact.normalB = tangent.normalB;
            result.singularContacts.push_back(contact);
            IntersectionBranch branch;
            branch.kind = BranchKind::SingularContact;
            branch.points.push_back(
                makeIntersectionPoint(surfaceA, surfaceB, domain,
                                      contactRoot.normalized));
            branches.push_back(std::move(branch));
            covered[rootIndex] = true;
            continue;
        }

        IntersectionBranch branch;
        branch.points.reserve(sequence.size());
        for (const RootPoint& root : sequence) {
            branch.points.push_back(
                makeIntersectionPoint(surfaceA, surfaceB, domain,
                                      root.normalized));
        }
        branch.closed = forward.closed;
        if (branch.closed) {
            branch.kind = BranchKind::ClosedInterior;
            branch.startBoundary = BoundaryNone;
            branch.endBoundary = BoundaryNone;
        } else {
            branch.kind = BranchKind::OpenBoundary;
            branch.startBoundary =
                boundaryMaskFor(sequence.front().normalized);
            branch.endBoundary =
                boundaryMaskFor(sequence.back().normalized);
        }
        if (forward.incomplete || backward.incomplete) {
            traceIncomplete = true;
            result.topology.warnings.push_back(
                "one intersection branch ended before reaching a boundary");
        }
        recomputeBranchMetrics(branch);
        branches.push_back(std::move(branch));

        const double coverRadius =
            std::max(options.leafFraction * 1.25, 1e-4);
        BranchCoverageGrid coverage(coverRadius);
        if (sequence.size() == 1u) {
            coverage.addSegment(sequence.front().normalized,
                                sequence.front().normalized);
        } else {
            for (std::size_t i = 1; i < sequence.size(); ++i) {
                coverage.addSegment(sequence[i - 1u].normalized,
                                    sequence[i].normalized);
            }
            if (branch.closed) {
                coverage.addSegment(sequence.back().normalized,
                                    sequence.front().normalized);
            }
        }
        for (std::size_t other = rootIndex + 1; other < roots.size(); ++other) {
            if (covered[other]) {
                continue;
            }
            if (coverage.near(roots[other].normalized)) {
                covered[other] = true;
            }
        }
        covered[rootIndex] = true;
    }

    stitchOpenFragments(domain, modelDiagonal, options, branches);
    removeBranchesCoveredByOverlaps(domain, branches);
    detectBranchJunctions(surfaceA, surfaceB, modelDiagonal, options,
                          branches, result.singularContacts);
    for (IntersectionBranch& branch : branches) {
        recomputeBranchMetrics(branch);
    }

    result.branches = std::move(branches);
    result.topology.branchCount = result.branches.size();
    result.topology.singularContactCount = result.singularContacts.size();
    for (const IntersectionBranch& branch : result.branches) {
        result.topology.sampleCount += branch.points.size();
        result.topology.maxResidual =
            std::max(result.topology.maxResidual, branch.maxResidual);
        switch (branch.kind) {
            case BranchKind::OpenBoundary:
                ++result.topology.openBranchCount;
                result.topology.endpointCount += 2u;
                break;
            case BranchKind::ClosedInterior:
                ++result.topology.closedLoopCount;
                break;
            case BranchKind::SingularContact:
                break;
            case BranchKind::BoundaryOverlap:
                ++result.topology.boundaryOverlapCount;
                result.topology.endpointCount += 2u;
                break;
        }
    }
    result.topology.complete = !collector.truncated && !traceIncomplete;
    return result;
}

}  // namespace

IntersectionResult intersect(const NurbsSurface& surfaceA,
                             const NurbsSurface& surfaceB,
                             const IntersectionOptions& options) {
    return intersectImpl(surfaceA, surfaceB, options);
}

}  // namespace freesurface
