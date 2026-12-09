#pragma once

#include "gsb/engine_refine.hpp"

namespace gsb {
namespace detail {

struct ClipScratch {
    std::vector<ClipEvent> events;
    struct Break {
        double q = 0.0;
        Workspace::TracePoint point;
        int event = -1;
    };
    std::vector<Break> breaks;
    std::vector<Break> mergedBreaks;
    std::vector<unsigned char> intervalInside;
    std::vector<TriangleHitSeed> triangleHits;
};

inline ClipScratch& clipScratch(Workspace& workspace) {
    if (workspace.clipScratch == nullptr) {
        workspace.clipScratch = new ClipScratch();
    }
    return *static_cast<ClipScratch*>(workspace.clipScratch);
}

inline void getBoundaryEdge(const NurbsSurface& surface, const ClipEvent& event,
                           Vec2& start, Vec2& end) {
    const Vec2 domainU = surface.domainU();
    const Vec2 domainV = surface.domainV();
    if (event.loop < 0) {
        const Vec2 rectangle[4] = {
            {domainU.x, domainV.x}, {domainU.y, domainV.x},
            {domainU.y, domainV.y}, {domainU.x, domainV.y}};
        const int edge = clamp_double(event.edge, 0, 3);
        start = rectangle[edge];
        end = rectangle[(edge + 1) % 4];
        return;
    }
    const std::vector<Vec2>& loop = surface.trimLoops[static_cast<size_t>(event.loop)].points;
    const int edge = clamp_double(event.edge, 0, static_cast<int>(loop.size()) - 1);
    start = loop[static_cast<size_t>(edge)];
    end = loop[static_cast<size_t>((edge + 1) % loop.size())];
}

inline void addBoundaryCrossing(const Vec2& p0, const Vec2& p1, const Vec2& edgeStart,
                               const Vec2& edgeEnd, int segment, int side, int loop,
                               int edgeIndex, std::vector<ClipEvent>& events) {
    const Vec2 direction = p1 - p0;
    const Vec2 edge = edgeEnd - edgeStart;
    if (direction.norm2() <= 0.0 || edge.norm2() <= 0.0) return;
    const double denominator = direction.cross(edge);
    const double denominatorEps = 1.0e-14 * direction.norm() * edge.norm();
    const Vec2 relative = p0 - edgeStart;
    if (std::abs(denominator) <= denominatorEps) {
        if (std::abs(relative.cross(edge)) <= 1.0e-11 * edge.norm()) {
            if (pointOnSegment2(p0, edgeStart, edgeEnd, 1.0e-10)) {
                events.push_back({static_cast<double>(segment), 0.0, p0, side, loop, edgeIndex});
            }
            if (pointOnSegment2(p1, edgeStart, edgeEnd, 1.0e-10)) {
                events.push_back({static_cast<double>(segment) + 1.0, 1.0, p1, side, loop, edgeIndex});
            }
        }
        return;
    }
    const double t = -relative.cross(edge) / denominator;
    const double s = -relative.cross(direction) / denominator;
    const double eps = 1.0e-10;
    if (t < -eps || t > 1.0 + eps || s < -eps || s > 1.0 + eps) return;
    const double tc = clamp_double(t, 0.0, 1.0);
    const Vec2 point = p0 + direction * tc;
    events.push_back({static_cast<double>(segment) + tc, tc, point, side, loop, edgeIndex});
}

inline void collectClipEvents(const std::vector<Workspace::TracePoint>& points, bool sideA,
                             const NurbsSurface& surface, std::vector<ClipEvent>& events) {
    auto uvAt = [&](const Workspace::TracePoint& point) {
        return sideA ? Vec2{point.uA, point.vA} : Vec2{point.uB, point.vB};
    };
    const Vec2 domainU = surface.domainU();
    const Vec2 domainV = surface.domainV();
    const Vec2 rectangle[4] = {
        {domainU.x, domainV.x}, {domainU.y, domainV.x},
        {domainU.y, domainV.y}, {domainU.x, domainV.y}};
    const int segmentCount = static_cast<int>(points.size()) - 1;
    for (int segment = 0; segment < segmentCount; ++segment) {
        const Vec2 p0 = uvAt(points[static_cast<size_t>(segment)]);
        const Vec2 p1 = uvAt(points[static_cast<size_t>(segment + 1)]);
        for (int edge = 0; edge < 4; ++edge) {
            addBoundaryCrossing(p0, p1, rectangle[edge], rectangle[(edge + 1) % 4],
                                segment, sideA ? 0 : 1, -1, edge, events);
        }
        for (int loopIndex = 0; loopIndex < static_cast<int>(surface.trimLoops.size()); ++loopIndex) {
            const std::vector<Vec2>& loop = surface.trimLoops[static_cast<size_t>(loopIndex)].points;
            for (int edge = 0; edge < static_cast<int>(loop.size()); ++edge) {
                addBoundaryCrossing(p0, p1, loop[static_cast<size_t>(edge)],
                                    loop[static_cast<size_t>((edge + 1) % loop.size())],
                                    segment, sideA ? 0 : 1, loopIndex, edge, events);
            }
        }
    }
}

inline Workspace::TracePoint interpolateTracePoint(const std::vector<Workspace::TracePoint>& points,
                                                  double q) {
    const int last = static_cast<int>(points.size()) - 1;
    if (q <= 0.0) return points.front();
    if (q >= static_cast<double>(last)) return points.back();
    int segment = static_cast<int>(std::floor(q));
    segment = clamp_double(segment, 0, last - 1);
    const double t = q - static_cast<double>(segment);
    const Workspace::TracePoint& a = points[static_cast<size_t>(segment)];
    const Workspace::TracePoint& b = points[static_cast<size_t>(segment + 1)];
    Workspace::TracePoint result;
    result.uA = a.uA * (1.0 - t) + b.uA * t;
    result.vA = a.vA * (1.0 - t) + b.vA * t;
    result.uB = a.uB * (1.0 - t) + b.uB * t;
    result.vB = a.vB * (1.0 - t) + b.vB * t;
    result.point = a.point * (1.0 - t) + b.point * t;
    result.normalA = a.normalA * (1.0 - t) + b.normalA * t;
    result.normalB = a.normalB * (1.0 - t) + b.normalB * t;
    result.duA = a.duA * (1.0 - t) + b.duA * t;
    result.dvA = a.dvA * (1.0 - t) + b.dvA * t;
    result.duB = a.duB * (1.0 - t) + b.duB * t;
    result.dvB = a.dvB * (1.0 - t) + b.dvB * t;
    result.residual = a.residual * (1.0 - t) + b.residual * t;
    result.angle = a.angle * (1.0 - t) + b.angle * t;
    result.flags = t < 0.5 ? a.flags : b.flags;
    result.singularCluster = t < 0.5 ? a.singularCluster : b.singularCluster;
    return result;
}

inline bool boundaryConstraintResidual(const NurbsSurface& surfaceA, const NurbsSurface& surfaceB,
                                       const double x[4], double scale, int side,
                                       const Vec2& edgeStart, const Vec2& edgeEnd,
                                       double residual[4], double jacobian[4][4]) {
    const SurfaceEvaluation evalA = evaluateSurface(surfaceA, x[0], x[1], false);
    const SurfaceEvaluation evalB = evaluateSurface(surfaceB, x[2], x[3], false);
    if (!evalA.valid || !evalB.valid) return false;
    const Vec3 difference = evalA.position - evalB.position;
    residual[0] = difference.x / scale;
    residual[1] = difference.y / scale;
    residual[2] = difference.z / scale;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) jacobian[i][j] = 0.0;
    jacobian[0][0] = evalA.du.x / scale;
    jacobian[0][1] = evalA.dv.x / scale;
    jacobian[1][0] = evalA.du.y / scale;
    jacobian[1][1] = evalA.dv.y / scale;
    jacobian[2][0] = evalA.du.z / scale;
    jacobian[2][1] = evalA.dv.z / scale;
    jacobian[0][2] = -evalB.du.x / scale;
    jacobian[0][3] = -evalB.dv.x / scale;
    jacobian[1][2] = -evalB.du.y / scale;
    jacobian[1][3] = -evalB.dv.y / scale;
    jacobian[2][2] = -evalB.du.z / scale;
    jacobian[2][3] = -evalB.dv.z / scale;

