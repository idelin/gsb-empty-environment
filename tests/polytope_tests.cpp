#include "convex_intersection.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <random>
#include <span>
#include <string>
#include <vector>

namespace {

using polytope::Halfspace;
using polytope::Result;
using polytope::Status;

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message.c_str());
        ++failures;
    }
}

bool near(double actual, double expected, double relative = 2.0e-12,
          double absolute = 1.0e-14) {
    const double scale = std::max({1.0, std::fabs(actual), std::fabs(expected)});
    return std::fabs(actual - expected) <= relative * scale + absolute;
}

std::vector<Halfspace> box(double x, double y, double z) {
    return {{{1, 0, 0}, x},  {{-1, 0, 0}, x}, {{0, 1, 0}, y},
            {{0, -1, 0}, y}, {{0, 0, 1}, z},  {{0, 0, -1}, z}};
}

void check_planarity(const Result& result) {
    for (const auto& face : result.mesh.faces) {
        if (face.vertices.size() < 3) continue;
        const auto& p0 = result.mesh.vertices[face.vertices[0]];
        const polytope::Vec3 normal = face.normal;
        for (std::size_t i = 1; i + 1 < face.vertices.size(); ++i) {
            const auto& p1 = result.mesh.vertices[face.vertices[i]];
            const auto& p2 = result.mesh.vertices[face.vertices[i + 1]];
            const double ax = p1.x - p0.x;
            const double ay = p1.y - p0.y;
            const double az = p1.z - p0.z;
            const double bx = p2.x - p0.x;
            const double by = p2.y - p0.y;
            const double bz = p2.z - p0.z;
            const double cx = ay * bz - az * by;
            const double cy = az * bx - ax * bz;
            const double cz = ax * by - ay * bx;
            check(cx * normal.x + cy * normal.y + cz * normal.z >= -1.0e-9,
                  "face orientation is inconsistent");
        }
    }
}

void check_closed(const Result& result) {
    if (result.status != Status::Ok) return;
    check(!result.mesh.vertices.empty(), "solid has vertices");
    check(!result.mesh.edges.empty(), "solid has edges");
    check(!result.mesh.faces.empty(), "solid has faces");
    for (const auto& edge : result.mesh.edges) {
        check(edge.f0 != polytope::kInvalidIndex &&
                  edge.f1 != polytope::kInvalidIndex,
              "solid edge has two incident faces");
    }
    const std::size_t euler =
        result.mesh.vertices.size() - result.mesh.edges.size() +
        result.mesh.faces.size();
    check(euler == 2, "Euler characteristic is two");
}

Result run(std::span<const Halfspace> halfspaces,
           double epsilon = 1.0e-13) {
    polytope::Options options;
    options.epsilon = epsilon;
    return polytope::intersect(halfspaces, options);
}

void test_box() {
    const auto hs = box(1, 2, 3);
    const Result result = run(hs);
    check(result.status == Status::Ok, "box status");
    check(result.mesh.vertices.size() == 8, "box has eight vertices");
    check(result.mesh.edges.size() == 12, "box has twelve edges");
    check(result.mesh.faces.size() == 6, "box has six facets");
    check(near(result.volume, 48.0), "box volume");
    check(near(result.measure, 88.0), "box surface area");
    check_closed(result);
    check_planarity(result);
}

void test_redundant_parallel() {
    std::vector<Halfspace> hs = box(4, 5, 6);
    for (int i = 0; i < 50000; ++i) {
        const double scale = 1.0 + i * 1.0e-9;
        hs.push_back({{scale, 0, 0}, 4 * scale});
        hs.push_back({{0, scale, 0}, 5 * scale});
        hs.push_back({{0, 0, scale}, 6 * scale});
    }
    const Result result = run(hs);
    check(result.status == Status::Ok, "redundant box status");
    check(result.mesh.vertices.size() == 8, "redundant box vertices");
    check(near(result.volume, 960.0), "redundant box volume");
    check_closed(result);
}

