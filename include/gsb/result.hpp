#pragma once

#include "gsb/nurbs.hpp"

#include <string>
#include <vector>

namespace gsb {

enum class SolveStatus {
    Ok = 0,
    InvalidInput = 1,
    InternalNumericalFailure = 2
};

enum class NodeKind {
    RegularAnchor = 0,
    SurfaceBoundary = 1,
    TrimBoundary = 2,
    Tangency = 3,
    Saddle = 4,
    Cusp = 5,
    IsolatedContact = 6,
    SingularJunction = 7
};

inline const char* nodeKindName(NodeKind kind) {
    switch (kind) {
        case NodeKind::RegularAnchor: return "regular_loop_anchor";
        case NodeKind::SurfaceBoundary: return "surface_boundary";
        case NodeKind::TrimBoundary: return "trim_boundary";
        case NodeKind::Tangency: return "tangency";
        case NodeKind::Saddle: return "saddle";
        case NodeKind::Cusp: return "cusp";
        case NodeKind::IsolatedContact: return "isolated_contact";
        case NodeKind::SingularJunction: return "singular_junction";
    }
    return "unknown";
}

struct CorrespondenceSample {
    double uA = 0.0;
    double vA = 0.0;
    double uB = 0.0;
    double vB = 0.0;
    Vec3 point;
    double residual = 0.0;
    double relativeError = 0.0;
};

enum class ArcEndpointKind {
    Regular = 0,
    SurfaceBoundary = 1,
    TrimBoundary = 2,
    Singular = 3
};

struct ArcEndpoint {
    ArcEndpointKind kind = ArcEndpointKind::Regular;
    int singularCluster = -1;
    Vec3 position;
    double uA = 0.0, vA = 0.0, uB = 0.0, vB = 0.0;
    int side = 0;
    Vec2 edgeStart;
    Vec2 edgeEnd;
};

struct ClippedArc {
    std::vector<CorrespondenceSample> samples;
    bool closed = false;
    ArcEndpoint start;
    ArcEndpoint end;
    int sourceTrack = -1;
    bool touchesTrackStart = false;
    bool touchesTrackEnd = false;
};

struct ClipEvent {
    double q = 0.0;
    double t = 0.0;
    Vec2 point;
    int side = 0;
    int loop = -1;
    int edge = -1;
};

struct ContactPoint {
    Vec3 point;
    double uA = 0.0, vA = 0.0;
    double uB = 0.0, vB = 0.0;
    double residual = 0.0;
    NodeKind kind = NodeKind::IsolatedContact;
    int nodeId = -1;
};

struct OverlapRegion {
    int id = 0;
    Vec3 representative;
    std::vector<int> boundaryCurveIds;
    std::vector<Vec2> domainAOutline;
    std::vector<Vec2> domainBOutline;
    double areaParameterA = 0.0;
    double areaParameterB = 0.0;
};

struct TopologyNode {
    int id = -1;
    NodeKind kind = NodeKind::RegularAnchor;
    Vec3 position;
    double uA = 0.0, vA = 0.0;
    double uB = 0.0, vB = 0.0;
    double singularStrength = 0.0;
    std::vector<int> incidentEdges;
    std::vector<int> incidentCurves;
};

struct TopologyEdge {
    int id = -1;
    int startNode = -1;
    int endNode = -1;
    int curveId = -1;
    bool closedLoop = false;
    int sampleBegin = 0;
    int sampleEnd = 0;
};

struct IntersectionCurve {
    int id = -1;
    bool closed = false;
    bool overlapBoundary = false;
    std::vector<CorrespondenceSample> samples;
};

struct IntersectionResult {
    SolveStatus status = SolveStatus::Ok;
    std::string error;
    double solveMilliseconds = 0.0;
    int candidateSeedCount = 0;
    int refinedSeedCount = 0;
    int tracedTrackCount = 0;
    int singularNodeCount = 0;
    int clippedArcCount = 0;
    std::vector<IntersectionCurve> curves;
    std::vector<TopologyNode> nodes;
    std::vector<TopologyEdge> edges;
    std::vector<ContactPoint> contacts;
    std::vector<OverlapRegion> overlaps;

