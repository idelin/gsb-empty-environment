#pragma once

#include "gsb/engine_trace.hpp"

#include <cmath>
#include <vector>

namespace gsb {

inline Workspace::~Workspace() {
    delete static_cast<detail::ClipScratch*>(clipScratch);
}

namespace detail {

inline bool arcsSimilar(const ClippedArc& first, const ClippedArc& second,
                       double scale, double spacingFactor) {
    if (first.samples.size() < 2 || second.samples.size() < 2) return false;
    const double tolerance = std::max(1.0e-5 * scale, 2.0 * spacingFactor * scale);
    const int countFirst = static_cast<int>(first.samples.size());
    const int countSecond = static_cast<int>(second.samples.size());
    if (std::abs(countFirst - countSecond) >
        std::max(16, std::max(countFirst, countSecond) / 3)) {
        return false;
    }
    constexpr int checks = 11;
    for (int check = 0; check < checks; ++check) {
        const double fraction = static_cast<double>(check) / static_cast<double>(checks - 1);
        const int indexFirst = clamp_double(
            std::lround(fraction * static_cast<double>(countFirst - 1)), 0, countFirst - 1);
        const int indexNormal = clamp_double(
            std::lround(fraction * static_cast<double>(countSecond - 1)), 0, countSecond - 1);
        const int indexReversed = clamp_double(
            std::lround((1.0 - fraction) * static_cast<double>(countSecond - 1)),
            0, countSecond - 1);
        const double normalDistance =
            (first.samples[static_cast<size_t>(indexFirst)].point -
             second.samples[static_cast<size_t>(indexNormal)].point).norm();
        const double reversedDistance =
            (first.samples[static_cast<size_t>(indexFirst)].point -
             second.samples[static_cast<size_t>(indexReversed)].point).norm();
        if (std::min(normalDistance, reversedDistance) > tolerance) return false;
    }
    return true;
}

inline bool surfacesExactlyEqual(const NurbsSurface& first, const NurbsSurface& second) {
    if (first.degreeU != second.degreeU || first.degreeV != second.degreeV ||
        first.controlU != second.controlU || first.controlV != second.controlV ||
        first.knotsU != second.knotsU || first.knotsV != second.knotsV ||
        first.controlPoints != second.controlPoints || first.weights != second.weights ||
        first.trimLoops.size() != second.trimLoops.size()) {
        return false;
    }
    for (size_t i = 0; i < first.trimLoops.size(); ++i) {
        if (first.trimLoops[i].points != second.trimLoops[i].points) return false;
    }
    return true;
}

} // namespace detail

inline SolveStatus intersectSurfaces(const NurbsSurface& surfaceA,
                                   const NurbsSurface& surfaceB,
                                   const IntersectionOptions& options,
                                   Workspace& workspace,
                                   IntersectionResult& result) {
    const double startTime = detail::nowMilliseconds();
    result.status = SolveStatus::Ok;
    result.error.clear();
    result.solveMilliseconds = 0.0;
    result.candidateSeedCount = 0;
    result.refinedSeedCount = 0;
    result.tracedTrackCount = 0;
    result.singularNodeCount = 0;
    result.clippedArcCount = 0;
    result.edges.clear();
    result.contacts.clear();
    result.overlaps.clear();

    int curveCount = 0;
    int nodeCount = 0;
    auto acquireCurve = [&]() -> IntersectionCurve& {
        if (curveCount == static_cast<int>(result.curves.size())) {
            result.curves.push_back(IntersectionCurve{});
        }
        IntersectionCurve& curve = result.curves[static_cast<size_t>(curveCount++)];
        curve.id = curveCount - 1;
        curve.closed = false;
        curve.overlapBoundary = false;
        curve.samples.clear();
        return curve;
    };
    auto acquireNode = [&](NodeKind kind) -> TopologyNode& {
        if (nodeCount == static_cast<int>(result.nodes.size())) {
            result.nodes.push_back(TopologyNode{});
        }
        TopologyNode& node = result.nodes[static_cast<size_t>(nodeCount++)];
        node.id = nodeCount - 1;
        node.kind = kind;
        node.position = Vec3{};
        node.uA = node.vA = node.uB = node.vB = 0.0;
        node.singularStrength = 0.0;
        node.incidentEdges.clear();
        node.incidentCurves.clear();
        return node;
    };

    const ValidationError validationA = validateSurface(surfaceA);
    const ValidationError validationB = validateSurface(surfaceB);
    if (!validationA.ok) {
        result.status = SolveStatus::InvalidInput;
        result.error = "Surface A: " + validationA.message;
        result.solveMilliseconds = detail::nowMilliseconds() - startTime;
        return SolveStatus::InvalidInput;
    }
    if (!validationB.ok) {
        result.status = SolveStatus::InvalidInput;
        result.error = "Surface B: " + validationB.message;
        result.solveMilliseconds = detail::nowMilliseconds() - startTime;
        return SolveStatus::InvalidInput;
    }

    const Box3 boundsA = surfaceA.controlBounds();
    const Box3 boundsB = surfaceB.controlBounds();
    Box3 worldBounds;
    worldBounds.add(boundsA);
    worldBounds.add(boundsB);
    const double rawDiagonal = worldBounds.diagonal();
    double scale = std::max(1.0, rawDiagonal);
    if (!finite_double(rawDiagonal)) {
        scale = std::max({1.0, std::abs(worldBounds.min.x), std::abs(worldBounds.min.y),
                          std::abs(worldBounds.min.z), std::abs(worldBounds.max.x),
                          std::abs(worldBounds.max.y), std::abs(worldBounds.max.z)});
    }

    if (options.detectOverlap && detail::surfacesExactlyEqual(surfaceA, surfaceB)) {
        const int loopCount = std::max(1, static_cast<int>(surfaceA.trimLoops.size()));
        for (int loopIndex = 0; loopIndex < loopCount; ++loopIndex) {
            std::vector<Vec2> rectangle;
            const std::vector<Vec2>* polygon = nullptr;
            if (surfaceA.trimLoops.empty()) {
                const Vec2 domainU = surfaceA.domainU();
                const Vec2 domainV = surfaceA.domainV();
                rectangle = {{domainU.x, domainV.x}, {domainU.y, domainV.x},
                             {domainU.y, domainV.y}, {domainU.x, domainV.y}};
                polygon = &rectangle;
            } else {
                polygon = &surfaceA.trimLoops[static_cast<size_t>(loopIndex)].points;
            }
            IntersectionCurve& curve = acquireCurve();
            curve.closed = true;
            curve.overlapBoundary = true;
            constexpr int subdivisionsPerEdge = 24;
            for (int edge = 0; edge < static_cast<int>(polygon->size()); ++edge) {
                const Vec2 start = (*polygon)[static_cast<size_t>(edge)];
                const Vec2 end = (*polygon)[static_cast<size_t>((edge + 1) % polygon->size())];
                for (int sample = 0; sample < subdivisionsPerEdge; ++sample) {
                    const double t = static_cast<double>(sample) /
                                    static_cast<double>(subdivisionsPerEdge);
                    const Vec2 uv = start * (1.0 - t) + end * t;
                    const SurfaceEvaluation evalA = evaluateSurface(surfaceA, uv.x, uv.y, false);
                    const SurfaceEvaluation evalB = evaluateSurface(surfaceB, uv.x, uv.y, false);
                    CorrespondenceSample correspondence;
                    correspondence.uA = uv.x; correspondence.vA = uv.y;
                    correspondence.uB = uv.x; correspondence.vB = uv.y;
                    correspondence.point = evalA.position;
                    correspondence.residual = (evalA.position - evalB.position).norm();
                    correspondence.relativeError =
                        relative_coincidence_error(evalA.position, evalB.position, scale);
                    curve.samples.push_back(correspondence);
                }
            }
            TopologyNode& anchor = acquireNode(NodeKind::RegularAnchor);
            anchor.position = curve.samples.front().point;
            anchor.uA = curve.samples.front().uA;
            anchor.vA = curve.samples.front().vA;
            anchor.uB = curve.samples.front().uB;
            anchor.vB = curve.samples.front().vB;
            TopologyEdge edge;
            edge.id = static_cast<int>(result.edges.size());
            edge.startNode = anchor.id;
            edge.endNode = anchor.id;
            edge.curveId = curve.id;
            edge.closedLoop = true;
            edge.sampleBegin = 0;
            edge.sampleEnd = static_cast<int>(curve.samples.size()) - 1;
            result.edges.push_back(edge);
            anchor.incidentEdges.push_back(edge.id);
            anchor.incidentCurves.push_back(curve.id);
            OverlapRegion overlap;
            overlap.id = loopIndex;
            overlap.representative = curve.samples.front().point;
            overlap.boundaryCurveIds.push_back(curve.id);
            overlap.domainAOutline = *polygon;
            overlap.domainBOutline = *polygon;
            double area = 0.0;
            for (int i = 0; i < static_cast<int>(polygon->size()); ++i) {
                area += (*polygon)[static_cast<size_t>(i)].cross(
                    (*polygon)[static_cast<size_t>((i + 1) % polygon->size())]);
            }
            overlap.areaParameterA = 0.5 * std::abs(area);
            overlap.areaParameterB = overlap.areaParameterA;
            result.overlaps.push_back(std::move(overlap));
        }
        result.curves.resize(static_cast<size_t>(curveCount));
        result.nodes.resize(static_cast<size_t>(nodeCount));
        result.solveMilliseconds = detail::nowMilliseconds() - startTime;
        return SolveStatus::Ok;
    }

    workspace.meshPositionsA.clear();
    workspace.meshPositionsB.clear();
    workspace.meshUvA.clear();
    workspace.meshUvB.clear();
    workspace.meshTrianglesA.clear();
    workspace.meshTrianglesB.clear();
    workspace.bvhA.clear();
    workspace.bvhB.clear();
    workspace.bvhOrder.clear();
    workspace.bvhStack.clear();
    workspace.seeds.clear();
    workspace.seedPoints.clear();
    workspace.singularSites.clear();
    workspace.singularNodes.clear();
    workspace.occupancy.clear();
    workspace.occupancyHead.clear();
    workspace.occupancyNext.clear();
    workspace.scratchDoubles.clear();
    workspace.scratchVec2.clear();
    workspace.scratchVec3.clear();
    workspace.scratchTrace.clear();
    workspace.clusterHints.clear();
    workspace.clusterCounts.clear();
    workspace.unionParent.clear();
    workspace.unionRank.clear();
    workspace.trackCount = 0;
    workspace.arcCount = 0;

    const int spansU = detail::countNonzeroKnotSpans(
        surfaceA.knotsU, surfaceA.degreeU, surfaceA.controlU);
    const int spansV = detail::countNonzeroKnotSpans(
        surfaceA.knotsV, surfaceA.degreeV, surfaceA.controlV);
    const int resolutionU = std::max(options.meshResolutionU, std::min(192, spansU * 2));
    const int resolutionV = std::max(options.meshResolutionV, std::min(192, spansV * 2));
    detail::tessellateSurface(surfaceA, resolutionU, resolutionV,
                              workspace.meshPositionsA, workspace.meshUvA,
                              workspace.meshTrianglesA);
    const int spansBU = detail::countNonzeroKnotSpans(
        surfaceB.knotsU, surfaceB.degreeU, surfaceB.controlU);
    const int spansBV = detail::countNonzeroKnotSpans(
        surfaceB.knotsV, surfaceB.degreeV, surfaceB.controlV);
    const int resolutionBU = std::max(options.meshResolutionU, std::min(192, spansBU * 2));
    const int resolutionBV = std::max(options.meshResolutionV, std::min(192, spansBV * 2));
    detail::tessellateSurface(surfaceB, resolutionBU, resolutionBV,
                              workspace.meshPositionsB, workspace.meshUvB,
                              workspace.meshTrianglesB);
    detail::buildBvh(workspace, workspace.meshPositionsA, workspace.meshTrianglesA,
                     workspace.bvhA);
    detail::buildBvh(workspace, workspace.meshPositionsB, workspace.meshTrianglesB,
                     workspace.bvhB);
    Box3 meshBounds;
    for (const Vec3& position : workspace.meshPositionsA) meshBounds.add(position);
    for (const Vec3& position : workspace.meshPositionsB) meshBounds.add(position);
    const double meshDiagonal = meshBounds.diagonal();
    if (finite_double(meshDiagonal) && meshDiagonal > 0.0) {
        scale = std::max(1.0, meshDiagonal);
    }

    workspace.occupancyCell = std::max(
        1.0e-7 * scale, options.traceSpacingFactor * scale * 2.5);
    workspace.occupancyOrigin = worldBounds.min;
    workspace.occupancyHead.assign(1 << 16, -1);

    detail::ClipScratch& clipData = detail::clipScratch(workspace);
    const double proximityTolerance = std::max(2.0e-4 * scale, 1.0e-12);
    for (int triangleAId = 0;
         triangleAId < static_cast<int>(workspace.meshTrianglesA.size() / 3);
         ++triangleAId) {
        const detail::TriangleGeometry triangleA = detail::makeTriangleGeometry(
            workspace.meshPositionsA, workspace.meshUvA,
            workspace.meshTrianglesA, triangleAId);
        const Box3 triangleBoxA = detail::triangleBounds(triangleA.position);
        workspace.bvhStack.clear();
        workspace.bvhStack.push_back(0);
        while (!workspace.bvhStack.empty()) {
            const int nodeId = workspace.bvhStack.back();
            workspace.bvhStack.pop_back();
            const Workspace::BvhNode& nodeB = workspace.bvhB[static_cast<size_t>(nodeId)];
            if (!detail::boxesOverlap(triangleBoxA, nodeB.bounds, 1.0e-12 * scale)) continue;
            if (nodeB.triangle < 0) {
                if (nodeB.left >= 0) workspace.bvhStack.push_back(nodeB.left);
                if (nodeB.right >= 0) workspace.bvhStack.push_back(nodeB.right);
                continue;
            }
            const int triangleBId = nodeB.triangle;
            const detail::TriangleGeometry triangleB = detail::makeTriangleGeometry(
                workspace.meshPositionsB, workspace.meshUvB,
                workspace.meshTrianglesB, triangleBId);
            clipData.triangleHits.clear();
            detail::collectTriangleIntersectionSeeds(
                triangleA, triangleB, scale, clipData.triangleHits);
            if (!clipData.triangleHits.empty()) {
                const detail::TriangleHitSeed& hit = clipData.triangleHits.front();
                Workspace::Seed seed;
                seed.uA = hit.uvA.x; seed.vA = hit.uvA.y;
                seed.uB = hit.uvB.x; seed.vB = hit.uvB.y;
                seed.point = hit.point;
                seed.source = 0;
                workspace.seeds.push_back(seed);
            }
            else {
                const detail::TriangleClosest closest =
                    detail::triangleClosestPair(triangleA, triangleB);
                if (closest.distance <= proximityTolerance && finite_double(closest.distance)) {
                    Workspace::Seed seed;
                    seed.uA = closest.uvA.x; seed.vA = closest.uvA.y;
                    seed.uB = closest.uvB.x; seed.vB = closest.uvB.y;
                    seed.point = (closest.pointA + closest.pointB) * 0.5;
                    seed.residual = closest.distance;
                    seed.source = 1;
                    workspace.seeds.push_back(seed);
                }
            }
        }
    }
    result.candidateSeedCount = static_cast<int>(workspace.seeds.size());

    const double occupancyRadius = std::max(
        1.0e-6 * scale, options.traceSpacingFactor * scale * 2.5);
    int refinedSeedCount = 0;
    for (const Workspace::Seed& seed : workspace.seeds) {
        if (detail::occupancyNear(workspace, seed.point, occupancyRadius)) continue;
        Workspace::TracePoint seedPoint;
        if (!detail::refinePair4(surfaceA, surfaceB, seed.uA, seed.vA, seed.uB, seed.vB,
                                 options, scale, seedPoint)) {
            continue;
        }
        ++refinedSeedCount;
        if (detail::occupancyNear(workspace, seedPoint.point, occupancyRadius)) continue;
        const Vec3 tangentRaw = seedPoint.normalA.cross(seedPoint.normalB);
        if (seedPoint.angle < detail::kSingularAngle || tangentRaw.norm() <= 0.0) {
            Workspace::Track& track = detail::acquireTrack(workspace, false);
            track.points.push_back(seedPoint);
            Workspace::TracePoint singular = seedPoint;
            detail::refineSingularSite(surfaceA, surfaceB, options, scale, singular);
            singular.flags |= kFlagSingular;
            track.points.back() = singular;
            workspace.singularSites.push_back(
                Workspace::SingularSite{singular, -1, false, 0});
            const int trackId = workspace.trackCount - 1;
            for (int i = 0; i < static_cast<int>(track.points.size()); ++i) {
                detail::occupancyAdd(workspace,
                    Workspace::OccSample{track.points[static_cast<size_t>(i)].point,
                                         trackId, i});
            }
            continue;
        }
        const Vec3 tangent = tangentRaw.normalized();
        Workspace::Track& forward = detail::acquireTrack(workspace, false);
        const int firstTrackId = workspace.trackCount - 1;
        detail::traceDirection(surfaceA, surfaceB, options, scale, workspace,
                               seedPoint, tangent, 0.0, true, occupancyRadius,
                               false, forward);
        if (forward.closed) {
            for (int i = 0; i < static_cast<int>(forward.points.size()); ++i) {
                detail::occupancyAdd(workspace,
                    Workspace::OccSample{forward.points[static_cast<size_t>(i)].point,
                                         firstTrackId, i});
            }
        } else {
            Workspace::Track& backward = detail::acquireTrack(workspace, false);
            const int secondTrackId = workspace.trackCount - 1;
            detail::traceDirection(surfaceA, surfaceB, options, scale, workspace,
                                   seedPoint, -tangent, 0.0, true, occupancyRadius,
                                   false, backward);
            Workspace::Track& combined = workspace.tracks[static_cast<size_t>(secondTrackId)];
            std::reverse(combined.points.begin(), combined.points.end());
            Workspace::Track& first = workspace.tracks[static_cast<size_t>(firstTrackId)];
            for (int i = 1; i < static_cast<int>(first.points.size()); ++i) {
                combined.points.push_back(first.points[static_cast<size_t>(i)]);
            }
            first.points.clear();
            for (int i = 0; i < static_cast<int>(combined.points.size()); ++i) {
                detail::occupancyAdd(workspace,
                    Workspace::OccSample{combined.points[static_cast<size_t>(i)].point,
                                         secondTrackId, i});
            }
        }
    }
    result.refinedSeedCount = refinedSeedCount;
    result.tracedTrackCount = workspace.trackCount;

    const double singularMergeTolerance = std::max(1.0e-5 * scale, 1.0e-12);
    for (int siteIndex = 0; siteIndex < static_cast<int>(workspace.singularSites.size()); ++siteIndex) {
        Workspace::SingularSite& site = workspace.singularSites[static_cast<size_t>(siteIndex)];
        if (site.cluster >= 0) continue;
        const int clusterId = static_cast<int>(workspace.singularNodes.size());
        workspace.singularNodes.push_back(site.point);
        for (int other = siteIndex; other < static_cast<int>(workspace.singularSites.size()); ++other) {
            Workspace::SingularSite& otherSite =
                workspace.singularSites[static_cast<size_t>(other)];
            if (otherSite.cluster >= 0) continue;
            if ((otherSite.point.point - site.point.point).norm() <= singularMergeTolerance) {
                otherSite.cluster = clusterId;
            }
        }
    }
    result.singularNodeCount = static_cast<int>(workspace.singularNodes.size());

    for (int clusterId = 0;
         clusterId < static_cast<int>(workspace.singularNodes.size()); ++clusterId) {
        detail::traceSingularBranches(surfaceA, surfaceB, options, scale, workspace,
                                      clusterId,
                                      workspace.singularNodes[static_cast<size_t>(clusterId)]);
    }

    const double largeProbeRadius =
        3.0 * options.singularProbeRadiusFactor * scale;
    const double singularSupersedeRadius = std::max({
        1.0e-4 * scale,
        12.0 * options.traceSpacingFactor * scale,
        4.0 * largeProbeRadius});
    for (int trackIndex = 0; trackIndex < workspace.trackCount; ++trackIndex) {
        Workspace::Track& track = workspace.tracks[static_cast<size_t>(trackIndex)];
        if (track.branchTrack || track.points.size() < 2) continue;
        bool superseded =
            (track.points.front().flags & kFlagSingular) ||
            (track.points.back().flags & kFlagSingular);
        if (!superseded) {
            for (const Workspace::TracePoint& point : track.points) {
                for (const Workspace::TracePoint& singular : workspace.singularNodes) {
                    if ((point.point - singular.point).norm() <= singularSupersedeRadius) {
                        superseded = true;
                        break;
                    }
                }
                if (superseded) break;
            }
        }
        if (superseded) track.points.clear();
    }

    detail::clipAllTracks(workspace, surfaceA, surfaceB, options, scale);

    workspace.unionParent.clear();
    for (int arcIndex = 0; arcIndex < workspace.arcCount; ++arcIndex) {
        const ClippedArc& candidate = workspace.arcs[static_cast<size_t>(arcIndex)];
        if (candidate.samples.size() < 2) continue;
        bool duplicate = false;
        for (int acceptedIndex : workspace.unionParent) {
            if (detail::arcsSimilar(candidate,
                                     workspace.arcs[static_cast<size_t>(acceptedIndex)],
                                     scale, options.traceSpacingFactor)) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) workspace.unionParent.push_back(arcIndex);
    }

    workspace.unionRank.assign(workspace.singularNodes.size(), -1);
    for (int clusterId = 0;
         clusterId < static_cast<int>(workspace.singularNodes.size()); ++clusterId) {
        const Workspace::TracePoint& singular =
            workspace.singularNodes[static_cast<size_t>(clusterId)];
        TopologyNode& node = acquireNode(NodeKind::SingularJunction);
        node.position = singular.point;
        node.uA = singular.uA; node.vA = singular.vA;
        node.uB = singular.uB; node.vB = singular.vB;
        node.singularStrength = singular.angle;
        workspace.unionRank[static_cast<size_t>(clusterId)] = node.id;
    }

    auto resolveEndpoint = [&](const ArcEndpoint& endpoint,
                              const CorrespondenceSample& sample) -> int {
        if (endpoint.kind == ArcEndpointKind::Singular) {
            const int clusterId = endpoint.singularCluster;
            if (clusterId >= 0 && clusterId < static_cast<int>(workspace.unionRank.size()) &&
                workspace.unionRank[static_cast<size_t>(clusterId)] >= 0) {
                return workspace.unionRank[static_cast<size_t>(clusterId)];
            }
            int bestCluster = -1;
            double bestDistance = singularMergeTolerance;
            for (int id = 0; id < static_cast<int>(workspace.singularNodes.size()); ++id) {
                const double distance =
                    (workspace.singularNodes[static_cast<size_t>(id)].point - sample.point).norm();
                if (distance <= bestDistance) {
                    bestDistance = distance;
                    bestCluster = id;
                }
            }
            if (bestCluster >= 0) {
                return workspace.unionRank[static_cast<size_t>(bestCluster)];
            }
            TopologyNode& node = acquireNode(NodeKind::SingularJunction);
            node.position = sample.point;
            node.uA = sample.uA; node.vA = sample.vA;
            node.uB = sample.uB; node.vB = sample.vB;
            return node.id;
        }
        if (endpoint.kind == ArcEndpointKind::TrimBoundary ||
            endpoint.kind == ArcEndpointKind::SurfaceBoundary) {
            const NodeKind wanted = endpoint.kind == ArcEndpointKind::TrimBoundary
                                        ? NodeKind::TrimBoundary
                                        : NodeKind::SurfaceBoundary;
            const double nodeTolerance = std::max(1.0e-7 * scale, 1.0e-12);
            int existing = -1;
            double bestDistance = nodeTolerance;
            for (int id = 0; id < nodeCount; ++id) {
                if (result.nodes[static_cast<size_t>(id)].kind != wanted) continue;
                const double distance =
                    (result.nodes[static_cast<size_t>(id)].position - sample.point).norm();
                if (distance <= bestDistance) {
                    bestDistance = distance;
                    existing = id;
                }
            }
            if (existing >= 0) return result.nodes[static_cast<size_t>(existing)].id;
            TopologyNode& node = acquireNode(wanted);
            node.position = sample.point;
            node.uA = sample.uA; node.vA = sample.vA;
            node.uB = sample.uB; node.vB = sample.vB;
            return node.id;
        }
        TopologyNode& node = acquireNode(NodeKind::RegularAnchor);
        node.position = sample.point;
        node.uA = sample.uA; node.vA = sample.vA;
        node.uB = sample.uB; node.vB = sample.vB;
        return node.id;
    };

    for (int acceptedArc : workspace.unionParent) {
        ClippedArc& arc = workspace.arcs[static_cast<size_t>(acceptedArc)];
        if (arc.samples.size() < 2) continue;
        IntersectionCurve& curve = acquireCurve();
        curve.closed = arc.closed;
        curve.samples = arc.samples;
        if (curve.closed) {
            const CorrespondenceSample& first = curve.samples.front();
            TopologyNode& anchor = acquireNode(NodeKind::RegularAnchor);
            anchor.position = first.point;
            anchor.uA = first.uA; anchor.vA = first.vA;
            anchor.uB = first.uB; anchor.vB = first.vB;
            TopologyEdge edge;
            edge.id = static_cast<int>(result.edges.size());
            edge.startNode = anchor.id;
            edge.endNode = anchor.id;
            edge.curveId = curve.id;
            edge.closedLoop = true;
            edge.sampleBegin = 0;
            edge.sampleEnd = static_cast<int>(curve.samples.size()) - 1;
            result.edges.push_back(edge);
            anchor.incidentEdges.push_back(edge.id);
            anchor.incidentCurves.push_back(curve.id);
        } else {
            const int startNode = resolveEndpoint(arc.start, curve.samples.front());
            const int endNode = resolveEndpoint(arc.end, curve.samples.back());
            TopologyEdge edge;
            edge.id = static_cast<int>(result.edges.size());
            edge.startNode = startNode;
            edge.endNode = endNode;
            edge.curveId = curve.id;
            edge.closedLoop = false;
            edge.sampleBegin = 0;
            edge.sampleEnd = static_cast<int>(curve.samples.size()) - 1;
            result.edges.push_back(edge);
            result.nodes[static_cast<size_t>(startNode)].incidentEdges.push_back(edge.id);
            result.nodes[static_cast<size_t>(startNode)].incidentCurves.push_back(curve.id);
            result.nodes[static_cast<size_t>(endNode)].incidentEdges.push_back(edge.id);
            result.nodes[static_cast<size_t>(endNode)].incidentCurves.push_back(curve.id);
        }
    }

    for (int clusterId = 0;
         clusterId < static_cast<int>(workspace.singularNodes.size()); ++clusterId) {
        const int nodeId = workspace.unionRank[static_cast<size_t>(clusterId)];
        if (nodeId < 0 || nodeId >= nodeCount) continue;
        TopologyNode& node = result.nodes[static_cast<size_t>(nodeId)];
        const int degree = static_cast<int>(node.incidentEdges.size());
        if (degree == 0) {
            node.kind = NodeKind::IsolatedContact;
            ContactPoint contact;
            contact.point = node.position;
            contact.uA = node.uA; contact.vA = node.vA;
            contact.uB = node.uB; contact.vB = node.vB;
            contact.residual = node.singularStrength;
            contact.kind = NodeKind::IsolatedContact;
            contact.nodeId = node.id;
            result.contacts.push_back(contact);
        } else if (degree >= 4) {
            node.kind = NodeKind::Saddle;
        } else if (degree == 2) {
            node.kind = NodeKind::Cusp;
        } else {
            node.kind = NodeKind::SingularJunction;
        }
    }

    result.curves.resize(static_cast<size_t>(curveCount));
    result.nodes.resize(static_cast<size_t>(nodeCount));
    result.clippedArcCount = static_cast<int>(workspace.unionParent.size());
    result.solveMilliseconds = detail::nowMilliseconds() - startTime;
    return SolveStatus::Ok;
}

} // namespace gsb