void test_large_scale() {
    std::vector<Halfspace> hs = box(1.0e8, 2.0e8, 0.5e8);
    const Result result = run(hs);
    check(result.status == Status::Ok, "large box status");
    const double expected = 2.0e8 * 4.0e8 * 1.0e8;
    check(near(result.volume, expected, 5.0e-12), "large box volume");
    check_closed(result);
}

void test_empty() {
    const std::vector<Halfspace> hs = {
        {{1, 0, 0}, 0}, {{-1, 0, 0}, -1}};
    const Result result = run(hs);
    check(result.status == Status::Empty, "empty status");
}

void test_unbounded() {
    const std::vector<Halfspace> hs = {
        {{1, 0, 0}, 1}, {{-1, 0, 0}, 1}};
    const Result result = run(hs);
    check(result.status == Status::Unbounded, "slab is unbounded");
    check(!result.bounded, "slab bounded flag");
}

void test_point() {
    const std::vector<Halfspace> hs = {
        {{1, 0, 0}, 0}, {{-1, 0, 0}, 0}, {{0, 1, 0}, 0},
        {{0, -1, 0}, 0}, {{0, 0, 1}, 0}, {{0, 0, -1}, 0}};
    const Result result = run(hs);
    check(result.status == Status::DegeneratePoint, "point status");
    check(result.mesh.vertices.size() == 1, "one point");
    check(result.volume == 0, "point volume");
}

void test_segment() {
    std::vector<Halfspace> hs = box(3, 0, 0);
    hs.push_back({{0, 1, 0}, 0});
    hs.push_back({{0, -1, 0}, 0});
    hs.push_back({{0, 0, 1}, 0});
    hs.push_back({{0, 0, -1}, 0});
    const Result result = run(hs);
    check(result.status == Status::DegenerateSegment, "segment status");
    check(result.mesh.vertices.size() == 2, "segment vertices");
    check(near(result.measure, 6.0), "segment length");
}

void test_polygon() {
    std::vector<Halfspace> hs = box(1, 2, 0);
    hs.push_back({{0, 0, 1}, 0});
    hs.push_back({{0, 0, -1}, 0});
    const Result result = run(hs);
    check(result.status == Status::DegeneratePolygon, "polygon status");
    check(result.mesh.vertices.size() == 4, "polygon vertices");
    check(near(result.measure, 8.0), "polygon area");
}

void test_tetrahedron_and_octahedron() {
    const std::vector<Halfspace> tetra = {
        {{-1, 0, 0}, 0}, {{0, -1, 0}, 0}, {{0, 0, -1}, 0},
        {{1, 1, 1}, 1}};
    const Result tetra_result = run(tetra);
    check(tetra_result.status == Status::Ok, "tetrahedron status");
    check(near(tetra_result.volume, 1.0 / 6.0), "tetrahedron volume");
    check(tetra_result.mesh.vertices.size() == 4, "tetrahedron vertices");
    check(tetra_result.mesh.edges.size() == 6, "tetrahedron edges");
    check(tetra_result.mesh.faces.size() == 4, "tetrahedron faces");
    check_closed(tetra_result);

    std::vector<Halfspace> octa;
    for (int sx : {-1, 1}) {
        for (int sy : {-1, 1}) {
            for (int sz : {-1, 1}) {
                octa.push_back(
                    {{static_cast<double>(sx), static_cast<double>(sy),
                      static_cast<double>(sz)},
                     1});
            }
        }
    }
    const Result octa_result = run(octa);
    check(octa_result.status == Status::Ok, "octahedron status");
    check(near(octa_result.volume, 4.0 / 3.0), "octahedron volume");
    check(octa_result.mesh.vertices.size() == 6, "octahedron vertices");
    check(octa_result.mesh.faces.size() == 8, "octahedron faces");
    check_closed(octa_result);
}

