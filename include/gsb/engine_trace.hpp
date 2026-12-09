#pragma once

#include "gsb/engine_clip.hpp"

namespace gsb {
namespace detail {

constexpr int kTraceClosed = 1;
constexpr int kTraceBoundaryA = 2;
constexpr int kTraceBoundaryB = 3;
constexpr int kTraceSingular = 4;
constexpr int kTraceOccupancy = 5;
constexpr int kTraceMax = 6;
constexpr int kTraceNumerical = 7;

constexpr double kSingularAngle = 1.0e-8;

inline Workspace::TracePoint lerpTracePoint(const Workspace::TracePoint& first,
                                            const Workspace::TracePoint& second, double t) {
    Workspace::TracePoint result;
    result.uA = first.uA * (1.0 - t) + second.uA * t;
    result.vA = first.vA * (1.0 - t) + second.vA * t;
    result.uB = first.uB * (1.0 - t) + second.uB * t;
    result.vB = first.vB * (1.0 - t) + second.vB * t;
    result.point = first.point * (1.0 - t) + second.point * t;
    result.normalA = first.normalA * (1.0 - t) + second.normalA * t;
    result.normalB = first.normalB * (1.0 - t) + second.normalB * t;
    result.duA = first.duA * (1.0 - t) + second.duA * t;
    result.dvA = first.dvA * (1.0 - t) + second.dvA * t;
    result.duB = first.duB * (1.0 - t) + second.duB * t;
    result.dvB = first.dvB * (1.0 - t) + second.dvB * t;
    result.residual = first.residual * (1.0 - t) + second.residual * t;
    result.angle = first.angle * (1.0 - t) + second.angle * t;
    result.flags = t < 0.5 ? first.flags : second.flags;
    result.singularCluster = t < 0.5 ? first.singularCluster : second.singularCluster;
    return result;
}

inline Workspace::Track& acquireTrack(Workspace& workspace, bool branchTrack) {
    const int id = workspace.trackCount++;
    if (id >= static_cast<int>(workspace.tracks.size())) {
        workspace.tracks.push_back(Workspace::Track{});
    }
    Workspace::Track& track = workspace.tracks[static_cast<size_t>(id)];
    track.points.clear();
    track.closed = false;
    track.branchTrack = branchTrack;
    track.leftStop = 0;
    track.rightStop = 0;
    track.leftSingular = -1;
    track.rightSingular = -1;
    return track;
}

inline bool vectorMapToParameter(const Vec3& tangent, const Vec3& du, const Vec3& dv,
                                Vec2& parameterDirection) {
    SurfaceEvaluation evaluation;
    evaluation.du = du;
    evaluation.dv = dv;
    return mapTangentToParameter(evaluation, tangent, parameterDirection);
}

inline bool detectChordSingular(const NurbsSurface& surfaceA, const NurbsSurface& surfaceB,
                               const IntersectionOptions& options, double scale,
                               const Workspace::TracePoint& current,
                               const Workspace::TracePoint& next,
                               Workspace::TracePoint& singular) {
    if (std::min(current.angle, next.angle) > 0.30) return false;
    double bestAngle = std::min(current.angle, next.angle);
    Workspace::TracePoint best = current.angle <= next.angle ? current : next;
    for (int subdivision = 1; subdivision < 8; ++subdivision) {
        const double t = static_cast<double>(subdivision) / 8.0;
        const Workspace::TracePoint guess = lerpTracePoint(current, next, t);
        Workspace::TracePoint candidate;
        if (fillTracePoint(surfaceA, surfaceB, guess.uA, guess.vA,
                          guess.uB, guess.vB, candidate) &&
            candidate.angle < bestAngle) {
            bestAngle = candidate.angle;
            best = candidate;
        }
    }
    if (bestAngle > 0.05) return false;
    singular = best;
    refineSingularSite(surfaceA, surfaceB, options, scale, singular);
    return singular.angle < 1.0e-8 && singular.residual <= 1.0e-9 * scale;
}

inline int traceDirection(const NurbsSurface& surfaceA, const NurbsSurface& surfaceB,
                         const IntersectionOptions& options, double scale,
                         Workspace& workspace, const Workspace::TracePoint& start,
                         const Vec3& initialHint, double initialStep,
                         bool checkOccupancy, double occupancyRadius,
                         bool startAtSingular, Workspace::Track& chain) {
    chain.points.clear();
    chain.points.push_back(start);
    chain.closed = false;

    const double baseStep = options.traceSpacingFactor * scale;
    const double minimumStep = options.minStepFactor * scale;
    double step = initialStep > 0.0 ? initialStep : baseStep;
    Vec3 hint = initialHint.normalized();
    if (!(hint.norm2() > 0.0)) hint = Vec3{1.0, 0.0, 0.0};

    if (!startAtSingular && start.angle < kSingularAngle) {
        Workspace::TracePoint singular = start;
        refineSingularSite(surfaceA, surfaceB, options, scale, singular);
        singular.flags |= kFlagSingular;
        chain.points.back() = singular;
        workspace.singularSites.push_back(Workspace::SingularSite{singular, -1, false, 0});
        return kTraceSingular;
    }

    const Vec2 domainA = surfaceA.domainU();
    const Vec2 domainAV = surfaceA.domainV();
    const Vec2 domainB = surfaceB.domainU();
    const Vec2 domainBV = surfaceB.domainV();
    const double parameterEps = 1.0e-11 * std::max(1.0,
        std::max(domainB.y - domainB.x, domainBV.y - domainBV.x));

    for (int sampleIndex = 0; sampleIndex < options.maxTraceSamples; ++sampleIndex) {
        const Workspace::TracePoint current = chain.points.back();
        Vec3 tangent;
        if (sampleIndex == 0 && startAtSingular) {
            tangent = hint.normalized();
            if (!(tangent.norm2() > 0.0)) tangent = Vec3{1.0, 0.0, 0.0};
        } else {
            const Vec3 tangentRaw = current.normalA.cross(current.normalB);
            if (!(tangentRaw.norm() > 0.0) || !tangentRaw.finite()) {
                Workspace::TracePoint singular = current;
                refineSingularSite(surfaceA, surfaceB, options, scale, singular);
                singular.flags |= kFlagSingular;
                chain.points.back() = singular;
                workspace.singularSites.push_back(
                    Workspace::SingularSite{singular, -1, false, 0});
                return kTraceSingular;
            }
            tangent = tangentRaw.normalized();
            if (tangent.dot(hint) < 0.0) tangent = -tangent;
        }
        hint = tangent;

        Vec2 directionA;
        if (!vectorMapToParameter(tangent, current.duA, current.dvA, directionA)) {
            step *= 0.5;
            if (step < minimumStep) return kTraceNumerical;
            continue;
        }
        Vec2 stepUV = directionA * step;
        double boundaryScale = 1.0;
        bool boundaryA = false;
        if (stepUV.x < 0.0 && current.uA + stepUV.x < domainA.x) {
            boundaryScale = std::min(boundaryScale, (domainA.x - current.uA) / stepUV.x);
        }
        if (stepUV.x > 0.0 && current.uA + stepUV.x > domainA.y) {
            boundaryScale = std::min(boundaryScale, (domainA.y - current.uA) / stepUV.x);
        }
        if (stepUV.y < 0.0 && current.vA + stepUV.y < domainAV.x) {
            boundaryScale = std::min(boundaryScale, (domainAV.x - current.vA) / stepUV.y);
        }
        if (stepUV.y > 0.0 && current.vA + stepUV.y > domainAV.y) {
            boundaryScale = std::min(boundaryScale, (domainAV.y - current.vA) / stepUV.y);
        }
        if (boundaryScale < 1.0) {
            stepUV = stepUV * boundaryScale;
            boundaryA = true;
        }
        const double actualStep = step * boundaryScale;
        const double nextUA = current.uA + stepUV.x;
        const double nextVA = current.vA + stepUV.y;

        Vec2 directionB;
        Vec2 guessB{current.uB, current.vB};
        if (vectorMapToParameter(tangent, current.duB, current.dvB, directionB)) {
            guessB += directionB * actualStep;
            guessB.x = clamp_double(guessB.x, domainB.x, domainB.y);
            guessB.y = clamp_double(guessB.y, domainBV.x, domainBV.y);
        }

        Workspace::TracePoint next;
        const bool refined = refinePair4(surfaceA, surfaceB, nextUA, nextVA,
                                        guessB.x, guessB.y, options, scale, next);
        if (!refined || next.residual > 1.0e-9 * scale || !next.point.finite()) {
            step *= 0.5;
            if (step < minimumStep) return kTraceNumerical;
            continue;
        }

        const Vec3 nextTangentRaw = next.normalA.cross(next.normalB);
        if (nextTangentRaw.norm() > 0.0 && nextTangentRaw.finite()) {
            Vec3 nextTangent = nextTangentRaw.normalized();
            if (nextTangent.dot(tangent) < 0.0) nextTangent = -nextTangent;
            const Vec3 movement = next.point - current.point;
            if (movement.norm() > 1.0e-18 * scale) {
                const double turnCosine = nextTangent.dot(movement.normalized());
                if (turnCosine < 0.86) {
                    step *= 0.5;
                    if (step < minimumStep) return kTraceNumerical;
                    continue;
                }
            }
        }

        if (next.angle < kSingularAngle) {
            Workspace::TracePoint singular = next;
            refineSingularSite(surfaceA, surfaceB, options, scale, singular);
            singular.flags |= kFlagSingular;
            chain.points.push_back(singular);
            workspace.singularSites.push_back(
                Workspace::SingularSite{singular, -1, false, 0});
            return kTraceSingular;
        }

        Workspace::TracePoint chordSingular;
        if (!startAtSingular &&
            detectChordSingular(surfaceA, surfaceB, options, scale,
                                current, next, chordSingular)) {
            chordSingular.flags |= kFlagSingular;
            chain.points.push_back(chordSingular);
            workspace.singularSites.push_back(
                Workspace::SingularSite{chordSingular, -1, false, 0});
            return kTraceSingular;
        }

        if (next.angle < 1.0e-6) {
            step = std::max(minimumStep, step * 0.25);
        } else {
            step = std::min(baseStep, step * 1.4);
        }

        if (boundaryA) {
            next.flags |= kFlagSurfaceBoundaryA;
            chain.points.push_back(next);
            return kTraceBoundaryA;
        }

        int bEdge = -1;
        int bRectangleEdge = -1;
        if (next.uB <= domainB.x + parameterEps) {
            bEdge = 1; bRectangleEdge = 3;
        } else if (next.uB >= domainB.y - parameterEps) {
            bEdge = 1; bRectangleEdge = 1;
        } else if (next.vB <= domainBV.x + parameterEps) {
            bEdge = 1; bRectangleEdge = 0;
        } else if (next.vB >= domainBV.y - parameterEps) {
            bEdge = 1; bRectangleEdge = 2;
        }
        if (bEdge >= 0) {
            const Vec2 rectangle[4] = {
                {domainB.x, domainBV.x}, {domainB.y, domainBV.x},
                {domainB.y, domainBV.y}, {domainB.x, domainBV.y}};
            Workspace::TracePoint boundaryPoint;
            if (refineBoundaryPoint(surfaceA, surfaceB, next, 1,
                                   rectangle[bRectangleEdge],
                                   rectangle[(bRectangleEdge + 1) % 4],
                                   options, scale, boundaryPoint)) {
                next = boundaryPoint;
            }
            next.flags |= kFlagSurfaceBoundaryB;
            chain.points.push_back(next);
            return kTraceBoundaryB;
        }

        if (chain.points.size() >= 16) {
            const double closureRadius = std::max(1.0e-8 * scale, step * 2.0);
            if ((next.point - chain.points.front().point).norm() <= closureRadius) {
                chain.points.push_back(next);
                chain.closed = true;
                return kTraceClosed;
            }
        }

        if (checkOccupancy) {
            Workspace::OccSample occupied;
            if (occupancyNear(workspace, next.point, occupancyRadius, &occupied)) {
                next.flags |= kFlagOccupancy;
                chain.points.push_back(next);
                return kTraceOccupancy;
            }
        }

        chain.points.push_back(next);
    }

    if (!chain.points.empty()) chain.points.back().flags |= kFlagMaxSteps;
    return kTraceMax;
}

inline int traceSingularBranches(const NurbsSurface& surfaceA, const NurbsSurface& surfaceB,
                                const IntersectionOptions& options, double scale,
                                Workspace& workspace, int clusterId,
                                const Workspace::TracePoint& node) {
    Vec3 normal = node.normalA.normalized(Vec3{0.0, 0.0, 1.0});
    if (!normal.finite() || normal.norm2() <= 0.0) normal = Vec3{0.0, 0.0, 1.0};
    const Vec3 reference = std::abs(normal.z) < 0.9 ? Vec3{0.0, 0.0, 1.0}
                                                     : Vec3{1.0, 0.0, 0.0};
    const Vec3 tangent1 = normal.cross(reference).normalized();
    const Vec3 tangent2 = normal.cross(tangent1).normalized();
    const int directions = std::max(24, options.singularProbeDirections);
    const double probeRadius = options.singularProbeRadiusFactor * scale;

    workspace.scratchTrace.clear();
    workspace.scratchVec3.clear();
    workspace.clusterHints.clear();
    workspace.clusterCounts.clear();

    for (int radiusLevel = 0; radiusLevel < 2; ++radiusLevel) {
        const double radius = probeRadius * (radiusLevel == 0 ? 1.0 : 3.0);
        for (int directionIndex = 0; directionIndex < directions; ++directionIndex) {
            const double angle = kPi * 2.0 * static_cast<double>(directionIndex) /
                                 static_cast<double>(directions);
            const Vec3 direction = tangent1 * std::cos(angle) + tangent2 * std::sin(angle);
            Vec2 directionA;
            if (!vectorMapToParameter(direction, node.duA, node.dvA, directionA)) continue;
            const double probeUA = node.uA + directionA.x * radius;
            const double probeVA = node.vA + directionA.y * radius;
            const Vec2 domainA = surfaceA.domainU();
            const Vec2 domainAV = surfaceA.domainV();
            if (probeUA < domainA.x || probeUA > domainA.y ||
                probeVA < domainAV.x || probeVA > domainAV.y) {
                continue;
            }
            Vec2 directionB;
            Vec2 guessB{node.uB, node.vB};
            if (vectorMapToParameter(direction, node.duB, node.dvB, directionB)) {
                guessB += directionB * radius;
                guessB.x = clamp_double(guessB.x, surfaceB.domainU().x, surfaceB.domainU().y);
                guessB.y = clamp_double(guessB.y, surfaceB.domainV().x, surfaceB.domainV().y);
            }
            Workspace::TracePoint probe;
            if (!refinePair4(surfaceA, surfaceB, probeUA, probeVA, guessB.x, guessB.y,
                             options, scale, probe)) {
                continue;
            }
            if (probe.residual > 1.0e-9 * scale) continue;
            const Vec3 outgoing = probe.point - node.point;
            const double distance = outgoing.norm();
            if (distance < 0.2 * radius || distance > 8.0 * radius) continue;
            workspace.scratchTrace.push_back(probe);
            workspace.scratchVec3.push_back(outgoing.normalized());
        }
    }

    for (size_t probeIndex = 0; probeIndex < workspace.scratchVec3.size(); ++probeIndex) {
        const Vec3& direction = workspace.scratchVec3[probeIndex];
        int bestCluster = -1;
        double bestDot = 0.998;
        for (int cluster = 0; cluster < static_cast<int>(workspace.clusterHints.size()); ++cluster) {
            const double dot = direction.dot(workspace.clusterHints[static_cast<size_t>(cluster)]);
            if (dot > bestDot) {
                bestDot = dot;
                bestCluster = cluster;
            }
        }
        if (bestCluster < 0) {
            workspace.clusterHints.push_back(direction);
            workspace.clusterCounts.push_back(1);
        } else {
            const int count = workspace.clusterCounts[static_cast<size_t>(bestCluster)];
            const Vec3 mean = workspace.clusterHints[static_cast<size_t>(bestCluster)] *
                              static_cast<double>(count) + direction;
            workspace.clusterHints[static_cast<size_t>(bestCluster)] = mean.normalized();
            workspace.clusterCounts[static_cast<size_t>(bestCluster)] = count + 1;
        }
    }

    for (int cluster = 0; cluster < static_cast<int>(workspace.clusterHints.size()); ++cluster) {
        Workspace::Track& branch = acquireTrack(workspace, true);
        const int stop = traceDirection(surfaceA, surfaceB, options, scale, workspace,
                                        node, workspace.clusterHints[static_cast<size_t>(cluster)],
                                        options.traceSpacingFactor * scale, false, 0.0,
                                        true, branch);
        branch.leftSingular = clusterId;
        if (!branch.points.empty()) {
            branch.points.front().singularCluster = clusterId;
            branch.points.front().flags |= kFlagSingular;
        }
        (void)stop;
    }
    return static_cast<int>(workspace.clusterHints.size());
}

} // namespace detail
} // namespace gsb
