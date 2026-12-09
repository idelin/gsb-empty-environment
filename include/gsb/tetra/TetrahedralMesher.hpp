#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace gsb::tetra {

using Index = std::uint32_t;
using RegionId = std::int32_t;

inline constexpr Index kInvalidIndex = std::numeric_limits<Index>::max();
inline constexpr RegionId kOutsideRegion = RegionId(-1);
inline constexpr RegionId kUnspecifiedRegion = std::numeric_limits<RegionId>::min();

struct Vec3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;

    friend constexpr bool operator==(const Vec3&, const Vec3&) = default;
};

/// A consistently oriented, closed constraint surface triangle.
///
/// `left_region` is the material on the side to which the CCW normal
/// (v0->v1 cross v0->v2) points.  `right_region` is the material on the
/// opposite side.  For a conventional outward-oriented solid boundary,
/// callers normally set `left_region = kOutsideRegion` and
/// `right_region = material_inside`.
struct SurfaceTriangle {
    Index v0 = 0;
    Index v1 = 0;
    Index v2 = 0;
    RegionId left_region = kUnspecifiedRegion;
    RegionId right_region = kOutsideRegion;

    constexpr SurfaceTriangle() = default;

    constexpr SurfaceTriangle(Index a, Index b, Index c, RegionId material_inside)
        : v0(a), v1(b), v2(c), left_region(kOutsideRegion), right_region(material_inside) {}

    constexpr SurfaceTriangle(
        Index a, Index b, Index c, RegionId left, RegionId right)
        : v0(a), v1(b), v2(c), left_region(left), right_region(right) {}
};

struct SurfaceInput {
    std::span<const Vec3> vertices;
    std::span<const SurfaceTriangle> triangles;
    RegionId outside_region = kOutsideRegion;
    bool validate_intersections = true;

    constexpr SurfaceInput() = default;

    constexpr SurfaceInput(
        std::span<const Vec3> vertex_data,
        std::span<const SurfaceTriangle> triangle_data,
        RegionId outside = kOutsideRegion,
        bool intersections = true)
        : vertices(vertex_data)
        , triangles(triangle_data)
        , outside_region(outside)
        , validate_intersections(intersections) {}
};

enum class Status : std::uint8_t {
    Ok = 0,
    InvalidArgument,
    EmptyInput,
    NonFiniteCoordinate,
    DegenerateTriangle,
    DuplicateVertex,
    IndexOutOfRange,
    NonManifoldEdge,
    OpenBoundary,
    InconsistentOrientation,
    SelfIntersection,
    DegenerateGeometry,
    InvalidRegion,
    ConstraintRecoveryFailed,
    TopologyFailure,
    CapacityExceeded,
    InternalError
};

const char* status_name(Status status) noexcept;

/// Four positively oriented output vertices and the owning material region.
struct Tetrahedron {
    std::array<Index, 4> v{};
    RegionId region = kOutsideRegion;

    constexpr bool operator==(const Tetrahedron&) const = default;
};

/// One entry for each output triangular face.  A boundary face has
/// `neighbor == kInvalidIndex`.
struct FaceLink {
    Index tetra = kInvalidIndex;
    std::uint8_t local_face = 0;
    Index neighbor = kInvalidIndex;
    std::uint8_t neighbor_face = 0;

    constexpr bool operator==(const FaceLink&) const = default;
};

/// An output triangle that is contained in one input constraint triangle.
/// `input_triangle` indexes `SurfaceInput::triangles`.
struct ConstraintPatch {
    Index input_triangle = kInvalidIndex;
    std::array<Index, 3> v{};
    Index tetra = kInvalidIndex;
    std::uint8_t local_face = 0;

    constexpr bool operator==(const ConstraintPatch&) const = default;
};

struct RegionVolume {
    RegionId region = kOutsideRegion;
    double volume = 0.0;
    std::uint64_t tetrahedra = 0;

    constexpr bool operator==(const RegionVolume&) const = default;
};

struct MeshStatistics {
    std::uint64_t input_vertices = 0;
    std::uint64_t input_triangles = 0;
    std::uint64_t output_vertices = 0;
    std::uint64_t output_tetrahedra = 0;
    std::uint64_t boundary_faces = 0;
    std::uint64_t constraint_patches = 0;
    std::uint64_t steiner_vertices = 0;
    std::uint64_t fallback_repairs = 0;
};

/// Reusable result storage.  Calling `clear()` never releases capacity.
struct Mesh {
    std::vector<Vec3> vertices;
    std::vector<Tetrahedron> tetrahedra;
    std::vector<FaceLink> face_links;
    std::vector<ConstraintPatch> constraint_patches;
    std::vector<RegionVolume> region_volumes;
    MeshStatistics statistics{};

    void clear() noexcept;
    void reserve(
        std::size_t vertices,
        std::size_t tetrahedra,
        std::size_t input_triangles = 0);
    bool empty() const noexcept { return tetrahedra.empty(); }
};

/// Scratch storage owned by a mesher.  Reusing the same Workspace across
/// calls avoids all dynamic allocations once its capacities are sufficient.
struct Workspace {
    struct Impl;
    Impl* impl = nullptr;

    Workspace();
    ~Workspace();
    Workspace(Workspace&&) noexcept;
    Workspace& operator=(Workspace&&) noexcept;
    Workspace(const Workspace&) = delete;
    Workspace& operator=(const Workspace&) = delete;

    void reserve(
        const SurfaceInput& input,
        Mesh& output,
        std::size_t extra_vertices = 0);
    void reset() noexcept;
    std::size_t dynamic_allocations() const noexcept;
};

struct BuildOptions {
    bool validate_intersections = true;
    bool recover_constraints = true;
    bool allow_steiner_points = true;
    std::size_t max_steiner_points = 262144;
    std::size_t max_recovery_rounds = 64;
};

/// Single-threaded, dependency-free exact tetrahedralization front end.
///
/// The mesher never calls a global allocator during `build()` when the
/// Workspace and Mesh capacities have been preconfigured.
class TetrahedralMesher {
public:
    TetrahedralMesher() = default;

    Status build(
        const SurfaceInput& input,
        Mesh& output,
        Workspace& workspace,
        const BuildOptions& options = {});

    Status build(
        const SurfaceInput& input,
        Mesh& output,
        const BuildOptions& options = {});

    /// Performs all capacity acquisition outside the steady-state path.
    void reserve(
        const SurfaceInput& input,
        Mesh& output,
        Workspace& workspace,
        const BuildOptions& options = {});

    Status last_status() const noexcept { return last_status_; }
    const Workspace& internal_workspace() const noexcept { return workspace_; }
    Workspace& internal_workspace() noexcept { return workspace_; }

private:
    Workspace workspace_;
    Status last_status_ = Status::Ok;
};

} // namespace gsb::tetra