    const Vec2 edge = edgeEnd - edgeStart;
    const double length = edge.norm();
    if (!(length > 0.0)) return false;
    const Vec2 uv = side == 0 ? Vec2{x[0], x[1]} : Vec2{x[2], x[3]};
    const double line = edge.cross(uv - edgeStart) / length;
    residual[3] = line;
    if (side == 0) {
        jacobian[3][0] = -edge.y / length;
        jacobian[3][1] = edge.x / length;
    } else {
        jacobian[3][2] = -edge.y / length;
        jacobian[3][3] = edge.x / length;
    }
    return finite_double(residual[0]) && finite_double(residual[3]);
}

inline bool refineBoundaryPoint(const NurbsSurface& surfaceA, const NurbsSurface& surfaceB,
                               const Workspace::TracePoint& start, int side,
                               const Vec2& edgeStart, const Vec2& edgeEnd,
                               const IntersectionOptions& options, double scale,
                               Workspace::TracePoint& output) {
    double x[4] = {start.uA, start.vA, start.uB, start.vB};
    const Vec2 domainAU = surfaceA.domainU();
    const Vec2 domainAV = surfaceA.domainV();
    const Vec2 domainBU = surfaceB.domainU();
    const Vec2 domainBV = surfaceB.domainV();
    const double domains[4][2] = {{domainAU.x, domainAU.y}, {domainAV.x, domainAV.y},
                                  {domainBU.x, domainBU.y}, {domainBV.x, domainBV.y}};
    double residual[4], jacobian[4][4];
    if (!boundaryConstraintResidual(surfaceA, surfaceB, x, scale, side,
                                    edgeStart, edgeEnd, residual, jacobian)) {
        output = start;
        return false;
    }
    double norm2 = 0.0;
    for (double value : residual) norm2 += value * value;
    const int iterations = std::min(options.maxNewtonIterations + 6, 24);
    for (int iteration = 0; iteration < iterations; ++iteration) {
        double rhs[4] = {-residual[0], -residual[1], -residual[2], -residual[3]};
        double delta[4] = {};
        double matrix[4][4];
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j) matrix[i][j] = jacobian[i][j];
        if (!solveLinear4(matrix, rhs, delta)) break;
        double alpha = 1.0;
        bool accepted = false;
        for (int line = 0; line < 10; ++line) {
            double candidate[4];
            for (int k = 0; k < 4; ++k)
                candidate[k] = clamp_double(x[k] + delta[k] * alpha, domains[k][0], domains[k][1]);
            double candidateResidual[4], candidateJacobian[4][4];
            if (boundaryConstraintResidual(surfaceA, surfaceB, candidate, scale, side,
                                            edgeStart, edgeEnd, candidateResidual,
                                            candidateJacobian)) {
                double candidateNorm2 = 0.0;
                for (double value : candidateResidual) candidateNorm2 += value * value;
                if (candidateNorm2 <= norm2 * (1.0 + 1.0e-13)) {
                    for (int k = 0; k < 4; ++k) x[k] = candidate[k];
                    for (int i = 0; i < 4; ++i) residual[i] = candidateResidual[i];
                    for (int i = 0; i < 4; ++i)
                        for (int j = 0; j < 4; ++j) jacobian[i][j] = candidateJacobian[i][j];
                    norm2 = candidateNorm2;
                    accepted = true;
                    break;
                }
            }
            alpha *= 0.5;
        }
        if (!accepted) break;
        if (norm2 <= 1.0e-26) break;
    }
    const bool filled = fillTracePoint(surfaceA, surfaceB, x[0], x[1], x[2], x[3], output);
    return filled && output.residual <= 1.0e-10 * scale;
}

