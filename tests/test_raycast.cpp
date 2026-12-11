#include "wtr/raycast.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using wtr::Mesh;
using wtr::Ray;
using wtr::RayResult;
using wtr::Scene;
using wtr::TriangleIndices;
using wtr::Vec3;

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void check_near(double actual, double expected, double tolerance,
                const std::string& message) {
    if (!(std::abs(actual - expected) <= tolerance)) {
        std::cerr << "FAIL: " << message << " actual=" << actual
                  << " expected=" << expected << '\n';
        ++failures;
    }
}

Vec3 add(Vec3 a, Vec3 b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}

Vec3 scale(Vec3 a, double s) {
    return {a.x * s, a.y * s, a.z * s};
}

double dot(Vec3 a, Vec3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}

Vec3 sub(Vec3 a, Vec3 b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}

Mesh cube_mesh(double ox = 0.0, double oy = 0.0, double oz = 0.0,
               double side = 1.0) {
    Mesh mesh;
    mesh.vertices = {
        {ox, oy, oz},             {ox + side, oy, oz},
        {ox + side, oy + side, oz}, {ox, oy + side, oz},
        {ox, oy, oz + side},      {ox + side, oy, oz + side},
        {ox + side, oy + side, oz + side},
        {ox, oy + side, oz + side},
    };
    mesh.triangles = {
        {0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7},
        {0, 1, 5}, {0, 5, 4}, {1, 2, 6}, {1, 6, 5},
        {2, 3, 7}, {2, 7, 6}, {3, 0, 4}, {3, 4, 7},
    };
    return mesh;
}

void check_hit_geometry(const Ray& ray, const RayResult& result) {
    check(result.has_hit, "expected a hit");
    if (!result.has_hit) {
        return;
    }
    check(result.first_hit.triangle_index != wtr::kInvalidTriangle,
          "hit triangle id is invalid");
    check(result.first_hit.t >= ray.t_min - 1e-12 &&
              result.first_hit.t <= ray.t_max + 1e-12,
          "hit t outside interval");
    const double bsum = result.first_hit.barycentric[0] +
                        result.first_hit.barycentric[1] +
                        result.first_hit.barycentric[2];
    check_near(bsum, 1.0, 1e-13, "barycentric sum");
}

void test_errors_and_validation() {
    Scene scene;
    Mesh mesh = cube_mesh();
    check(scene.build(std::move(mesh)) == wtr::Status::ok, "cube build");

    Ray zero;
    zero.origin = {0.5, 0.5, -1.0};
    zero.direction = {0.0, 0.0, 0.0};
    const RayResult zero_result = scene.intersect(zero);
    check(zero_result.status == wtr::Status::zero_direction,
          "zero direction status");
    check(!zero_result.has_hit && zero_result.penetration_count == 0,
          "zero direction result");

    Ray bad_interval;
    bad_interval.origin = {0.5, 0.5, -1.0};
    bad_interval.direction = {0.0, 0.0, 1.0};
    bad_interval.t_min = 2.0;
    bad_interval.t_max = 1.0;
    check(scene.intersect(bad_interval).status ==
              wtr::Status::invalid_interval,
          "bad interval status");

    Ray nan_interval = bad_interval;
    nan_interval.t_min = std::numeric_limits<double>::quiet_NaN();
    nan_interval.t_max = 1.0;
    check(scene.intersect(nan_interval).status ==
              wtr::Status::invalid_interval,
          "NaN interval status");

    Ray nan_origin = bad_interval;
    nan_origin.t_min = 0.0;
    nan_origin.origin.x = std::numeric_limits<double>::quiet_NaN();
    check(scene.intersect(nan_origin).status ==
              wtr::Status::non_finite_input,
          "non-finite ray status");

    Mesh invalid;
    invalid.vertices = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
    invalid.triangles = {{0, 1, 3}};
    check(scene.build(std::move(invalid)) == wtr::Status::invalid_mesh,
          "invalid index status");
    check(scene.empty(), "failed build clears scene");
}

void test_first_hit_and_barycentric() {
    Mesh mesh;
    mesh.vertices = {{-2.0, -2.0, 0.0}, {4.0, -2.0, 0.0},
                     {0.0, 5.0, 0.0}};
    mesh.triangles = {{0, 1, 2}};
    Scene scene;
    check(scene.build(std::move(mesh)) == wtr::Status::ok, "triangle build");

    const Ray ray{{0.0, 0.0, 1.0}, {0.0, 0.0, -1.0}, 0.0,
                  std::numeric_limits<double>::infinity()};
    const RayResult result = scene.intersect(ray);
    check(result.status == wtr::Status::ok, "triangle status");
    check(result.has_hit, "triangle hit");
    check(result.penetration_count == 1, "triangle count");
    check(result.first_hit.triangle_index == 0, "triangle id");
    check_near(result.first_hit.t, 1.0, 1e-14, "triangle t");
    check_hit_geometry(ray, result);
}

