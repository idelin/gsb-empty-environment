#include "msum/exact_minkowski.hpp"

#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

namespace {

msum::Polygon square(double x, double y, double w, double h) {
    msum::Polygon p;
    p.outer_x = {x, x + w, x + w, x};
    p.outer_y = {y, y, y + h, y + h};
    return p;
}

msum::Polygon polygon(std::vector<double> xs, std::vector<double> ys,
                      std::vector<msum::Contour> holes = {}) {
    msum::Polygon p;
    p.outer_x = std::move(xs);
    p.outer_y = std::move(ys);
    p.holes = std::move(holes);
    return p;
}

bool near(double a, double b, double tol = 2e-12) {
    return std::fabs(a - b) <=
           tol * std::max(1.0, std::max(std::fabs(a), std::fabs(b)));
}

int failures = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,      \
                         #cond);                                               \
            ++failures;                                                        \
        }                                                                      \
    } while (0)

double orient(double ax, double ay, double bx, double by, double cx,
              double cy) {
    return (ax - cx) * (by - cy) - (ay - cy) * (bx - cx);
}

bool segments_intersect(double ax, double ay, double bx, double by, double cx,
                        double cy, double dx, double dy) {
    const double o1 = orient(ax, ay, bx, by, cx, cy);
    const double o2 = orient(ax, ay, bx, by, dx, dy);
    const double o3 = orient(cx, cy, dx, dy, ax, ay);
    const double o4 = orient(cx, cy, dx, dy, bx, by);
    return ((o1 > 0) != (o2 > 0)) && ((o3 > 0) != (o4 > 0));
}

void check_simple_result(const msum::Result& r) {
    for (const msum::Loop& l : r.loops) {
        CHECK(l.xs.size() >= 3);
        CHECK(l.ys.size() == l.xs.size());
        double a = 0.0;
        for (std::size_t i = 0; i < l.xs.size(); ++i) {
            const std::size_t j = (i + 1) % l.xs.size();
            a += l.xs[i] * l.ys[j] - l.xs[j] * l.ys[i];
        }
        a *= 0.5;
        CHECK(l.hole ? a < 0.0 : a > 0.0);
        const std::size_t n = l.xs.size();
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t ip = (i + n - 1) % n;
            const std::size_t in = (i + 1) % n;
            CHECK(std::fabs(orient(l.xs[ip], l.ys[ip], l.xs[i], l.ys[i],
                                  l.xs[in], l.ys[in])) > 1e-14);
        }
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t i2 = (i + 1) % n;
            for (std::size_t j = i + 1; j < n; ++j) {
                const std::size_t j2 = (j + 1) % n;
                if (i == j || i2 == j || j2 == i) continue;
                CHECK(!segments_intersect(l.xs[i], l.ys[i], l.xs[i2],
                                          l.ys[i2], l.xs[j], l.ys[j],
                                          l.xs[j2], l.ys[j2]));
            }
        }
    }
}

void test_square_square() {
    msum::Solver s;
    msum::Result r;
    const msum::Status st =
        s.compute(square(0, 0, 1, 1), square(0, 0, 1, 1), r);
    CHECK(st == msum::Status::ok);
    CHECK(r.loops.size() == 1);
    CHECK(r.components.size() == 1);
    CHECK(near(r.area, 4.0));
    CHECK(near(r.perimeter, 8.0));
    check_simple_result(r);
}

void test_point_translation() {
    msum::Solver s;
    msum::Result r;
    auto p = polygon({0, 1, 1, 0}, {0, 0, 1, 1});
    auto q = polygon({5}, {7});
    CHECK(s.compute(p, q, r) == msum::Status::ok);
    CHECK(r.loops.size() == 1);
    CHECK(near(r.area, 1.0));
    CHECK(near(r.loops[0].xs[0], 5.0));
}

void test_l_shape() {
    msum::Solver s;
    msum::Result r;
    auto l = polygon({0, 2, 2, 1, 1, 0}, {0, 0, 1, 1, 2, 2});
    CHECK(s.compute(l, polygon({0}, {0}), r) == msum::Status::ok);
    CHECK(r.loops.size() == 1);
    CHECK(near(r.area, 3.0));
}

void test_hole_partially_filled() {
    msum::Solver s;
    msum::Result r;
    msum::Contour hole;
    hole.xs = {0.25, 0.75, 0.75, 0.25};
    hole.ys = {0.25, 0.25, 0.75, 0.75};
    auto plate = polygon({0, 1, 1, 0}, {0, 0, 1, 1}, {hole});
    CHECK(s.compute(plate, polygon({0}, {0}), r) == msum::Status::ok);
    CHECK(r.loops.size() == 2);
    CHECK(r.components.size() == 1);
    CHECK(r.components[0].holes.size() == 1);
    CHECK(near(r.area, 1.0 - 0.25));
    check_simple_result(r);
}

