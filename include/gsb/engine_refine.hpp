#pragma once

#include "gsb/engine.hpp"

namespace gsb {
namespace detail {

inline double sineAngleBetweenNormals(const Vec3& normalA, const Vec3& normalB) {
    const Vec3 a = normalA.normalized();
    const Vec3 b = normalB.normalized();
    return clamp_double(a.cross(b).norm(), 0.0, 1.0);
}

inline bool fillTracePoint(const NurbsSurface& surfaceA, const NurbsSurface& surfaceB,
                          double uA, double vA, double uB, double vB,
                          Workspace::TracePoint& point) {
    const SurfaceEvaluation evalA = evaluateSurface(surfaceA, uA, vA, false);
    const SurfaceEvaluation evalB = evaluateSurface(surfaceB, uB, vB, false);
    if (!evalA.valid || !evalB.valid) return false;
    point = Workspace::TracePoint{};
    point.uA = uA; point.vA = vA;
    point.uB = uB; point.vB = vB;
    point.point = evalA.position;
    point.duA = evalA.du; point.dvA = evalA.dv;
    point.duB = evalB.du; point.dvB = evalB.dv;
    point.normalA = evalA.du.cross(evalA.dv);
    point.normalB = evalB.du.cross(evalB.dv);
    point.residual = (evalA.position - evalB.position).norm();
    point.angle = sineAngleBetweenNormals(point.normalA, point.normalB);
    return finite_double(point.residual);
}

inline bool refineAtA(const NurbsSurface& surfaceA, const NurbsSurface& surfaceB,
                     double uA, double vA, double initialUB, double initialVB,
                     const IntersectionOptions& options, double scale,
                     Workspace::TracePoint& output) {
    double uB = initialUB;
    double vB = initialVB;
    const Vec2 domainB = surfaceB.domainU();
    const Vec2 domainBV = surfaceB.domainV();
    const double convergence = 1.0e-14 * scale;
    const double acceptable = std::max(1.0e-12 * scale, options.relativeTolerance * scale);

    for (int iteration = 0; iteration < options.maxNewtonIterations; ++iteration) {
        const SurfaceEvaluation evalA = evaluateSurface(surfaceA, uA, vA, false);
        const SurfaceEvaluation evalB = evaluateSurface(surfaceB, uB, vB, false);
        if (!evalA.valid || !evalB.valid) return false;
        const Vec3 residual = evalA.position - evalB.position;
        const double residualNorm = residual.norm();
        if (residualNorm <= convergence) {
            return fillTracePoint(surfaceA, surfaceB, uA, vA, uB, vB, output);
        }

        const Vec3& du = evalB.du;
        const Vec3& dv = evalB.dv;
        double matrix00 = du.dot(du);
        double matrix01 = du.dot(dv);
        double matrix11 = dv.dot(dv);
        const double rhs0 = du.dot(residual);
        const double rhs1 = dv.dot(residual);
        double deltaU = 0.0, deltaV = 0.0;
        bool solved = solveLinear2(matrix00, matrix01, matrix01, matrix11,
                                   rhs0, rhs1, deltaU, deltaV);
        if (!solved) {
            const double ridge = 1.0e-12 * std::max(1.0, matrix00 + matrix11);
            matrix00 += ridge;
            matrix11 += ridge;
            solved = solveLinear2(matrix00, matrix01, matrix01, matrix11,
                                  rhs0, rhs1, deltaU, deltaV);
        }
        if (!solved || !finite_double(deltaU) || !finite_double(deltaV)) return false;
        const double stepLimit = 10.0 * std::max({1.0, std::abs(domainB.y - domainB.x),
                                                   std::abs(domainBV.y - domainBV.x)});
        if (std::abs(deltaU) > stepLimit || std::abs(deltaV) > stepLimit) {
            const double shrink = stepLimit / std::max(std::abs(deltaU), std::abs(deltaV));
            deltaU *= shrink;
            deltaV *= shrink;
        }

        double alpha = 1.0;
        bool accepted = false;
        for (int line = 0; line < 12; ++line) {
            const double candidateU = clamp_double(uB + deltaU * alpha, domainB.x, domainB.y);
            const double candidateV = clamp_double(vB + deltaV * alpha, domainBV.x, domainBV.y);
            const SurfaceEvaluation tryB = evaluateSurface(surfaceB, candidateU, candidateV, false);
            if (tryB.valid) {
                const Vec3 tryResidual = evalA.position - tryB.position;
                if (tryResidual.norm2() <= residualNorm * residualNorm * (1.0 + 1.0e-14)) {
                    uB = candidateU;
                    vB = candidateV;
                    accepted = true;
                    break;
                }
            }
            alpha *= 0.5;
        }
        if (!accepted) return false;
    }
    if (!fillTracePoint(surfaceA, surfaceB, uA, vA, uB, vB, output)) return false;
    return output.residual <= acceptable * 100.0;
}

inline bool refinePair4(const NurbsSurface& surfaceA, const NurbsSurface& surfaceB,
                       double uA, double vA, double uB, double vB,
                       const IntersectionOptions& options, double scale,
                       Workspace::TracePoint& output) {
    double x[4] = {uA, vA, uB, vB};
    const Vec2 domainAU = surfaceA.domainU();
    const Vec2 domainAV = surfaceA.domainV();
    const Vec2 domainBU = surfaceB.domainU();
    const Vec2 domainBV = surfaceB.domainV();
    const double domains[4][2] = {{domainAU.x, domainAU.y}, {domainAV.x, domainAV.y},
                                  {domainBU.x, domainBU.y}, {domainBV.x, domainBV.y}};
    const double convergence = 1.0e-14 * scale;
    const double acceptable = std::max(1.0e-12 * scale, options.relativeTolerance * scale);

    for (int iteration = 0; iteration < options.maxNewtonIterations; ++iteration) {
        const SurfaceEvaluation evalA = evaluateSurface(surfaceA, x[0], x[1], false);
        const SurfaceEvaluation evalB = evaluateSurface(surfaceB, x[2], x[3], false);
        if (!evalA.valid || !evalB.valid) return false;
        const Vec3 residual = evalA.position - evalB.position;
        const double residualNorm = residual.norm();
        if (residualNorm <= convergence) {
            return fillTracePoint(surfaceA, surfaceB, x[0], x[1], x[2], x[3], output);
        }

        double jacobian[3][4] = {
            {evalA.du.x, evalA.dv.x, -evalB.du.x, -evalB.dv.x},
            {evalA.du.y, evalA.dv.y, -evalB.du.y, -evalB.dv.y},
            {evalA.du.z, evalA.dv.z, -evalB.du.z, -evalB.dv.z}};
        double jjT[3][3] = {};
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 3; ++col) {
                for (int k = 0; k < 4; ++k)
                    jjT[row][col] += jacobian[row][k] * jacobian[col][k];
            }
            jjT[row][row] += 1.0e-14 * std::max(1.0, jjT[row][row]);
        }
        double rhs[3] = {-residual.x, -residual.y, -residual.z};
        double lambda[3] = {};
        double matrix[3][3];
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) matrix[i][j] = jjT[i][j];
        if (!solveLinear3(matrix, rhs, lambda)) return false;