inline ClippedArc& acquireArc(Workspace& workspace) {
    const int id = workspace.arcCount++;
    if (id >= static_cast<int>(workspace.arcs.size())) {
        workspace.arcs.push_back(ClippedArc{});
    }
    ClippedArc& arc = workspace.arcs[static_cast<size_t>(id)];
    arc.samples.clear();
    arc.closed = false;
    arc.start = ArcEndpoint{};
    arc.end = ArcEndpoint{};
    return arc;
}

inline void fillEndpointFromSample(ArcEndpoint& endpoint, const CorrespondenceSample& sample) {
    endpoint.position = sample.point;
    endpoint.uA = sample.uA; endpoint.vA = sample.vA;
    endpoint.uB = sample.uB; endpoint.vB = sample.vB;
}

inline void emitClippedRange(Workspace& workspace, const Workspace::Track& track,
                            ClipScratch& scratch, int beginBreak, int endBreak,
                            const NurbsSurface& surfaceA, const NurbsSurface& surfaceB,
                            const IntersectionOptions& options, double scale,
                            int sourceTrack) {
    if (endBreak <= beginBreak) return;
    ClippedArc& arc = acquireArc(workspace);
    arc.sourceTrack = sourceTrack;
    arc.touchesTrackStart =
        std::abs(scratch.breaks[static_cast<size_t>(beginBreak)].q) <= 1.0e-12;
    arc.touchesTrackEnd =
        std::abs(scratch.breaks[static_cast<size_t>(endBreak)].q -
                 static_cast<double>(track.points.size() - 1)) <= 1.0e-9;
    for (int breakIndex = beginBreak; breakIndex <= endBreak; ++breakIndex) {
        const ClipScratch::Break& breakRecord =
            scratch.breaks[static_cast<size_t>(breakIndex)];
        Workspace::TracePoint point = breakRecord.point;
        const int eventIndex = breakRecord.event;
        const bool isRangeStart = breakIndex == beginBreak;
        const bool isRangeEnd = breakIndex == endBreak;
        if (eventIndex >= 0) {
            const ClipEvent& event = scratch.events[static_cast<size_t>(eventIndex)];
            Vec2 edgeStart, edgeEnd;
            getBoundaryEdge(event.side == 0 ? surfaceA : surfaceB, event, edgeStart, edgeEnd);
            Workspace::TracePoint refined;
            if (refineBoundaryPoint(surfaceA, surfaceB, point, event.side,
                                    edgeStart, edgeEnd, options, scale, refined)) {
                point = refined;
            }
            if (isRangeStart || isRangeEnd) {
                ArcEndpoint& endpoint = isRangeStart ? arc.start : arc.end;
                endpoint.kind = event.loop < 0 ? ArcEndpointKind::SurfaceBoundary
                                              : ArcEndpointKind::TrimBoundary;
                endpoint.side = event.side;
                endpoint.edgeStart = edgeStart;
                endpoint.edgeEnd = edgeEnd;
            }
        } else if ((isRangeStart || isRangeEnd) && !track.points.empty()) {
            const Workspace::TracePoint& original =
                (isRangeStart ? track.points.front() : track.points.back());
            const int flags = original.flags;
            ArcEndpoint& endpoint = isRangeStart ? arc.start : arc.end;
            if (flags & (kFlagSurfaceBoundaryA | kFlagSurfaceBoundaryB)) {
                endpoint.kind = ArcEndpointKind::SurfaceBoundary;
            } else if (flags & kFlagSingular) {
                endpoint.kind = ArcEndpointKind::Singular;
                endpoint.singularCluster = original.singularCluster;
            }
        }

        CorrespondenceSample sample;
        sample.uA = point.uA; sample.vA = point.vA;
        sample.uB = point.uB; sample.vB = point.vB;
        sample.point = point.point;
        sample.residual = point.residual;
        sample.relativeError =
            point.residual / std::max(scale, point.point.norm());
        arc.samples.push_back(sample);
    }
    if (track.closed && beginBreak == 0 &&
        endBreak == static_cast<int>(scratch.breaks.size()) - 1 &&
        scratch.events.empty()) {
        arc.closed = true;
    }
    if (!arc.samples.empty()) {
        if (arc.start.kind == ArcEndpointKind::Regular)
            fillEndpointFromSample(arc.start, arc.samples.front());
        else
            fillEndpointFromSample(arc.start, arc.samples.front());
        if (arc.end.kind == ArcEndpointKind::Regular)
            fillEndpointFromSample(arc.end, arc.samples.back());
        else
            fillEndpointFromSample(arc.end, arc.samples.back());
        if (arc.start.kind == ArcEndpointKind::Singular && arc.start.singularCluster < 0)
            arc.start.singularCluster = track.leftSingular;
        if (arc.end.kind == ArcEndpointKind::Singular && arc.end.singularCluster < 0)
            arc.end.singularCluster = track.rightSingular;
    }
}

