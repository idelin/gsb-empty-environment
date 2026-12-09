#include "gsb/tetra/TetrahedralMesher.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <span>
#include <vector>

static void add_box_mesh(
    std::array<gsb::tetra::Vec3, 8>& vertices,
    std::array<gsb::tetra::SurfaceTriangle, 12>& triangles,
    double min_x,
    double min_y,
    double min_z,
    double max_x,
    double max_y,
    double max_z,
    bool inward) {
    vertices = {{
        {min_x, min_y, min_z}, {max_x, min_y, min_z},
        {max_x, max_y, min_z}, {min_x, max_y, min_z},
        {min_x, min_y, max_z}, {max_x, min_y, max_z},
        {max_x, max_y, max_z}, {min_x, max_y, max_z},
    }};
    const std::array<gsb::tetra::SurfaceTriangle, 12> outward{{
        {0, 2, 1, 0}, {0, 3, 2, 0},
        {4, 5, 6, 0}, {4, 6, 7, 0},
        {0, 1, 5, 0}, {0, 5, 4, 0},
        {1, 2, 6, 0}, {1, 6, 5, 0},
        {2, 3, 7, 0}, {2, 7, 6, 0},
        {3, 0, 4, 0}, {3, 4, 7, 0},
    }};
    if (!inward) {
        triangles = outward;
    } else {
        for (std::size_t i = 0; i < outward.size(); ++i) {
            triangles[i] = gsb::tetra::SurfaceTriangle{
                outward[i].v0, outward[i].v2, outward[i].v1, 0};
        }
    }
}