void test_rotated_box() {
    const double angle = 0.713;
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    const double c2 = std::cos(0.317);
    const double s2 = std::sin(0.317);
    const polytope::Vec3 columns[3] = {
        {c, s, 0}, {-s * c2, c * c2, s2}, {s * s2, -c * s2, c2}};
    const double half[3] = {1.25, 2.5, 0.75};
    const polytope::Vec3 center{1.0e8, -2.0e8, 0.5e8};
    std::vector<Halfspace> hs;
    for (int axis = 0; axis < 3; ++axis) {
        for (double sign : {-1.0, 1.0}) {
            polytope::Vec3 n{sign * columns[axis].x, sign * columns[axis].y,
                             sign * columns[axis].z};
            const double offset =
                half[axis] + n.x * center.x + n.y * center.y +
                n.z * center.z;
            hs.push_back({n, offset});
        }
    }
    const Result result = run(hs);
    check(result.status == Status::Ok, "rotated box status");
    check(near(result.volume, 8.0 * half[0] * half[1] * half[2], 5.0e-12),
          "rotated box volume");
    check_closed(result);
}

void test_many_planes_one_vertex() {
    std::vector<Halfspace> hs = box(1, 1, 1);
    std::mt19937_64 rng(999);
    std::uniform_real_distribution<double> component(0.05, 1.0);
    for (int i = 0; i < 200; ++i) {
        polytope::Vec3 n{component(rng), component(rng), component(rng)};
        hs.push_back({n, n.x + n.y + n.z});
    }
    const Result result = run(hs);
    check(result.status == Status::Ok, "many planes at vertex status");
    check(result.mesh.vertices.size() == 8,
          "many planes at vertex keep eight vertices");
    check(result.mesh.edges.size() == 12,
          "many planes at vertex keep twelve edges");
    check(result.mesh.faces.size() == 6,
          "many planes at vertex keep six facets");
    check(near(result.volume, 8.0), "many planes at vertex volume");
    check_closed(result);
}

void test_near_parallel() {
    for (double eps : {1.0e-6, 1.0e-9, 1.0e-12}) {
        const std::vector<Halfspace> hs = {
            {{-1, 0, 0}, 0},
            {{1, -eps, 0}, 1},
            {{0, -1, 0}, 0},
            {{0, 1, 0}, 1},
            {{0, 0, -1}, 0},
            {{0, 0, 1}, 1}};
        const Result result = run(hs);
        check(result.status == Status::Ok, "near parallel status");
        check(result.mesh.vertices.size() == 8,
              "near parallel vertices");
        check(near(result.volume, 1.0 + eps / 2.0, 5.0e-12),
              "near parallel volume");
        check_closed(result);
    }
}

void test_random_spherical_facets() {
    std::mt19937_64 rng(20261212);
    std::normal_distribution<double> gaussian(0.0, 1.0);
    std::vector<Halfspace> hs;
    for (int i = 0; i < 4000; ++i) {
        polytope::Vec3 n{gaussian(rng), gaussian(rng), gaussian(rng)};
        const double len =
            std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
        if (len < 1.0e-12) continue;
        n.x /= len;
        n.y /= len;
        n.z /= len;
        hs.push_back({n, 1.0});
    }
    const Result result = run(hs);
    check(result.status == Status::Ok, "spherical facets status");
    check(result.mesh.faces.size() == hs.size(),
          "all spherical planes active");
    check_closed(result);
    check_planarity(result);
}

void test_translated_degeneracies() {
    const double x = 1.0e8;
    const double y = -2.0e8;
    const double z = 0.5e8;
    const std::vector<Halfspace> point = {
        {{1, 0, 0}, x},   {{-1, 0, 0}, -x}, {{0, 1, 0}, y},
        {{0, -1, 0}, -y}, {{0, 0, 1}, z},   {{0, 0, -1}, -z}};
    const Result point_result = run(point);
    check(point_result.status == Status::DegeneratePoint,
          "translated point status");
    check(point_result.mesh.vertices.size() == 1,
          "translated point count");
    check(point_result.mesh.vertices[0].x == x &&
              point_result.mesh.vertices[0].y == y &&
              point_result.mesh.vertices[0].z == z,
          "translated point coordinates");

    std::vector<Halfspace> segment = {
        {{1, 0, 0}, x + 3}, {{-1, 0, 0}, 3 - x},
        {{0, 1, 0}, y},     {{0, -1, 0}, -y},
        {{0, 0, 1}, z},     {{0, 0, -1}, -z}};
    const Result segment_result = run(segment);
    check(segment_result.status == Status::DegenerateSegment,
          "translated segment status");
    check(near(segment_result.measure, 6.0, 2.0e-12),
          "translated segment length");

    const std::vector<Halfspace> polygon = {
        {{1, 0, 0}, x + 1}, {{-1, 0, 0}, 1 - x},
        {{0, 1, 0}, y + 2}, {{0, -1, 0}, 2 - y},
        {{0, 0, 1}, z},     {{0, 0, -1}, -z}};
    const Result polygon_result = run(polygon);
    check(polygon_result.status == Status::DegeneratePolygon,
          "translated polygon status");
    check(polygon_result.mesh.vertices.size() == 4,
          "translated polygon vertices");
    check(near(polygon_result.measure, 8.0, 2.0e-12),
          "translated polygon area");
}