inline void mergeClosedSeamArcs(Workspace& workspace, int beginArc, int endArc) {
    int tailArc = -1;
    int headArc = -1;
    for (int arcIndex = beginArc; arcIndex < endArc; ++arcIndex) {
        ClippedArc& arc = workspace.arcs[static_cast<size_t>(arcIndex)];
        if (arc.samples.size() < 2) continue;
        if (arc.touchesTrackEnd) tailArc = arcIndex;
        if (arc.touchesTrackStart) headArc = arcIndex;
    }
    if (tailArc < 0 || headArc < 0 || tailArc == headArc) return;
    ClippedArc& merged = workspace.arcs[static_cast<size_t>(tailArc)];
    ClippedArc& seamHead = workspace.arcs[static_cast<size_t>(headArc)];
    for (const CorrespondenceSample& sample : seamHead.samples) {
        merged.samples.push_back(sample);
    }
    merged.end = seamHead.end;
    merged.closed = false;
    merged.touchesTrackStart = false;
    merged.touchesTrackEnd = false;
    seamHead.samples.clear();
    seamHead.touchesTrackStart = false;
    seamHead.touchesTrackEnd = false;
}

inline void clipTrack(Workspace& workspace, const Workspace::Track& track,
                     const NurbsSurface& surfaceA, const NurbsSurface& surfaceB,
                     const IntersectionOptions& options, double scale, int trackIndex) {
    if (track.points.size() < 2) return;
    ClipScratch& scratch = clipScratch(workspace);
    const int firstArc = workspace.arcCount;
    scratch.events.clear();
    collectClipEvents(track.points, true, surfaceA, scratch.events);
    collectClipEvents(track.points, false, surfaceB, scratch.events);
    std::sort(scratch.events.begin(), scratch.events.end(),
              [](const ClipEvent& a, const ClipEvent& b) { return a.q < b.q; });

    scratch.breaks.clear();
    for (int i = 0; i < static_cast<int>(track.points.size()); ++i) {
        scratch.breaks.push_back(ClipScratch::Break{
            static_cast<double>(i), track.points[static_cast<size_t>(i)], -1});
    }
    for (int i = 0; i < static_cast<int>(scratch.events.size()); ++i) {
        const ClipEvent& event = scratch.events[static_cast<size_t>(i)];
        ClipScratch::Break breakRecord;
        breakRecord.q = event.q;
        breakRecord.point = interpolateTracePoint(track.points, event.q);
        breakRecord.event = i;
        scratch.breaks.push_back(breakRecord);
    }
    std::sort(scratch.breaks.begin(), scratch.breaks.end(),
              [](const ClipScratch::Break& a, const ClipScratch::Break& b) {
                  return a.q < b.q;
              });
    scratch.mergedBreaks.clear();
    scratch.mergedBreaks.reserve(scratch.breaks.size());
    std::vector<ClipScratch::Break>& merged = scratch.mergedBreaks;
    for (const ClipScratch::Break& record : scratch.breaks) {
        if (!merged.empty() && std::abs(record.q - merged.back().q) <= 1.0e-9) {
            if (merged.back().event < 0 && record.event >= 0) {
                merged.back().event = record.event;
                merged.back().point = record.point;
            }
        } else {
            merged.push_back(record);
        }
    }
    scratch.breaks.swap(merged);

    const int breakCount = static_cast<int>(scratch.breaks.size());
    scratch.intervalInside.assign(static_cast<size_t>(std::max(0, breakCount - 1)), 0);
    for (int k = 0; k + 1 < breakCount; ++k) {
        const double middleQ = 0.5 * (scratch.breaks[static_cast<size_t>(k)].q +
                                      scratch.breaks[static_cast<size_t>(k + 1)].q);
        const Workspace::TracePoint middle = interpolateTracePoint(track.points, middleQ);
        const Vec2 uvA{middle.uA, middle.vA};
        const Vec2 uvB{middle.uB, middle.vB};
        scratch.intervalInside[static_cast<size_t>(k)] =
            insideTrimDomain(surfaceA, uvA) && insideTrimDomain(surfaceB, uvB) ? 1 : 0;
    }

    int begin = 0;
    for (int k = 0; k + 1 < breakCount; ++k) {
        if (!scratch.intervalInside[static_cast<size_t>(k)]) {
            emitClippedRange(workspace, track, scratch, begin, k,
                             surfaceA, surfaceB, options, scale, trackIndex);
            begin = k + 1;
        }
    }
    emitClippedRange(workspace, track, scratch, begin, breakCount - 1,
                     surfaceA, surfaceB, options, scale, trackIndex);
    if (track.closed && !scratch.events.empty()) {
        mergeClosedSeamArcs(workspace, firstArc, workspace.arcCount);
    }
}

inline void clipAllTracks(Workspace& workspace, const NurbsSurface& surfaceA,
                          const NurbsSurface& surfaceB, const IntersectionOptions& options,
                          double scale) {
    workspace.arcCount = 0;
    for (int trackIndex = 0; trackIndex < workspace.trackCount; ++trackIndex) {
        clipTrack(workspace, workspace.tracks[static_cast<size_t>(trackIndex)],
                  surfaceA, surfaceB, options, scale, trackIndex);
    }
}

} // namespace detail
} // namespace gsb
