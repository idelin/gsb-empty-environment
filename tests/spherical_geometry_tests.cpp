#include "spherical_geometry/spherical_polygon.hpp"

#include <cmath>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", message.c_str());
    }
}

void checkNear(double actual, double expected, double tolerance,
               const std::string& message) {
    if (!(std::abs(actual - expected) <= tolerance)) {
        ++failures;
        std::fprintf(stderr,
                     "FAIL: %s (actual %.17g expected %.17g diff %.3g)\n",
                     message.c_str(), actual, expected,
                     std::abs(actual - expected));
    }
}

spherical::Polygon lonLatPolygon(
    const std::vector<std::pair<double, double>>& exterior,
    const std::vector<std::vector<std::pair<double, double>>>& holes = {}) {
    spherical::Polygon polygon;
    for (const auto& p : exterior) {
        polygon.exterior.vertices.push_back(
            spherical::fromLonLatDegrees(p.first, p.second));
    }
    polygon.holes.resize(holes.size());
    for (std::size_t i = 0; i < holes.size(); ++i) {
        for (const auto& p : holes[i]) {
            polygon.holes[i].vertices.push_back(
                spherical::fromLonLatDegrees(p.first, p.second));
        }
    }
    return polygon;
}

void testEquatorHemisphere() {
    std::vector<std::pair<double, double>> points = {
        {0.0, 0.0}, {90.0, 0.0}, {180.0, 0.0}, {270.0, 0.0}};
    const auto polygon = lonLatPolygon(points);
    const auto result = spherical::polygonArea(polygon);
    check(result.ok(), "equator hemisphere is valid");
    checkNear(result.area, 2.0 * 3.14159265358979323846, 1.0e-10,
              "equator hemisphere area");
}

void testPolarCap() {
    const int n = 64;
    std::vector<std::pair<double, double>> points;
    for (int i = 0; i < n; ++i) {
        points.emplace_back(360.0 * i / n, 80.0);
    }
    const auto polygon = lonLatPolygon(points);
    const auto result = spherical::polygonArea(polygon);
    check(result.ok(), "polar cap is valid");
    double expected = 0.0;
    const spherical::Vec3 north(0.0, 0.0, 1.0);
    for (int i = 0; i < n; ++i) {
        const auto& a = polygon.exterior.vertices[i];
        const auto& b = polygon.exterior.vertices[(i + 1) % n];
        const double determinant =
            spherical::dot(north, spherical::cross(a, b));
        const double denominator =
            1.0 + spherical::dot(north, a) + spherical::dot(a, b) +
            spherical::dot(b, north);
        expected += 2.0 * std::atan2(determinant, denominator);
    }
    checkNear(result.area, expected, 5.0e-13, "polar cap area");
}

void testDatelineRectangleLikeRing() {
    const auto polygon = lonLatPolygon({
        {170.0, -20.0}, {-170.0, -20.0}, {-170.0, 20.0}, {170.0, 20.0}});
    const auto result = spherical::polygonArea(polygon);
    check(result.ok(), "dateline ring is valid");
    check(result.area > 0.0, "dateline ring has positive area");
    check(result.area < 1.0, "dateline ring is not a hemisphere");
}

void testIdenticalIntersection() {
    std::vector<std::pair<double, double>> points;
    for (int i = 0; i < 32; ++i) {
        points.emplace_back(360.0 * i / 32.0, 75.0);
    }
    const auto polygon = lonLatPolygon(points);
    const auto area = spherical::polygonArea(polygon);
    const auto intersection = spherical::intersect(polygon, polygon);
    check(area.ok() && intersection.ok(), "identical polygons are valid");
    checkNear(intersection.area, area.area, 2.0e-10,
              "identical intersection area");
    check(!intersection.rings.empty(), "identical intersection has a ring");
    for (const auto& ring : intersection.rings) {
        check(ring.vertices.size() >= 4, "ring has enough vertices");
        check(spherical::norm(ring.vertices.front() -
                              ring.vertices.back()) < 1.0e-12,
              "ring is closed");
        check(!ring.is_hole, "identical intersection ring is exterior");
    }
}

double regularPolarPolygonArea(
    const std::vector<std::pair<double, double>>& points, double latitude);