        double delta[4] = {};
        for (int k = 0; k < 4; ++k)
            for (int row = 0; row < 3; ++row)
                delta[k] += jacobian[row][k] * lambda[row];
        const double parameterLimit = 10.0 * std::max({1.0,
            domains[0][1] - domains[0][0], domains[1][1] - domains[1][0],
            domains[2][1] - domains[2][0], domains[3][1] - domains[3][0]});
        const double largest = std::max({std::abs(delta[0]), std::abs(delta[1]),
                                         std::abs(delta[2]), std::abs(delta[3])});
        if (largest > parameterLimit) {
            const double shrink = parameterLimit / largest;
            for (double& value : delta) value *= shrink;
        }

        double alpha = 1.0;
        bool accepted = false;
        for (int line = 0; line < 12; ++line) {
            double candidate[4];
            bool finite = true;
            for (int k = 0; k < 4; ++k) {
                candidate[k] = clamp_double(x[k] + delta[k] * alpha,
                                            domains[k][0], domains[k][1]);
                if (!finite_double(candidate[k])) finite = false;
            }
            if (finite) {
                const SurfaceEvaluation tryA =
                    evaluateSurface(surfaceA, candidate[0], candidate[1], false);
                const SurfaceEvaluation tryB =
                    evaluateSurface(surfaceB, candidate[2], candidate[3], false);
                if (tryA.valid && tryB.valid) {
                    const Vec3 tryResidual = tryA.position - tryB.position;
                    if (tryResidual.norm2() <= residualNorm * residualNorm *
                                                (1.0 + 1.0e-14)) {
                        for (int k = 0; k < 4; ++k) x[k] = candidate[k];
                        accepted = true;
                        break;
                    }
                }
            }
            alpha *= 0.5;
        }
        if (!accepted) return false;
    }
    if (!fillTracePoint(surfaceA, surfaceB, x[0], x[1], x[2], x[3], output)) return false;
    return output.residual <= std::max(1.0e-11 * scale, acceptable);
}