void test_shared_edge() {
    Mesh mesh;
    mesh.vertices = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, -1, 0}};
    mesh.triangles = {{0, 1, 2}, {1, 0, 3}};
    Scene scene;
    check(scene.build(std::move(mesh)) == wtr::Status::ok, "edge build");

    const Ray ray{{0.25, -1.0, 1.0}, {0.0, 1.0, -1.0}, 0.0, 2.0};
    const RayResult result = scene.intersect(ray);
    check(result.status == wtr::Status::ok, "edge status");
    check(result.has_hit, "edge hit");
    check(result.penetration_count == 1, "shared edge counted once");
    check(result.first_hit.triangle_index == 0,
          "shared edge owner is lowest triangle id");
    check_near(result.first_hit.t, 1.0, 1e-14, "edge t");
    check_near(result.first_hit.barycentric[0], 0.75, 1e-13,
               "edge bary a");
    check_near(result.first_hit.barycentric[1], 0.25, 1e-13,
               "edge bary b");
    check_near(result.first_hit.barycentric[2], 0.0, 1e-13,
               "edge bary c");
}

void test_shared_vertex() {
    Scene scene;
    Mesh mesh = cube_mesh();
    check(scene.build(std::move(mesh)) == wtr::Status::ok, "cube build");

    const Ray corner_ray{{-1.0, -1.0, -1.0}, {1.0, 1.0, 1.0}, 0.0,
                         std::numeric_limits<double>::infinity()};
    const RayResult corner = scene.intersect(corner_ray);
    check(corner.has_hit, "corner hit");
    check(corner.penetration_count == 2,
          "cube diagonal through two corners counts two faces");
    check(corner.first_hit.triangle_index == 0,
          "corner owner is lowest incident triangle");
    check_near(corner.first_hit.t, 1.0, 1e-13, "corner t");
    check_near(corner.first_hit.barycentric[0], 1.0, 1e-13,
               "corner bary vertex");

    const Ray face_ray{{0.5, 0.5, -1.0}, {0.0, 0.0, 1.0}, 0.0,
                       std::numeric_limits<double>::infinity()};
    const RayResult face = scene.intersect(face_ray);
    check(face.has_hit, "face hit");
    check(face.penetration_count == 2, "cube face count");
    check_near(face.first_hit.t, 1.0, 1e-13, "cube entry t");
}

void test_degenerate_and_parallel() {
    Mesh mesh;
    mesh.vertices = {{0, 0, 0}, {0, 0, 0}, {1, 0, 0},
                     {10, -1, 0}, {12, -1, 0}, {11, 1, 0}};
    mesh.triangles = {{0, 1, 2}, {3, 4, 5}};
    Scene scene;
    check(scene.build(std::move(mesh)) == wtr::Status::ok,
          "degenerate mesh build");

    const Ray through_degenerate{{0, 0, 1}, {0, 0, -1}, 0.0,
                                 std::numeric_limits<double>::infinity()};
    const RayResult deg = scene.intersect(through_degenerate);
    check(!deg.has_hit && deg.penetration_count == 0,
          "zero-area triangle never reports a hit");

    const Ray parallel_offset{{0, 0, 1}, {1, 0, 0}, 0.0,
                              std::numeric_limits<double>::infinity()};
    const RayResult offset = scene.intersect(parallel_offset);
    check(!offset.has_hit && offset.penetration_count == 0,
          "parallel ray outside triangle plane misses");
}

void test_coplanar_overlap() {
    Mesh mesh;
    mesh.vertices = {{-1, -1, 0}, {1, -1, 0}, {0, 1, 0}};
    mesh.triangles = {{0, 1, 2}};
    Scene scene;
    check(scene.build(std::move(mesh)) == wtr::Status::ok, "coplanar build");

    const Ray ray{{-3, 0, 0}, {1, 0, 0}, 0.0, 10.0};
    const RayResult result = scene.intersect(ray);
    check(result.status == wtr::Status::ok, "coplanar status");
    check(result.has_hit, "coplanar overlap hit");
    check(result.penetration_count == 1, "coplanar count");
    check_near(result.first_hit.t, 2.5, 1e-13, "coplanar entry t");
    check_near(result.first_hit.barycentric[2], 0.5, 1e-13,
               "coplanar bary c");

    const Ray long_ray{{-3, 0, 0},
                       {1, 0, 0},
                       -1.0e250,
                       1.0e250};
    const RayResult long_result = scene.intersect(long_ray);
    check(long_result.has_hit && long_result.penetration_count == 1,
          "coplanar overlap inside very long interval");
    check_near(long_result.first_hit.t, 2.5, 1e-13,
               "coplanar long-interval entry t");
}