void testHoleArea() {
    std::vector<std::pair<double, double>> outer;
    std::vector<std::pair<double, double>> hole;
    for (int i = 0; i < 32; ++i) {
        const double lon = 360.0 * i / 32.0;
        outer.emplace_back(lon, 70.0);
        hole.emplace_back(lon, 84.0);
    }
    const auto polygon = lonLatPolygon(outer, {hole});
    const auto result = spherical::polygonArea(polygon);
    const double cap70 = regularPolarPolygonArea(outer, 70.0);
    const double cap84 = regularPolarPolygonArea(hole, 84.0);
    check(result.ok(), "holed polygon is valid");
    checkNear(result.area, cap70 - cap84, 5.0e-9, "holed polygon area");
}

double regularPolarPolygonArea(
    const std::vector<std::pair<double, double>>& points, double latitude) {
    double expected = 0.0;
    const spherical::Vec3 north(0.0, 0.0, 1.0);
    for (std::size_t i = 0; i < points.size(); ++i) {
        const auto& a = spherical::fromLonLatDegrees(
            points[i].first, latitude);
        const auto& b = spherical::fromLonLatDegrees(
            points[(i + 1) % points.size()].first, latitude);
        const double determinant =
            spherical::dot(north, spherical::cross(a, b));
        const double denominator =
            1.0 + spherical::dot(north, a) + spherical::dot(a, b) +
            spherical::dot(b, north);
        expected += 2.0 * std::atan2(determinant, denominator);
    }
    return expected;
}

void testInvalidInputs() {
    spherical::Polygon non_unit = lonLatPolygon({
        {0.0, 80.0}, {120.0, 80.0}, {240.0, 80.0}});
    non_unit.exterior.vertices[0] = non_unit.exterior.vertices[0] *
                                     1.5;
    const auto non_unit_area = spherical::polygonArea(non_unit);
    check(!non_unit_area.ok(), "non-unit vertex is rejected");

    spherical::Polygon antipodal;
    antipodal.exterior.vertices = {
        spherical::Vec3(0.0, 0.0, 1.0),
        spherical::Vec3(0.0, 0.0, -1.0),
        spherical::Vec3(1.0, 0.0, 0.0)};
    const auto antipodal_area = spherical::polygonArea(antipodal);
    check(!antipodal_area.ok(), "antipodal adjacent vertices are rejected");

    spherical::Polygon empty;
    const auto empty_area = spherical::polygonArea(empty);
    check(empty_area.ok(), "empty polygon is accepted as empty");
    checkNear(empty_area.area, 0.0, 0.0, "empty polygon area");
}

void testDisjoint() {
    const auto a = lonLatPolygon({
        {0.0, 10.0}, {10.0, 10.0}, {10.0, 20.0}, {0.0, 20.0}});
    const auto b = lonLatPolygon({
        {180.0, 10.0}, {190.0, 10.0}, {190.0, 20.0}, {180.0, 20.0}});
    const auto result = spherical::intersect(a, b);
    check(result.ok(), "disjoint polygons are valid");
    check(result.rings.empty(), "disjoint intersection is empty");
    checkNear(result.area, 0.0, 0.0, "disjoint intersection area");
}

spherical::Polygon boxPolygon(double west, double east,
                              double south, double north) {
    return lonLatPolygon({
        {west, south}, {east, south}, {east, north}, {west, north}});
}

void testLargeCap() {
    std::vector<std::pair<double, double>> large_points;
    std::vector<std::pair<double, double>> small_points;
    for (int i = 0; i < 64; ++i) {
        const double lon = 360.0 * i / 64.0;
        large_points.emplace_back(lon, -10.0);
        small_points.emplace_back(lon, 80.0);
    }
    const auto large = lonLatPolygon(large_points);
    const auto small = lonLatPolygon(small_points);
    const auto large_area = spherical::polygonArea(large);
    const auto small_area = spherical::polygonArea(small);
    check(large_area.ok() && small_area.ok(), "large and small caps are valid");
    check(large_area.area > 2.0 * 3.14159265358979323846,
          "cap extending beyond a hemisphere has area above 2pi");
    const auto result = spherical::intersect(large, small);
    check(result.ok(), "large/small cap intersection is valid");
    checkNear(result.area, small_area.area, 2.0e-10,
              "small cap is fully contained in large cap");
}