inline bool mapTangentToParameter(const SurfaceEvaluation& evaluation, const Vec3& tangent,
                                 Vec2& parameterDirection) {
    const double a00 = evaluation.du.dot(evaluation.du);
    const double a01 = evaluation.du.dot(evaluation.dv);
    const double a11 = evaluation.dv.dot(evaluation.dv);
    const double b0 = evaluation.du.dot(tangent);
    const double b1 = evaluation.dv.dot(tangent);
    if (solveLinear2(a00, a01, a01, a11, b0, b1,
                     parameterDirection.x, parameterDirection.y)) {
        return true;
    }
    const double ridge = 1.0e-12 * std::max(1.0, a00 + a11);
    return solveLinear2(a00 + ridge, a01, a01, a11 + ridge, b0, b1,
                        parameterDirection.x, parameterDirection.y);
}

inline uint32_t occupancyBucket(int cellX, int cellY, int cellZ, int bucketCount) {
    uint32_t hash = static_cast<uint32_t>(cellX) * 73856093u ^
                     static_cast<uint32_t>(cellY) * 19349663u ^
                     static_cast<uint32_t>(cellZ) * 83492791u;
    return hash & static_cast<uint32_t>(bucketCount - 1);
}

inline void occupancyAdd(Workspace& workspace, const Workspace::OccSample& sample) {
    constexpr int bucketCount = 1 << 16;
    if (workspace.occupancyHead.size() != static_cast<size_t>(bucketCount)) {
        workspace.occupancyHead.assign(bucketCount, -1);
    }
    const int id = static_cast<int>(workspace.occupancy.size());
    workspace.occupancy.push_back(sample);
    const Vec3& p = sample.position;
    const double cell = workspace.occupancyCell;
    const Vec3& origin = workspace.occupancyOrigin;
    const int cx = static_cast<int>(std::floor((p.x - origin.x) / cell));
    const int cy = static_cast<int>(std::floor((p.y - origin.y) / cell));
    const int cz = static_cast<int>(std::floor((p.z - origin.z) / cell));
    const int bucket = static_cast<int>(occupancyBucket(cx, cy, cz, bucketCount));
    workspace.occupancyNext.push_back(workspace.occupancyHead[static_cast<size_t>(bucket)]);
    workspace.occupancyHead[static_cast<size_t>(bucket)] = id;
}