    void clear() {
        status = SolveStatus::Ok;
        error.clear();
        solveMilliseconds = 0.0;
        candidateSeedCount = 0;
        refinedSeedCount = 0;
        tracedTrackCount = 0;
        singularNodeCount = 0;
        clippedArcCount = 0;
        curves.clear();
        nodes.clear();
        edges.clear();
        contacts.clear();
        overlaps.clear();
    }
};

struct IntersectionOptions {
    int meshResolutionU = 72;
    int meshResolutionV = 72;
    int maxNewtonIterations = 18;
    double relativeTolerance = 1.0e-12;
    double traceSpacingFactor = 0.0060;
    double minStepFactor = 1.0e-7;
    int maxTraceSamples = 120000;
    int singularProbeDirections = 96;
    double singularProbeRadiusFactor = 0.006;
    double seedLinkRadiusFactor = 0.018;
    bool buildTopology = true;
    bool detectOverlap = true;
};

struct Workspace {
    std::vector<Vec3> meshPositionsA;
    std::vector<Vec3> meshPositionsB;
    std::vector<Vec2> meshUvA;
    std::vector<Vec2> meshUvB;
    std::vector<int> meshTrianglesA;
    std::vector<int> meshTrianglesB;

    struct BvhNode {
        Box3 bounds;
        int left = -1;
        int right = -1;
        int triangle = -1;
    };
    std::vector<BvhNode> bvhA;
    std::vector<BvhNode> bvhB;
    std::vector<int> bvhOrder;
    std::vector<int> bvhStack;

    struct Seed {
        double uA = 0, vA = 0, uB = 0, vB = 0;
        Vec3 point;
        double residual = 0.0;
        double angle = 0.0;
        int source = 0;
    };
    std::vector<Seed> seeds;
    std::vector<int> unionParent;
    std::vector<int> unionRank;

    struct TracePoint {
        double uA = 0, vA = 0, uB = 0, vB = 0;
        Vec3 point;
        Vec3 normalA;
        Vec3 normalB;
        Vec3 duA;
        Vec3 dvA;
        Vec3 duB;
        Vec3 dvB;
        double residual = 0.0;
        double angle = 1.0;
        int flags = 0;
        int singularCluster = -1;
    };
    struct Track {
        std::vector<TracePoint> points;
        bool closed = false;
        bool branchTrack = false;
        int leftStop = 0;
        int rightStop = 0;
        int leftSingular = -1;
        int rightSingular = -1;
    };
    std::vector<Track> tracks;
    std::vector<TracePoint> seedPoints;

    struct SingularSite {
        TracePoint point;
        int cluster = -1;
        bool processed = false;
        int probeClusters = 0;
    };
    std::vector<SingularSite> singularSites;
    std::vector<TracePoint> singularNodes;
    std::vector<ClippedArc> arcs;
    int arcCount = 0;
    int trackCount = 0;

    struct OccSample {
        Vec3 position;
        int track = -1;
        int index = -1;
    };
    std::vector<OccSample> occupancy;
    std::vector<int> occupancyHead;
    std::vector<int> occupancyNext;
    double occupancyCell = 1.0;
    Vec3 occupancyOrigin{0.0, 0.0, 0.0};

    std::vector<double> scratchDoubles;
    std::vector<Vec2> scratchVec2;
    std::vector<Vec3> scratchVec3;
    std::vector<TracePoint> scratchTrace;
    std::vector<Vec3> clusterHints;
    std::vector<int> clusterCounts;
    void* clipScratch = nullptr;

    Workspace() = default;
    Workspace(const Workspace&) = delete;
    Workspace& operator=(const Workspace&) = delete;

    void clearTransient() {
        meshPositionsA.clear(); meshPositionsB.clear();
        meshUvA.clear(); meshUvB.clear();
        meshTrianglesA.clear(); meshTrianglesB.clear();
        bvhA.clear(); bvhB.clear(); bvhOrder.clear(); bvhStack.clear();
        seeds.clear();
        seedPoints.clear();
        unionParent.clear();
        unionRank.clear();
        tracks.clear();
        singularSites.clear();
        singularNodes.clear();
        arcs.clear();
        arcCount = 0;
        trackCount = 0;
        occupancy.clear(); occupancyHead.clear(); occupancyNext.clear();
        scratchDoubles.clear(); scratchVec2.clear();
    }

    ~Workspace();
};

inline SolveStatus intersectSurfaces(const NurbsSurface& surfaceA,
                             const NurbsSurface& surfaceB,
                             const IntersectionOptions& options,
                             Workspace& workspace,
                             IntersectionResult& result);

} // namespace gsb