void testAnnulusBarTwoComponents() {
    auto annulus = boxPolygon(-40.0, 40.0, -40.0, 40.0);
    annulus.holes.push_back(
        boxPolygon(-10.0, 10.0, -10.0, 10.0).exterior);
    const auto bar = boxPolygon(-5.0, 5.0, -40.0, 40.0);
    const auto bar_area = spherical::polygonArea(bar);
    const auto hole = boxPolygon(-10.0, 10.0, -10.0, 10.0);
    const auto center = spherical::intersect(bar, hole);
    const auto result = spherical::intersect(annulus, bar);
    check(result.ok(), "annulus/bar intersection is valid");
    check(center.ok(), "bar/center intersection is valid");
    checkNear(result.area + center.area, bar_area.area, 2.0e-10,
              "annulus/bar and bar/center partition the bar");
    check(result.rings.size() == 2,
          "annulus/bar intersection has two components");
    for (const auto& ring : result.rings) {
        check(!ring.is_hole && ring.depth == 0,
              "each annulus/bar component is an exterior");
        check(ring.vertices.front().x == ring.vertices.back().x &&
              ring.vertices.front().y == ring.vertices.back().y &&
              ring.vertices.front().z == ring.vertices.back().z,
              "component ring closes exactly");
    }
}

void testIntersectionWithHole() {
    auto annulus = boxPolygon(-40.0, 40.0, -40.0, 40.0);
    annulus.holes.push_back(
        boxPolygon(-10.0, 10.0, -10.0, 10.0).exterior);
    const auto inner = boxPolygon(-20.0, 20.0, -20.0, 20.0);
    const auto hole = boxPolygon(-10.0, 10.0, -10.0, 10.0);
    const auto inner_area = spherical::polygonArea(inner);
    const auto hole_area = spherical::polygonArea(hole);
    const auto result = spherical::intersect(annulus, inner);
    check(result.ok(), "holed intersection is valid");
    checkNear(result.area, inner_area.area - hole_area.area, 2.0e-10,
              "holed intersection area");
    check(result.rings.size() == 2, "holed intersection has two rings");
    int holes = 0;
    int exteriors = 0;
    for (const auto& ring : result.rings) {
        if (ring.is_hole) ++holes;
        else ++exteriors;
    }
    check(holes == 1 && exteriors == 1, "one hole is nested in one exterior");
}

void testSharedEdgeIsZeroArea() {
    const auto a = boxPolygon(0.0, 10.0, 0.0, 10.0);
    const auto b = boxPolygon(10.0, 20.0, 0.0, 10.0);
    const auto result = spherical::intersect(a, b);
    check(result.ok(), "shared-edge intersection is valid");
    check(result.rings.empty(), "shared edge alone produces no ring");
    checkNear(result.area, 0.0, 1.0e-15, "shared edge has zero area");
}

void testThinCrescent() {
    const double width = 1.0e-5;
    const double height = 1.0e-4;
    spherical::Polygon a;
    a.exterior.vertices = {
        spherical::Vec3(1.0, 0.0, 0.0),
        spherical::fromLonLatDegrees(width * 0.5, 0.0),
        spherical::fromLonLatDegrees(width * 0.5, height)};
    spherical::Polygon b;
    b.exterior.vertices = {
        spherical::Vec3(1.0, 0.0, 0.0),
        spherical::fromLonLatDegrees(width * 1.5, 0.0),
        spherical::fromLonLatDegrees(width * 0.5, height * 2.0)};
    const auto area_a = spherical::polygonArea(a);
    const auto area_b = spherical::polygonArea(b);
    const auto result = spherical::intersect(a, b);
    check(area_a.ok() && area_b.ok() && result.ok(),
          "thin triangles are valid");
    check(area_a.area > 0.0 && area_a.area < 1.0e-12,
          "thin triangle has tiny area");
    check(result.area > 0.0 &&
              result.area <= area_a.area * (1.0 + 1.0e-10),
          "thin overlap survives as a positive sliver");
}

