#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace gsb {

inline constexpr uint32_t GSB_INVALID_ID = UINT32_MAX;

enum class BooleanOp : uint8_t { Union = 0, Intersection = 1, Difference = 2 };

enum class Status : int {
    Ok = 0,
    InvalidArgument = 1,
    NonFiniteCoordinate = 2,
    DegenerateTriangle = 3,
    EdgeNotClosed = 4,
    NonManifoldEdge = 5,
    InconsistentOrientation = 6,
    NonManifoldVertex = 7,
    DisconnectedVertexContact = 8,
    CapacityExceeded = 9,
    InvalidResultTopology = 10,
    InternalError = 11
};

struct Vec3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

struct Mesh {
    std::vector<Vec3> vertices;
    std::vector<std::array<uint32_t, 3>> triangles;
};

struct Metrics {
    double volume = 0.0;
    double area = 0.0;
    uint32_t vertexCount = 0;
    uint32_t triangleCount = 0;
    uint32_t componentCount = 0;
    bool closedManifold = false;
    bool noSelfIntersection = false;
    double maxPlaneDeviation = 0.0;
};

struct ValidationReport {
    bool finite = true;
    bool closed = false;
    bool manifoldEdges = false;
    bool consistentOrientation = false;
    bool manifoldVertices = false;
    bool componentEuler = false;
    bool noSelfIntersection = false;
    uint32_t boundaryEdges = 0;
    uint32_t nonManifoldEdges = 0;
    uint32_t components = 0;
    std::string message;
};

struct EngineConfig {
    double weldDistance = 1.0e-11;
    double planeTolerance = 1.0e-12;
    double intersectionTolerance = 1.0e-14;
    uint32_t maxRawVertices = 4'000'000;
    uint32_t maxFragments = 4'000'000;
    bool validateInputs = true;
    bool checkInputSelfIntersection = false;
    bool mergeCoplanar = true;
    bool verifyOutput = true;
    bool splitSharedVertices = true;
    bool refineTJunction = true;
};

const char* statusName(Status status);
bool isOk(Status status);

Status validateMesh(const Mesh& mesh, ValidationReport& report,
                    bool checkSelfIntersection = false,
                    const EngineConfig& config = EngineConfig{});

Metrics computeMetrics(const Mesh& mesh);

class Workspace {
public:
    Workspace() = default;
    explicit Workspace(EngineConfig config) : config_(config) {}

    const EngineConfig& config() const { return config_; }
    void setConfig(EngineConfig config) { config_ = config; }
    void clearRun();
    size_t approximateBytes() const;

private:
    friend class BooleanEngine;
    EngineConfig config_;

public:
    // Reusable implementation scratch. These are intentionally compact and reused
    // across runs; callers normally only pass a Workspace to BooleanEngine.
    std::vector<Vec3> pointPool;
    std::vector<uint32_t> pointRemap;
    std::vector<uint32_t> dsuParent;
    std::vector<uint32_t> sortOrder;
    std::vector<std::array<int64_t, 3>> cellKeys;
    std::vector<uint32_t> cellOrder;
    std::vector<uint32_t> groupStart;
    std::vector<uint8_t> usedPoint;

    struct BvhNode {
        Vec3 mn;
        Vec3 mx;
        uint32_t child0 = 0;
        uint32_t child1 = 0;
    };
    struct Bvh {
        std::vector<BvhNode> nodes;
        std::vector<uint32_t> order;
        std::vector<uint32_t> stack;
        void clear() { nodes.clear(); order.clear(); stack.clear(); }
    };
    Bvh bvhA;
    Bvh bvhB;
    std::vector<uint32_t> queryStack;

    struct LineSeed {
        uint32_t triangleGid;
        uint32_t node0;
        uint32_t node1;
        uint32_t pairId;
    };
    std::vector<LineSeed> lineSeeds;
    std::vector<std::vector<uint32_t>> seedsByTriangle;

    struct ContactRec {
        uint32_t triangleA = UINT32_MAX;
        uint32_t triangleB = UINT32_MAX;
        int8_t orientationSign = 1;
        uint8_t polygonCount = 0;
        std::array<uint32_t, 6> polygonIds{};
    };
    std::vector<ContactRec> contacts;
    std::vector<std::vector<uint32_t>> contactsByTriangle;

    struct Candidate {
        uint32_t sourceGid;
        std::array<uint32_t, 3> vertex;
        Vec3 representative;
        uint8_t classification = 0;
        int8_t contactSign = 0;
        uint32_t contactOther = UINT32_MAX;
    };
    std::vector<Candidate> candidates;

    struct OutputEdge {
        uint64_t key;
        uint32_t tri;
        uint32_t local;
    };
    std::vector<OutputEdge> outputEdges;
    std::vector<uint32_t> outputEdgeOrder;
    std::vector<uint32_t> keptTriangles;
    std::vector<uint32_t> mergeRoot;
    std::vector<uint32_t> mergeQueue;
    std::vector<uint32_t> loopVertices;
    std::vector<int32_t> loopOrientation;
    std::vector<uint8_t> edgeRedundant;
    std::vector<std::array<uint32_t, 3>> mergeTriangles;
    std::vector<uint32_t> boundaryVisit;
    uint64_t pairCandidates = 0;
    uint64_t pairCoplanar = 0;
    uint64_t pairSegments = 0;
    uint64_t cutSeeds = 0;
};

class BooleanEngine {
public:
    BooleanEngine() = default;
    explicit BooleanEngine(EngineConfig config) : config_(config) {}

    const EngineConfig& config() const { return config_; }
    void setConfig(EngineConfig config) { config_ = config; }

    Status execute(const Mesh& meshA, const Mesh& meshB, BooleanOp op,
                   Mesh& out, Metrics& metrics, Workspace* workspace = nullptr);

    Status executeIntoOwnedWorkspace(const Mesh& a, const Mesh& b, BooleanOp op,
                                    Mesh& out, Metrics& metrics) {
        return execute(a, b, op, out, metrics, &ownedWorkspace_);
    }

    Workspace& ownedWorkspace() { return ownedWorkspace_; }

private:
    EngineConfig config_;
    Workspace ownedWorkspace_;
};

Status booleanOperation(const Mesh& a, const Mesh& b, BooleanOp op,
                         Mesh& out, Metrics& metrics,
                         const EngineConfig& config = EngineConfig{});

struct GsbMeshView {
    const double* vertices;
    uint32_t vertexCount;
    const uint32_t* triangles;
    uint32_t triangleCount;
};

struct GsbResult {
    double* vertices = nullptr;
    uint32_t vertexCount = 0;
    uint32_t vertexCapacity = 0;
    uint32_t* triangles = nullptr;
    uint32_t triangleCount = 0;
    uint32_t triangleCapacity = 0;
    double volume = 0.0;
    double area = 0.0;
    int status = 0;
};

struct GsbBooleanHandle;
GsbBooleanHandle* gsb_create(const EngineConfig* config = nullptr);
void gsb_destroy(GsbBooleanHandle* handle);
int gsb_execute(GsbBooleanHandle* handle, const GsbMeshView* a, const GsbMeshView* b,
                int operation, GsbResult* result);
void gsb_result_release(GsbResult* result);

} // namespace gsb
