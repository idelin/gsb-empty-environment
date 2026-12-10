#include "min_enclosing_sphere.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <random>
#include <vector>

using geom::InvalidPointSetError;
using geom::NonFiniteCoordinateError;
using geom::Point3;
using geom::Sphere3;

namespace {

int g_failures = 0;

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "CHECK FAILED: " << message << '\n';
        ++g_failures;
    }
}

bool nearlyEqual(double actual, double expected,
                 double tolerance = 1.0e-12) {
    if (std::isnan(actual) || std::isnan(expected)) {
        return false;
    }
    const double scale =
        std::max(1.0, std::max(std::fabs(actual), std::fabs(expected)));
    return std::fabs(actual - expected) <=
           tolerance * scale + 4.0 * std::numeric_limits<double>::epsilon();
}

double distanceTo(const Point3& a, const Point3& b) {
    const double dx = a.x - b.x;
    const double dy = a.y - b.y;
    const double dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

void assertCovers(const Sphere3& sphere, const std::vector<Point3>& points) {
    for (const Point3& point : points) {
        const double distance = distanceTo(sphere.center, point);
        const double tolerance =
            2.0 * std::numeric_limits<double>::epsilon() *
            std::max(1.0, sphere.radius);
        check(distance <= sphere.radius + tolerance,
              "sphere covers every input point");
    }
}

void testSinglePoint() {
    const std::array<Point3, 1> points{{{1.0, -2.0, 3.0}}};
    const Sphere3 sphere = geom::minimumEnclosingSphere(points);
    check(sphere.center.x == 1.0 && sphere.center.y == -2.0 &&
              sphere.center.z == 3.0,
          "single point center");
    check(sphere.radius == 0.0, "single point radius");
}

void testPair() {
    const std::array<Point3, 2> points{{{1.0, 0.0, 0.0},
                                        {-3.0, 0.0, 0.0}}};
    const Sphere3 sphere = geom::minimumEnclosingSphere(points);
    check(nearlyEqual(sphere.center.x, -1.0), "pair center x");
    check(nearlyEqual(sphere.center.y, 0.0), "pair center y");
    check(nearlyEqual(sphere.center.z, 0.0), "pair center z");
    check(nearlyEqual(sphere.radius, 2.0), "pair radius");
}

void testTriangle() {
    const std::array<Point3, 3> points{{{0.0, 0.0, 0.0},
                                        {4.0, 0.0, 0.0},
                                        {0.0, 3.0, 0.0}}};
    const Sphere3 sphere = geom::minimumEnclosingSphere(points);
    check(nearlyEqual(sphere.center.x, 2.0), "triangle center x");
    check(nearlyEqual(sphere.center.y, 1.5), "triangle center y");
    check(nearlyEqual(sphere.center.z, 0.0), "triangle center z");
    check(nearlyEqual(sphere.radius, 2.5), "triangle radius");
}

void testTetrahedron() {
    const std::array<Point3, 4> points{{{0.0, 0.0, 0.0},
                                        {2.0, 0.0, 0.0},
                                        {0.0, 2.0, 0.0},
                                        {0.0, 0.0, 2.0}}};
    const Sphere3 sphere = geom::minimumEnclosingSphere(points);
    check(nearlyEqual(sphere.center.x, 2.0 / 3.0), "tetrahedron center x");
    check(nearlyEqual(sphere.center.y, 2.0 / 3.0), "tetrahedron center y");
    check(nearlyEqual(sphere.center.z, 2.0 / 3.0), "tetrahedron center z");
    check(nearlyEqual(sphere.radius, std::sqrt(8.0 / 3.0)),
          "tetrahedron radius");
}

void testSquareAndCoSphericalPoints() {
    std::vector<Point3> points{
        {1.0, 0.0, 0.0}, {-1.0, 0.0, 0.0},
        {0.0, 1.0, 0.0}, {0.0, -1.0, 0.0},
        {0.0, 0.0, 1.0}, {0.0, 0.0, -1.0}};

    for (std::size_t i = 0; i < 500; ++i) {
        const double angle = static_cast<double>(i) * 0.123456789;
        const double z = 0.75 * std::sin(2.0 * angle);
        const double planar = std::sqrt(std::max(0.0, 1.0 - z * z));
        points.push_back(
            {planar * std::cos(angle), planar * std::sin(angle), z});
    }

    const Sphere3 sphere = geom::minimumEnclosingSphere(points);
    check(nearlyEqual(sphere.center.x, 0.0), "co-spherical center x");
    check(nearlyEqual(sphere.center.y, 0.0), "co-spherical center y");
    check(nearlyEqual(sphere.center.z, 0.0), "co-spherical center z");
    check(nearlyEqual(sphere.radius, 1.0), "co-spherical radius");
    assertCovers(sphere, points);
}

void testDuplicatesAndDegenerateSets() {
    const std::array<Point3, 8> points{{
        {1.0, 2.0, 3.0}, {1.0, 2.0, 3.0},
        {4.0, 2.0, 3.0}, {4.0, 2.0, 3.0},
        {2.5, 2.0, 3.0}, {2.5, 2.0, 3.0},
        {1.0, 2.0, 3.0}, {4.0, 2.0, 3.0}}};
    const Sphere3 sphere = geom::minimumEnclosingSphere(points);
    check(nearlyEqual(sphere.center.x, 2.5), "collinear center x");
    check(nearlyEqual(sphere.center.y, 2.0), "collinear center y");
    check(nearlyEqual(sphere.center.z, 3.0), "collinear center z");
    check(nearlyEqual(sphere.radius, 1.5), "collinear radius");
    assertCovers(sphere, {points.begin(), points.end()});
}

void testAllDuplicatesAndNearDegenerateSet() {
    const std::array<Point3, 10> identical{{
        {7.0, -3.0, 4.0}, {7.0, -3.0, 4.0},
        {7.0, -3.0, 4.0}, {7.0, -3.0, 4.0},
        {7.0, -3.0, 4.0}, {7.0, -3.0, 4.0},
        {7.0, -3.0, 4.0}, {7.0, -3.0, 4.0},
        {7.0, -3.0, 4.0}, {7.0, -3.0, 4.0}}};
    const Sphere3 identical_sphere =
        geom::minimumEnclosingSphere(identical);
    check(identical_sphere.center.x == 7.0 &&
              identical_sphere.center.y == -3.0 &&
              identical_sphere.center.z == 4.0 &&
              identical_sphere.radius == 0.0,
          "all duplicate points produce zero-radius sphere");

    const double base = 1.0e10;
    const std::array<Point3, 4> near_collinear{{
        {base, base, base},
        {base + 1.0, base + 1.0e-9, base},
        {base + 2.0, base + 2.0e-9, base},
        {base + 3.0, base + 3.0e-9, base}}};
    const Sphere3 near_sphere =
        geom::minimumEnclosingSphere(near_collinear);
    check(std::isfinite(near_sphere.radius) && near_sphere.radius > 0.0,
          "near-collinear sphere is finite");
    assertCovers(near_sphere,
                 std::vector<Point3>(near_collinear.begin(),
                                     near_collinear.end()));
}

void testLargeCoordinates() {
    const double base = 1.0e12;
    std::vector<Point3> points{
        {base, base, base},
        {base + 4.0, base, base},
        {base, base + 3.0, base},
        {base, base, base - 2.0}};
    const Sphere3 sphere = geom::minimumEnclosingSphere(points);
    check(nearlyEqual(sphere.center.x, base + 1.705, 1.0e-10),
          "large coordinate center x");
    check(nearlyEqual(sphere.center.y, base + 1.1066, 1.0e-10),
          "large coordinate center y");
    check(nearlyEqual(sphere.center.z, base - 0.4098, 1.0e-10),
          "large coordinate center z");
    check(nearlyEqual(sphere.radius, 2.5807235886442621, 1.0e-10),
          "large coordinate radius");
    assertCovers(sphere, points);
}

void testExtremeCoordinateScale() {
    const double base = 1.0e15;
    const std::vector<Point3> points{
        {base, base, base},
        {base + 8.0, base, base},
        {base, base + 6.0, base},
        {base, base, base - 4.0},
        {base + 2.0, base + 2.0, base + 2.0}};
    const Sphere3 sphere = geom::minimumEnclosingSphere(points);
    assertCovers(sphere, points);
    check(sphere.radius >= 0.0 && std::isfinite(sphere.radius),
          "extreme scale radius is finite");
}

void testDeterminism() {
    std::vector<Point3> points;
    for (std::size_t i = 0; i < 1000; ++i) {
        const double value = static_cast<double>(i % 37);
        points.push_back({value, std::sqrt(static_cast<double>(i + 1)),
                          -value * 0.5});
    }

    const Sphere3 first = geom::minimumEnclosingSphere(points);
    const Sphere3 second = geom::minimumEnclosingSphere(points);
    check(first.center.x == second.center.x &&
              first.center.y == second.center.y &&
              first.center.z == second.center.z &&
              first.radius == second.radius,
          "deterministic result");
}

void testRandomDegenerateSets() {
    std::mt19937_64 generator(0x9e3779b97f4a7c15ULL);
    std::uniform_real_distribution<double> uniform(-100.0, 100.0);

    for (int case_index = 0; case_index < 200; ++case_index) {
        std::vector<Point3> points;
        const int mode = case_index % 3;
        const std::size_t count = 100 + static_cast<std::size_t>(case_index);

        if (mode == 0) {
            const Point3 a{uniform(generator), uniform(generator),
                           uniform(generator)};
            const Point3 b{uniform(generator), uniform(generator),
                           uniform(generator)};
            for (std::size_t i = 0; i < count; ++i) {
                const double t = static_cast<double>(i) /
                                 static_cast<double>(count - 1);
                points.push_back({a.x + t * (b.x - a.x),
                                  a.y + t * (b.y - a.y),
                                  a.z + t * (b.z - a.z)});
            }
        } else if (mode == 1) {
            const Point3 a{uniform(generator), uniform(generator),
                           uniform(generator)};
            const Point3 b{uniform(generator), uniform(generator),
                           uniform(generator)};
            const Point3 c{uniform(generator), uniform(generator),
                           uniform(generator)};
            for (std::size_t i = 0; i < count; ++i) {
                const double u = uniform(generator);
                const double v = uniform(generator);
                points.push_back(
                    {a.x + u * (b.x - a.x) + v * (c.x - a.x),
                     a.y + u * (b.y - a.y) + v * (c.y - a.y),
                     a.z + u * (b.z - a.z) + v * (c.z - a.z)});
            }
        } else {
            const Point3 center{uniform(generator), uniform(generator),
                                uniform(generator)};
            const double radius = 1.0 + std::fabs(uniform(generator));
            for (std::size_t i = 0; i < count; ++i) {
                const double angle =
                    static_cast<double>(i) * 0.376123456789;
                points.push_back(
                    {center.x + radius * std::cos(angle),
                     center.y + radius * std::sin(angle), center.z});
            }
        }

        const Sphere3 sphere = geom::minimumEnclosingSphere(points);
        assertCovers(sphere, points);
        check(std::isfinite(sphere.center.x) &&
                  std::isfinite(sphere.center.y) &&
                  std::isfinite(sphere.center.z) &&
                  std::isfinite(sphere.radius) && sphere.radius >= 0.0,
              "degenerate sphere is finite");
    }
}

void testValidation() {
    const std::vector<Point3> empty;
    bool caught_empty = false;
    try {
        (void)geom::minimumEnclosingSphere(empty);
    } catch (const InvalidPointSetError&) {
        caught_empty = true;
    }
    check(caught_empty, "empty input is rejected");

    const double inf = std::numeric_limits<double>::infinity();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const std::array<std::array<Point3, 2>, 3> invalid_sets{{
        {Point3{0.0, 0.0, 0.0}, Point3{1.0, inf, 0.0}},
        {Point3{0.0, 0.0, 0.0}, Point3{1.0, 0.0, nan}},
        {Point3{0.0, -inf, 0.0}, Point3{1.0, 0.0, 0.0}}
    }};

    for (const auto& invalid : invalid_sets) {
        bool caught_non_finite = false;
        try {
            (void)geom::minimumEnclosingSphere(invalid);
        } catch (const NonFiniteCoordinateError&) {
            caught_non_finite = true;
        }
        check(caught_non_finite, "non-finite input is rejected");
    }
}

}  // namespace

int main() {
    testSinglePoint();
    testPair();
    testTriangle();
    testTetrahedron();
    testSquareAndCoSphericalPoints();
    testDuplicatesAndDegenerateSets();
    testAllDuplicatesAndNearDegenerateSet();
    testLargeCoordinates();
    testExtremeCoordinateScale();
    testDeterminism();
    testRandomDegenerateSets();
    testValidation();

    if (g_failures != 0) {
        std::cerr << g_failures << " test(s) failed\n";
        return EXIT_FAILURE;
    }

    std::cout << "All minimum enclosing sphere tests passed\n";
    return EXIT_SUCCESS;
}