void testCentroidContainment() {
    const auto outer = boxPolygon(-30.0, 30.0, -30.0, 30.0);
    const auto inner = boxPolygon(-5.0, 5.0, -5.0, 5.0);
    const auto inner_area = spherical::polygonArea(inner);
    const auto result = spherical::intersect(outer, inner);
    check(result.ok(), "containment intersection is valid");
    checkNear(result.area, inner_area.area, 1.0e-12,
              "containment intersection area");
    check(result.rings.size() == 1, "containment has one ring");
}

void testBowTieRejected() {
    const auto bow_tie = lonLatPolygon({
        {0.0, 0.0}, {10.0, 10.0}, {0.0, 10.0}, {10.0, 0.0}});
    const auto result = spherical::polygonArea(bow_tie);
    check(!result.ok(), "self-intersecting bow tie is rejected");
    check(result.status == spherical::Status::self_intersection,
          "bow tie reports self-intersection");
}

void testTouchingVertex() {
    const auto a = boxPolygon(0.0, 10.0, 0.0, 10.0);
    const auto b = boxPolygon(10.0, 20.0, 10.0, 20.0);
    const auto result = spherical::intersect(a, b);
    check(result.ok(), "vertex-touching polygons are valid");
    check(result.rings.empty(), "single touching vertex has no area");
    checkNear(result.area, 0.0, 1.0e-15, "single touching vertex area");
}

void testIntersectionRingValidity() {
    auto a = boxPolygon(-30.0, 30.0, -30.0, 30.0);
    a.holes.push_back(boxPolygon(-8.0, 8.0, -8.0, 8.0).exterior);
    const auto b = boxPolygon(-20.0, 20.0, -20.0, 20.0);
    const auto result = spherical::intersect(a, b);
    check(result.ok(), "validation intersection is valid");
    for (const auto& ring : result.rings) {
        spherical::Ring open;
        open.vertices = ring.vertices;
        if (!open.vertices.empty()) open.vertices.pop_back();
        spherical::Polygon single;
        single.exterior = open;
        const auto checked = spherical::polygonArea(single);
        check(checked.ok(), "each output ring is simple");
    }
}

void testLargeResult() {
    std::vector<std::pair<double, double>> a_points;
    std::vector<std::pair<double, double>> b_points;
    for (int i = 0; i < 64; ++i) {
        const double lon = 360.0 * i / 64.0;
        a_points.emplace_back(lon, -10.0);
        b_points.emplace_back(lon + 45.0, -20.0);
    }
    const auto a = lonLatPolygon(a_points);
    const auto b = lonLatPolygon(b_points);
    const auto result = spherical::intersect(a, b);
    const auto reverse = spherical::intersect(b, a);
    check(result.ok() && reverse.ok(), "large cap intersection is valid");
    checkNear(result.area, reverse.area, 2.0e-10,
              "large cap intersection is symmetric");
    check(result.area > 2.0 * 3.14159265358979323846,
          "intersection of two large caps remains large");
    check(result.rings.size() == 1, "large intersection has one outer ring");
    check(result.rings[0].depth == 0 && !result.rings[0].is_hole,
          "large intersection ring is exterior");
}

void testLargeIntersectionWithHole() {
    std::vector<std::pair<double, double>> outer_points;
    std::vector<std::pair<double, double>> hole_points;
    std::vector<std::pair<double, double>> container_points;
    for (int i = 0; i < 64; ++i) {
        const double lon = 360.0 * i / 64.0;
        outer_points.emplace_back(lon, -10.0);
        hole_points.emplace_back(lon, 80.0);
        container_points.emplace_back(lon, -80.0);
    }
    auto a = lonLatPolygon(outer_points, {hole_points});
    const auto container = lonLatPolygon(container_points);
    const auto area_a = spherical::polygonArea(a);
    const auto result = spherical::intersect(a, container);
    check(area_a.ok() && result.ok(),
          "large holed intersection is valid");
    checkNear(result.area, area_a.area, 2.0e-10,
              "large holed region passes through container");
    check(result.rings.size() == 2,
          "large holed intersection keeps outer and hole");
    int holes = 0;
    int exteriors = 0;
    for (const auto& ring : result.rings) {
        if (ring.is_hole) ++holes;
        else ++exteriors;
    }
    check(holes == 1 && exteriors == 1,
          "large holed intersection nesting is correct");
}