void test_coplanar_shared_edge() {
    Mesh mesh;
    mesh.vertices = {{-1, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, -1, 0}};
    mesh.triangles = {{0, 1, 2}, {1, 0, 3}};
    Scene scene;
    check(scene.build(std::move(mesh)) == wtr::Status::ok,
          "coplanar edge build");

    const Ray ray{{-2, 0, 0}, {1, 0, 0}, 0.0, 10.0};
    const RayResult result = scene.intersect(ray);
    check(result.has_hit, "coplanar shared edge hit");
    check(result.penetration_count == 1,
          "coplanar shared edge counted once");
    check(result.first_hit.triangle_index == 0,
          "coplanar edge owner");

    const Ray point_ray{{-0.25, 0, 0}, {1, 0, 0}, 0.0, 0.0};
    const RayResult point = scene.intersect(point_ray);
    check(point.has_hit, "coplanar point interval hit");
    check(point.penetration_count == 1,
          "coplanar point interval counted once");
    check(point.first_hit.triangle_index == 0,
          "coplanar point interval edge owner");
}

void test_short_long_and_large_coordinates() {
    const double base = 1.0e8;
    Mesh mesh;
    mesh.vertices = {{base - 10, base - 10, base},
                     {base + 10, base - 10, base},
                     {base, base + 10, base}};
    mesh.triangles = {{0, 1, 2}};
    Scene scene;
    check(scene.build(std::move(mesh)) == wtr::Status::ok,
          "large-coordinate build");

    const Ray ray{{base, base, base + 1},
                  {0, 0, -1},
                  1.0,
                  1.0};
    const RayResult result = scene.intersect(ray);
    check(result.has_hit, "zero-length but valid interval hits");
    check(result.penetration_count == 1, "short interval count");
    check_near(result.first_hit.t, 1.0, 1e-14, "large-coordinate t");
    check_near(result.first_hit.barycentric[0], 0.25, 1e-12,
               "large-coordinate bary a");
    check_near(result.first_hit.barycentric[1], 0.25, 1e-12,
               "large-coordinate bary b");
    check_near(result.first_hit.barycentric[2], 0.5, 1e-12,
               "large-coordinate bary c");

    const Ray long_ray{{base, base, base + 1},
                       {0, 0, -1},
                       -1.0e250,
                       1.0e250};
    const RayResult long_result = scene.intersect(long_ray);
    check(long_result.has_hit && long_result.penetration_count == 1,
          "very long interval");

    Mesh edge_mesh;
    edge_mesh.vertices = {{base, base, base},
                          {base + 10, base, base},
                          {base, base + 10, base},
                          {base, base - 10, base}};
    edge_mesh.triangles = {{0, 1, 2}, {1, 0, 3}};
    Scene edge_scene;
    check(edge_scene.build(std::move(edge_mesh)) == wtr::Status::ok,
          "large-coordinate shared edge build");
    const Ray edge_ray{{base + 5, base - 1, base + 1},
                       {0, 1, -1},
                       1.0,
                       1.0};
    const RayResult edge_result = edge_scene.intersect(edge_ray);
    check(edge_result.has_hit, "large-coordinate shared edge hit");
    check(edge_result.penetration_count == 1,
          "large-coordinate shared edge counted once");
    check(edge_result.first_hit.triangle_index == 0,
          "large-coordinate shared edge owner");
}

bool moller_reference(const Ray& ray, Vec3 a, Vec3 b, Vec3 c, double& t,
                      double& u, double& v) {
    const Vec3 e1 = sub(b, a);
    const Vec3 e2 = sub(c, a);
    const Vec3 p = cross(ray.direction, e2);
    const double det = dot(e1, p);
    if (det == 0.0) {
        return false;
    }
    const double inv = 1.0 / det;
    const Vec3 tv = sub(ray.origin, a);
    u = dot(tv, p) * inv;
    if (u < 0.0 || u > 1.0) {
        return false;
    }
    const Vec3 q = cross(tv, e1);
    v = dot(ray.direction, q) * inv;
    if (v < 0.0 || u + v > 1.0) {
        return false;
    }
    t = dot(e2, q) * inv;
    return t >= ray.t_min && t <= ray.t_max;
}