static int run_cube() {
    using gsb::tetra::SurfaceTriangle;
    using gsb::tetra::Vec3;
    const std::array<Vec3, 8> vertices{{
        {0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {1.0, 1.0, 0.0}, {0.0, 1.0, 0.0},
        {0.0, 0.0, 1.0}, {1.0, 0.0, 1.0}, {1.0, 1.0, 1.0}, {0.0, 1.0, 1.0},
    }};
    const std::array<SurfaceTriangle, 12> triangles{{
        {0, 2, 1, 0}, {0, 3, 2, 0},
        {4, 5, 6, 0}, {4, 6, 7, 0},
        {0, 1, 5, 0}, {0, 5, 4, 0},
        {1, 2, 6, 0}, {1, 6, 5, 0},
        {2, 3, 7, 0}, {2, 7, 6, 0},
        {3, 0, 4, 0}, {3, 4, 7, 0},
    }};
    const gsb::tetra::SurfaceInput input{
        std::span<const Vec3>(vertices),
        std::span<const SurfaceTriangle>(triangles),
    };
    gsb::tetra::Mesh mesh;
    gsb::tetra::TetrahedralMesher mesher;
    gsb::tetra::Workspace workspace;
    mesher.reserve(input, mesh, workspace);
    const auto status = mesher.build(input, mesh, workspace);
    if (status != gsb::tetra::Status::Ok) {
        std::printf("cube failed: %s\n", gsb::tetra::status_name(status));
        return 10;
    }
    double volume = 0.0;
    for (const auto& region : mesh.region_volumes) {
        volume += region.volume;
    }
    if (std::fabs(volume - 1.0) > 1.0e-13) {
        std::printf("cube volume wrong: %.17g\n", volume);
        return 11;
    }
    std::printf("cube ok: v=%zu t=%zu f=%zu\n", mesh.vertices.size(),
                mesh.tetrahedra.size(), mesh.face_links.size());
    return 0;
}

static int run_hollow_cube() {
    using gsb::tetra::SurfaceTriangle;
    using gsb::tetra::Vec3;
    std::array<Vec3, 8> outer_vertices{};
    std::array<SurfaceTriangle, 12> outer_triangles{};
    std::array<Vec3, 8> inner_vertices{};
    std::array<SurfaceTriangle, 12> inner_triangles{};
    add_box_mesh(outer_vertices, outer_triangles, 0.0, 0.0, 0.0,
                 3.0, 3.0, 3.0, false);
    add_box_mesh(inner_vertices, inner_triangles, 1.0, 1.0, 1.0,
                 2.0, 2.0, 2.0, true);
    std::vector<Vec3> vertices;
    std::vector<SurfaceTriangle> triangles;
    vertices.reserve(16);
    triangles.reserve(24);
    for (const Vec3& p : outer_vertices) vertices.push_back(p);
    for (const SurfaceTriangle& t : outer_triangles) triangles.push_back(t);
    for (const Vec3& p : inner_vertices) vertices.push_back(p);
    for (const SurfaceTriangle& t : inner_triangles) {
        triangles.push_back({gsb::tetra::Index(t.v0 + 8),
                             gsb::tetra::Index(t.v1 + 8),
                             gsb::tetra::Index(t.v2 + 8),
                             t.left_region, t.right_region});
    }
    const gsb::tetra::SurfaceInput input{
        std::span<const Vec3>(vertices),
        std::span<const SurfaceTriangle>(triangles),
    };
    gsb::tetra::Mesh mesh;
    gsb::tetra::TetrahedralMesher mesher;
    gsb::tetra::Workspace workspace;
    mesher.reserve(input, mesh, workspace, gsb::tetra::BuildOptions{});
    const auto status = mesher.build(input, mesh, workspace);
    if (status != gsb::tetra::Status::Ok) {
        std::printf("hollow cube failed: %s\n",
                    gsb::tetra::status_name(status));
        return 20;
    }
    double volume = 0.0;
    for (const auto& region : mesh.region_volumes) volume += region.volume;
    if (std::fabs(volume - 19.0) > 1.0e-12) {
        std::printf("hollow cube volume wrong: %.17g\n", volume);
        return 21;
    }
    std::printf("hollow cube ok: v=%zu t=%zu\n", mesh.vertices.size(),
                mesh.tetrahedra.size());
    return 0;
}

int main() {
    using gsb::tetra::SurfaceTriangle;
    using gsb::tetra::Vec3;

    const std::array<Vec3, 4> vertices{{
        {0.0, 0.0, 0.0},
        {1.0, 0.0, 0.0},
        {0.0, 1.0, 0.0},
        {0.0, 0.0, 1.0},
    }};
    const std::array<SurfaceTriangle, 4> triangles{{
        {0, 2, 1, 0},
        {0, 1, 3, 0},
        {1, 2, 3, 0},
        {0, 3, 2, 0},
    }};
    const gsb::tetra::SurfaceInput input{
        std::span<const Vec3>(vertices),
        std::span<const SurfaceTriangle>(triangles),
    };
    gsb::tetra::Mesh mesh;
    gsb::tetra::TetrahedralMesher mesher;
    gsb::tetra::Workspace workspace;
    mesher.reserve(input, mesh, workspace);
    const auto status = mesher.build(input, mesh, workspace);
    if (status != gsb::tetra::Status::Ok) {
        std::printf("tetrahedron failed: %s\n",
                    gsb::tetra::status_name(status));
        return 1;
    }
    if (mesh.tetrahedra.size() != 4 || mesh.face_links.size() != 16) {
        std::printf("tetrahedron counts wrong: %zu %zu\n",
                    mesh.tetrahedra.size(), mesh.face_links.size());
        return 2;
    }
    double volume = 0.0;
    for (const auto& region : mesh.region_volumes) {
        volume += region.volume;
    }
    if (std::fabs(volume - (1.0 / 6.0)) > 1.0e-14) {
        std::printf("tetrahedron volume wrong: %.17g\n", volume);
        return 3;
    }
    std::printf("ok: tetrahedron v=%zu t=%zu\n", mesh.vertices.size(),
                mesh.tetrahedra.size());
    int result = run_cube();
    if (result != 0) return result;
    return run_hollow_cube();
}