void testRandomizedBoxes() {
    std::mt19937_64 rng(0x9e3779b97f4a7c15ULL);
    std::uniform_real_distribution<double> lon(-180.0, 180.0);
    std::uniform_real_distribution<double> lat(-60.0, 60.0);
    std::uniform_real_distribution<double> size(0.2, 10.0);
    std::uniform_real_distribution<double> shift(0.0, 1.0);
    for (int i = 0; i < 100; ++i) {
        const double cw = 0.5 * size(rng);
        const double ch = 0.5 * size(rng);
        const double x = lon(rng);
        const double y = lat(rng);
        auto a = boxPolygon(x - cw, x + cw, y - ch, y + ch);
        auto b = boxPolygon(x - cw + shift(rng) * cw,
                            x + cw + shift(rng) * cw,
                            y - ch + shift(rng) * ch,
                            y + ch + shift(rng) * ch);
        if (i % 4 == 0) {
            const double h = 0.2 * std::min(cw, ch);
            a.holes.push_back(
                boxPolygon(x - h, x + h, y - h, y + h).exterior);
        }
        const auto area_a = spherical::polygonArea(a);
        const auto area_b = spherical::polygonArea(b);
        const auto ab = spherical::intersect(a, b);
        const auto ba = spherical::intersect(b, a);
        check(area_a.ok() && area_b.ok() && ab.ok() && ba.ok(),
              "randomized boxes are valid");
        if (!area_a.ok() || !area_b.ok() || !ab.ok() || !ba.ok()) continue;
        const double scale =
            std::max(1.0, std::min(area_a.area, area_b.area));
        checkNear(ab.area, ba.area, 2.0e-9 * scale,
                  "randomized intersection is symmetric");
        check(ab.area <= std::min(area_a.area, area_b.area) +
                             2.0e-9 * scale,
              "randomized intersection does not exceed either operand");
        for (const auto& ring : ab.rings) {
            spherical::Polygon single;
            single.exterior.vertices = ring.vertices;
            single.exterior.vertices.pop_back();
            const auto checked = spherical::polygonArea(single);
            check(checked.ok() &&
                      checked.status == spherical::Status::ok,
                  "randomized output ring is simple");
        }
    }
}

void testMultipleHoles() {
    auto a = boxPolygon(-30.0, 30.0, -30.0, 30.0);
    a.holes.push_back(
        boxPolygon(-20.0, -10.0, -20.0, -10.0).exterior);
    a.holes.push_back(
        boxPolygon(-5.0, 5.0, -5.0, 5.0).exterior);
    a.holes.push_back(
        boxPolygon(10.0, 20.0, 10.0, 20.0).exterior);
    const auto area = spherical::polygonArea(a);
    const auto result = spherical::intersect(a, a);
    check(area.ok() && result.ok(), "multi-hole polygon is valid");
    checkNear(result.area, area.area, 2.0e-10,
              "multi-hole self-intersection area");
    check(result.rings.size() == 4,
          "multi-hole result has one exterior and three holes");
    int holes = 0;
    for (const auto& ring : result.rings) {
        if (ring.is_hole) {
            ++holes;
            check(ring.depth == 1, "multi-hole nesting depth is one");
            check(ring.parent >= 0, "multi-hole has a parent");
        }
    }
    check(holes == 3, "all three holes are represented");
}

}  // namespace

int main() {
    testEquatorHemisphere();
    testPolarCap();
    testDatelineRectangleLikeRing();
    testIdenticalIntersection();
    testHoleArea();
    testInvalidInputs();
    testDisjoint();
    testLargeCap();
    testAnnulusBarTwoComponents();
    testIntersectionWithHole();
    testSharedEdgeIsZeroArea();
    testThinCrescent();
    testCentroidContainment();
    testBowTieRejected();
    testTouchingVertex();
    testIntersectionRingValidity();
    testLargeResult();
    testLargeIntersectionWithHole();
    testRandomizedBoxes();
    testMultipleHoles();

    if (failures == 0) {
        std::printf("all spherical geometry tests passed\n");
        return 0;
    }
    std::fprintf(stderr, "%d test(s) failed\n", failures);
    return 1;
}