void test_against_independent_bruteforce() {
    std::mt19937_64 rng(0x8b5ad4d3ULL);
    std::uniform_real_distribution<double> coord(-10.0, 10.0);
    std::uniform_real_distribution<double> dir(-1.0, 1.0);

    Mesh mesh;
    std::vector<std::array<Vec3, 3>> geometry;
    for (int i = 0; i < 300; ++i) {
        Vec3 a{coord(rng), coord(rng), coord(rng)};
        Vec3 b{coord(rng), coord(rng), coord(rng)};
        Vec3 c{coord(rng), coord(rng), coord(rng)};
        if (dot(cross(sub(b, a), sub(c, a)),
                cross(sub(b, a), sub(c, a))) < 1e-6) {
            continue;
        }
        const auto base = static_cast<std::uint32_t>(mesh.vertices.size());
        mesh.vertices.push_back(a);
        mesh.vertices.push_back(b);
        mesh.vertices.push_back(c);
        mesh.triangles.push_back({base, base + 1, base + 2});
        geometry.push_back({a, b, c});
    }
    const std::size_t triangle_count = geometry.size();
    Scene scene;
    check(scene.build(std::move(mesh)) == wtr::Status::ok,
          "random mesh build");

    for (int r = 0; r < 200; ++r) {
        Ray ray;
        ray.origin = {coord(rng), coord(rng), coord(rng)};
        ray.direction = {dir(rng), dir(rng), dir(rng)};
        if (!ray.direction.x && !ray.direction.y && !ray.direction.z) {
            ray.direction.x = 1.0;
        }
        ray.t_min = 0.0;
        ray.t_max = 50.0;
        const RayResult result = scene.intersect(ray);

        std::uint64_t expected_count = 0;
        double expected_t = std::numeric_limits<double>::infinity();
        std::uint32_t expected_tri = wtr::kInvalidTriangle;
        double expected_u = 0.0;
        double expected_v = 0.0;
        for (std::size_t i = 0; i < triangle_count; ++i) {
            const auto& tri = geometry[i];
            double t = 0.0;
            double u = 0.0;
            double v = 0.0;
            if (!moller_reference(ray, tri[0], tri[1], tri[2], t, u, v)) {
                continue;
            }
            ++expected_count;
            if (t < expected_t ||
                (t == expected_t &&
                 static_cast<std::uint32_t>(i) < expected_tri)) {
                expected_t = t;
                expected_tri = static_cast<std::uint32_t>(i);
                expected_u = u;
                expected_v = v;
            }
        }
        check(result.status == wtr::Status::ok, "random ray status");
        check(result.penetration_count == expected_count,
              "random brute-force count");
        check(result.has_hit == (expected_tri != wtr::kInvalidTriangle),
              "random brute-force hit flag");
        if (expected_tri != wtr::kInvalidTriangle && result.has_hit) {
            check(result.first_hit.triangle_index == expected_tri,
                  "random brute-force first triangle");
            check_near(result.first_hit.t, expected_t, 1e-12,
                       "random brute-force first t");
            check_near(result.first_hit.barycentric[0],
                       1.0 - expected_u - expected_v, 1e-12,
                       "random brute-force bary a");
            check_near(result.first_hit.barycentric[1], expected_u, 1e-12,
                       "random brute-force bary b");
            check_near(result.first_hit.barycentric[2], expected_v, 1e-12,
                       "random brute-force bary c");
        }
    }
}

void test_batch() {
    Scene scene;
    check(scene.build(cube_mesh()) == wtr::Status::ok, "batch build");
    const std::vector<Ray> rays = {
        {{0.5, 0.5, -1}, {0, 0, 1}, 0.0, 10.0},
        {{0.5, 0.5, -1}, {0, 0, 0}, 0.0, 10.0},
        {{0.5, 0.5, -1}, {0, 0, 1}, 2.0, 1.0},
    };
    const std::vector<RayResult> results = scene.intersect_batch(rays);
    check(results.size() == 3, "batch result size");
    check(results[0].has_hit && results[0].penetration_count == 2,
          "batch first result");
    check(results[1].status == wtr::Status::zero_direction,
          "batch zero direction");
    check(results[2].status == wtr::Status::invalid_interval,
          "batch invalid interval");

    bool threw = false;
    try {
        std::vector<RayResult> small(2);
        scene.intersect_batch(rays, small);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "batch size mismatch throws");
}

}  // namespace

int main() {
    test_errors_and_validation();
    test_first_hit_and_barycentric();
    test_shared_edge();
    test_shared_vertex();
    test_degenerate_and_parallel();
    test_coplanar_overlap();
    test_coplanar_shared_edge();
    test_short_long_and_large_coordinates();
    test_against_independent_bruteforce();
    test_batch();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "all raycast tests passed\n";
    return EXIT_SUCCESS;
}