void test_hole_disappears() {
    msum::Solver s;
    msum::Result r;
    msum::Contour hole;
    hole.xs = {0.4, 0.6, 0.6, 0.4};
    hole.ys = {0.4, 0.4, 0.6, 0.6};
    auto plate = polygon({0, 1, 1, 0}, {0, 0, 1, 1}, {hole});
    CHECK(s.compute(plate, square(0, 0, 0.2, 0.2), r) == msum::Status::ok);
    CHECK(r.loops.size() == 1);
    CHECK(r.components.size() == 1);
    // The 0.2 square sweep fills the entire 0.2 x 0.2 hole and adds a 0.2
    // border, so the exact sum is the full 1.2 x 1.2 outer square.
    CHECK(near(r.area, 1.44));
}

void test_segment_polygon() {
    msum::Solver s;
    msum::Result r;
    auto seg = polygon({0, 1}, {0, 0});
    auto sq = square(0, 0, 1, 1);
    CHECK(s.compute(seg, sq, r) == msum::Status::ok);
    CHECK(r.loops.size() == 1);
    CHECK(near(r.area, 2.0));
    check_simple_result(r);
}

void test_segment_segment() {
    msum::Solver s;
    msum::Result r;
    auto horizontal = polygon({0, 1}, {0, 0});
    auto vertical = polygon({0, 0}, {0, 1});
    CHECK(s.compute(horizontal, vertical, r) == msum::Status::ok);
    CHECK(r.loops.size() == 1);
    CHECK(near(r.area, 1.0));
    check_simple_result(r);
}

void test_point_point() {
    msum::Solver s;
    msum::Result r;
    auto p = polygon({2}, {3});
    auto q = polygon({-1}, {4});
    CHECK(s.compute(p, q, r) == msum::Status::ok);
    CHECK(r.loops.empty());
    CHECK(near(r.area, 0.0));
}

void test_repeated_vertices() {
    msum::Solver s;
    msum::Result r;
    auto with_junk = polygon({0, 0, 1, 1, 1, 0}, {0, 0, 0, 1, 1, 1});
    CHECK(s.compute(with_junk, square(0, 0, 1, 1), r) == msum::Status::ok);
    CHECK(r.loops.size() == 1);
    CHECK(near(r.area, 4.0));
}

void test_l_square() {
    msum::Solver s;
    msum::Result r;
    auto l = polygon({0, 2, 2, 1, 1, 0}, {0, 0, 1, 1, 2, 2});
    CHECK(s.compute(l, square(0, 0, 1, 1), r) == msum::Status::ok);
    CHECK(r.loops.size() == 1);
    CHECK(r.components.size() == 1);
    CHECK(near(r.area, 8.0));
    check_simple_result(r);
}

void test_l_l() {
    msum::Solver s;
    msum::Result r;
    auto l = polygon({0, 2, 2, 1, 1, 0}, {0, 0, 1, 1, 2, 2});
    CHECK(s.compute(l, l, r) == msum::Status::ok);
    CHECK(r.loops.size() == 1);
    CHECK(r.components.size() == 1);
    CHECK(near(r.area, 13.0));
    check_simple_result(r);
}

void test_nested_islands() {
    msum::Region region;
    msum::Contour outer;
    outer.xs = {0, 10, 10, 0};
    outer.ys = {0, 0, 10, 10};
    msum::Contour hole;
    hole.xs = {2, 2, 8, 8};
    hole.ys = {2, 8, 8, 2};
    msum::Contour island;
    island.xs = {4, 6, 6, 4};
    island.ys = {4, 4, 6, 6};
    msum::Contour inner_hole;
    inner_hole.xs = {4.5, 4.5, 5.5, 5.5};
    inner_hole.ys = {4.5, 5.5, 5.5, 4.5};
    region.contours = {outer, hole, island, inner_hole};

    msum::Polygon point;
    point.outer_x = {1};
    point.outer_y = {1};
    msum::Solver s;
    msum::Result r;
    CHECK(s.compute(region, point, r) == msum::Status::ok);
    CHECK(r.loops.size() == 4);
    CHECK(r.components.size() == 2);
    CHECK(near(r.area, 67.0));
    CHECK(r.components[0].holes.size() == 1);
    CHECK(r.components[1].holes.size() == 1);
    for (const msum::Loop& l : r.loops) {
        CHECK(l.hole == ((l.depth % 2) != 0));
    }
    check_simple_result(r);
}

void test_errors() {
    msum::Solver s;
    msum::Result r;
    auto bad = polygon({0, 1, 1, 0, 1}, {0, 0, 1, 1, 0});
    CHECK(s.compute(bad, square(0, 0, 1, 1), r) ==
          msum::Status::self_intersection);
    auto nan = polygon(
        {0, 1, 1, 0},
        {0, 0, 1, std::numeric_limits<double>::quiet_NaN()});
    CHECK(s.compute(nan, square(0, 0, 1, 1), r) ==
          msum::Status::non_finite_input);
}

} // namespace

int main() {
    test_square_square();
    test_point_translation();
    test_l_shape();
    test_hole_partially_filled();
    test_hole_disappears();
    test_segment_polygon();
    test_segment_segment();
    test_point_point();
    test_repeated_vertices();
    test_l_square();
    test_l_l();
    test_nested_islands();
    test_errors();
    if (failures == 0) {
        std::puts("all tests passed");
        return 0;
    }
    std::fprintf(stderr, "%d failures\n", failures);
    return 1;
}