inline bool occupancyNear(const Workspace& workspace, const Vec3& point, double radius,
                         Workspace::OccSample* found = nullptr) {
    constexpr int bucketCount = 1 << 16;
    if (workspace.occupancyHead.empty()) return false;
    const double cell = workspace.occupancyCell;
    const Vec3& origin = workspace.occupancyOrigin;
    const int cx = static_cast<int>(std::floor((point.x - origin.x) / cell));
    const int cy = static_cast<int>(std::floor((point.y - origin.y) / cell));
    const int cz = static_cast<int>(std::floor((point.z - origin.z) / cell));
    const double radius2 = radius * radius;
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const int bucket = static_cast<int>(
                    occupancyBucket(cx + dx, cy + dy, cz + dz, bucketCount));
                for (int id = workspace.occupancyHead[static_cast<size_t>(bucket)];
                     id != -1; id = workspace.occupancyNext[static_cast<size_t>(id)]) {
                    const Vec3& candidate =
                        workspace.occupancy[static_cast<size_t>(id)].position;
                    if ((candidate - point).norm2() <= radius2) {
                        if (found) *found = workspace.occupancy[static_cast<size_t>(id)];
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

inline bool singularResidualVector(const NurbsSurface& surfaceA, const NurbsSurface& surfaceB,
                                  const double x[4], double scale, double residual[6]) {
    const SurfaceEvaluation evalA = evaluateSurface(surfaceA, x[0], x[1], false);
    const SurfaceEvaluation evalB = evaluateSurface(surfaceB, x[2], x[3], false);
    if (!evalA.valid || !evalB.valid) return false;
    const Vec3 difference = evalA.position - evalB.position;
    residual[0] = difference.x / scale;
    residual[1] = difference.y / scale;
    residual[2] = difference.z / scale;
    const Vec3 normalA = evalA.du.cross(evalA.dv);
    const Vec3 normalB = evalB.du.cross(evalB.dv);
    if (normalA.norm2() <= 0.0 || normalB.norm2() <= 0.0) return false;
    const Vec3 crossNormal = normalA.normalized().cross(normalB.normalized());
    residual[3] = crossNormal.x;
    residual[4] = crossNormal.y;
    residual[5] = crossNormal.z;
    return finite_double(residual[0]) && finite_double(residual[5]);
}

inline bool refineSingularSite(const NurbsSurface& surfaceA, const NurbsSurface& surfaceB,
                              const IntersectionOptions& options, double scale,
                              Workspace::TracePoint& point) {
    double x[4] = {point.uA, point.vA, point.uB, point.vB};
    const Vec2 domainAU = surfaceA.domainU();
    const Vec2 domainAV = surfaceA.domainV();
    const Vec2 domainBU = surfaceB.domainU();
    const Vec2 domainBV = surfaceB.domainV();
    const double domains[4][2] = {{domainAU.x, domainAU.y}, {domainAV.x, domainAV.y},
                                  {domainBU.x, domainBU.y}, {domainBV.x, domainBV.y}};
    double residual[6];
    if (!singularResidualVector(surfaceA, surfaceB, x, scale, residual)) return false;
    double currentNorm2 = 0.0;
    for (double value : residual) currentNorm2 += value * value;
    const int singularIterations = std::max(1, std::min(14, options.maxNewtonIterations));
    for (int iteration = 0; iteration < singularIterations; ++iteration) {
        double jacobian[6][4] = {};
        for (int k = 0; k < 4; ++k) {
            const double span = std::max(1.0, domains[k][1] - domains[k][0]);
            const double step = 1.0e-7 * span;
            const double plus = std::min(x[k] + step, domains[k][1]);
            const double minus = std::max(x[k] - step, domains[k][0]);
            double rp[6], rm[6];
            double xp[4] = {x[0], x[1], x[2], x[3]};
            double xm[4];
            for (int kk = 0; kk < 4; ++kk) xm[kk] = xp[kk];
            xp[k] = plus; xm[k] = minus;
            const bool hasPlus = singularResidualVector(surfaceA, surfaceB, xp, scale, rp);
            const bool hasMinus = singularResidualVector(surfaceA, surfaceB, xm, scale, rm);
            if (hasPlus && hasMinus && plus > minus) {
                for (int i = 0; i < 6; ++i)
                    jacobian[i][k] = (rp[i] - rm[i]) / (plus - minus);
            } else if (hasPlus && plus > x[k]) {
                for (int i = 0; i < 6; ++i)
                    jacobian[i][k] = (rp[i] - residual[i]) / (plus - x[k]);
            } else {
                return false;
            }
        }
        double normalMatrix[4][4] = {};
        double normalRhs[4] = {};
        for (int i = 0; i < 6; ++i) {
            for (int k = 0; k < 4; ++k) {
                normalRhs[k] += jacobian[i][k] * residual[i];
                for (int l = 0; l < 4; ++l)
                    normalMatrix[k][l] += jacobian[i][k] * jacobian[i][l];
            }
        }
        for (int k = 0; k < 4; ++k) {
            normalMatrix[k][k] += 1.0e-14 * std::max(1.0, normalMatrix[k][k]);
            normalRhs[k] = -normalRhs[k];
        }
        double delta[4] = {};
        if (!solveLinear4(normalMatrix, normalRhs, delta)) break;
        double alpha = 1.0;
        bool accepted = false;
        for (int line = 0; line < 10; ++line) {
            double candidate[4];
            bool finite = true;
            for (int k = 0; k < 4; ++k) {
                candidate[k] = clamp_double(x[k] + delta[k] * alpha,
                                            domains[k][0], domains[k][1]);
                if (!finite_double(candidate[k])) finite = false;
            }
            double candidateResidual[6];
            if (finite && singularResidualVector(surfaceA, surfaceB, candidate, scale,
                                                candidateResidual)) {
                double candidateNorm2 = 0.0;
                for (double value : candidateResidual) candidateNorm2 += value * value;
                if (candidateNorm2 <= currentNorm2 * (1.0 + 1.0e-12)) {
                    for (int k = 0; k < 4; ++k) x[k] = candidate[k];
                    for (int i = 0; i < 6; ++i) residual[i] = candidateResidual[i];
                    currentNorm2 = candidateNorm2;
                    accepted = true;
                    break;
                }
            }
            alpha *= 0.5;
        }
        if (!accepted) break;
    }
    return fillTracePoint(surfaceA, surfaceB, x[0], x[1], x[2], x[3], point) &&
           point.angle < 1.0e-4;
}

} // namespace detail
} // namespace gsb