void test_invalid() {
    const std::vector<Halfspace> zero = {{{0, 0, 0}, 1}};
    check(run(zero).status == Status::InvalidZeroNormal, "zero normal");
    const std::vector<Halfspace> nan = {
        {{{std::numeric_limits<double>::quiet_NaN(), 0, 0}, 1}}};
    check(run(nan).status == Status::InvalidNonFinite, "nan normal");
    const std::vector<Halfspace> inf = {
        {{1, 0, 0}, std::numeric_limits<double>::infinity()}};
    check(run(inf).status == Status::InvalidNonFinite, "infinite offset");
    check(run(std::vector<Halfspace>{}).status == Status::Unbounded,
          "empty input is the whole space");
    check(polytope::intersect(nullptr, nullptr, 1).status ==
              Status::InvalidArgument,
          "null array input");
    const double normals[] = {1, 0, 0};
    const double offsets[] = {1};
    check(polytope::intersect(normals, offsets, 1).status ==
              Status::Unbounded,
          "array overload");
    const std::vector<double> normals_span = {1, 0, 0};
    const std::vector<double> offsets_span = {1};
    check(polytope::intersect(normals_span, offsets_span).status ==
              Status::Unbounded,
          "span overload");
}

void test_opposite_planes() {
    std::vector<Halfspace> hs = box(1, 2, 3);
    hs.push_back({{1, 1, 1}, 0});
    hs.push_back({{-1, -1, -1}, 0});
    const Result result = run(hs);
    check(result.status == Status::DegeneratePolygon,
          "opposite planes cut a polygon");
}

void test_random_boxes() {
    std::mt19937_64 rng(1234567);
    std::uniform_real_distribution<double> extent(0.1, 20.0);
    for (int test = 0; test < 100; ++test) {
        const double x = extent(rng);
        const double y = extent(rng);
        const double z = extent(rng);
        std::vector<Halfspace> hs = box(x, y, z);
        std::uniform_int_distribution<int> extra(0, 80);
        for (int i = 0; i < extra(rng); ++i) {
            const int axis = i % 3;
            const double sign = (i % 2 == 0) ? 1.0 : -1.0;
            polytope::Vec3 n{};
            if (axis == 0) n.x = sign;
            if (axis == 1) n.y = sign;
            if (axis == 2) n.z = sign;
            const double d = axis == 0 ? x : axis == 1 ? y : z;
            hs.push_back({n, d});
        }
        const Result result = run(hs);
        check(result.status == Status::Ok, "random box status");
        check(near(result.volume, 8.0 * x * y * z),
              "random box volume");
        check_closed(result);
    }
}

}  // namespace

int main() {
    test_box();
    test_redundant_parallel();
    test_large_scale();
    test_empty();
    test_unbounded();
    test_point();
    test_segment();
    test_polygon();
    test_tetrahedron_and_octahedron();
    test_rotated_box();
    test_many_planes_one_vertex();
    test_near_parallel();
    test_random_spherical_facets();
    test_translated_degeneracies();
    test_invalid();
    test_opposite_planes();
    test_random_boxes();
    if (failures != 0) {
        std::fprintf(stderr, "%d test checks failed\n", failures);
        return 1;
    }
    std::printf("all polytope tests passed\n");
    return 0;
}
