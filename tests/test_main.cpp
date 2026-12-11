#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "cnested/nesting.h"
#include "cnested/collision.h"
#include "cnested/distance.h"
#include "cnested/region.h"
#include "cnested/validate.h"

using namespace cnested;
using namespace cnested::detail;

namespace {
int g_fail = 0;
int g_checks = 0;

void verify_placements(const NestingInput& in, const NestingResult& r,
                       real clearance = 0);

#define CHECK(cond)                                                       \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            ++g_fail;                                                     \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                 \
    } while (0)

#define CHECK_NEAR(a, b, eps)                                             \
    do {                                                                  \
        ++g_checks;                                                       \
        long double dd = std::fabs((long double)(a) - (long double)(b));  \
        if (dd > (eps)) {                                                 \
            ++g_fail;                                                     \
            std::printf("FAIL %s:%d  |%s-%s|=%.3Le > %.0Le\n",            \
                        __FILE__, __LINE__, #a, #b, dd, (long double)(eps)); \
        }                                                                 \
    } while (0)

Curve seg(Vec2 a, Vec2 b) {
    Curve c; c.a = a; c.b = b; c.is_arc = false; return c;
}

// Axis aligned rectangle loop (CCW).
Loop rect(real x0, real y0, real x1, real y1) {
    Loop l;
    l.curves = {
        seg({x0, y0}, {x1, y0}),
        seg({x1, y0}, {x1, y1}),
        seg({x1, y1}, {x0, y1}),
        seg({x0, y1}, {x0, y0}),
    };
    return l;
}

// Full circle as two half-circle arcs (CCW outer loop).
Loop circle(real cx, real cy, real r) {
    Loop l;
    Vec2 L{cx - r, cy}, R{cx + r, cy}, C{cx, cy};
    Curve top; top.a = L; top.b = R; top.center = C;
    top.is_arc = true; top.sweep = true;   // upper half CCW
    Curve bot; bot.a = R; bot.b = L; bot.center = C;
    bot.is_arc = true; bot.sweep = true;   // lower half CCW
    l.curves = {top, bot};
    return l;
}

Part box_part(real w, real h, const std::vector<real>& rots) {
    Part p;
    p.name = "box";
    p.outer = rect(0, 0, w, h);
    p.allowed_rotations = rots;
    return p;
}

void test_vector_math() {
    CHECK_NEAR(cross(Vec2{1, 0}, Vec2{0, 1}), 1, 1e-15);
    CHECK_NEAR(norm(Vec2{3, 4}), 5, 1e-15);
    CHECK_NEAR(dot(Vec2{1, 2}, Vec2{3, 4}), 11, 1e-15);
    Vec2 r = rotate(Vec2{1, 0}, PI / 2);
    CHECK_NEAR(r.x, 0, 1e-15);
    CHECK_NEAR(r.y, 1, 1e-15);
}

void test_seg_distances() {
    CHECK_NEAR(seg_seg_dist({0, 0}, {2, 0}, {1, 1}, {1, 3}), 1, 1e-12);
    CHECK_NEAR(point_seg_dist({0, 1}, {0, 0}, {2, 0}), 1, 1e-12);
    // Crossing segments have zero min distance but no transverse flag issue.
    CHECK(seg_seg_cross({0, 0}, {2, 2}, {0, 2}, {2, 0}));
    CHECK(!seg_seg_cross({0, 0}, {1, 1}, {2, 2}, {3, 3}));
}

void test_arc_geometry() {
    Loop c = circle(0, 0, 2);
    CHECK(validate_loop(c));
    CHECK_NEAR(std::abs(loop_signed_area(c)), PI * 4, 1e-10);
    // Point in/out of circle.
    CHECK(point_in_loop({0, 0}, c));
    CHECK(!point_in_loop({3, 0}, c));
    // Arc distance: external tangent circles radius 2 and 1, centres 3 apart.
    Loop small = circle(3, 0, 1);
    real d = std::numeric_limits<real>::infinity();
    for (const Curve& a : c.curves)
        for (const Curve& b : small.curves)
            d = std::min(d, min_curve_distance(a, b));
    CHECK_NEAR(d, 0, 1e-10);
    // Separated by one unit: centres 4 apart.
    Loop sep = circle(4, 0, 1);
    d = std::numeric_limits<real>::infinity();
    for (const Curve& a : c.curves)
        for (const Curve& b : sep.curves)
            d = std::min(d, min_curve_distance(a, b));
    CHECK_NEAR(d, 1, 1e-10);
}

void test_self_intersection() {
    Loop bow;
    bow.curves = {
        seg({0, 0}, {2, 2}),
        seg({2, 2}, {2, 0}),
        seg({2, 0}, {0, 2}),
        seg({0, 2}, {0, 0}),
    };
    CHECK(!validate_loop(bow));
    Loop good = rect(0, 0, 1, 1);
    CHECK(validate_loop(good));
}

void test_hole_topology() {
    Part p;
    p.outer = rect(0, 0, 10, 10);
    p.holes.push_back(rect(3, 3, 6, 6));
    p.allowed_rotations = {0};
    CHECK(validate_hole_topology(p));

    Part bad = p;
    bad.holes[0] = rect(-1, -1, 2, 2);  // crosses outer boundary
    CHECK(!validate_hole_topology(bad));

    Part nested = p;
    nested.holes.push_back(rect(4, 4, 5, 5));  // inside the first hole
    CHECK(!validate_hole_topology(nested));
}

void test_does_not_fit() {
    NestingInput in;
    in.strip_width = 5;
    in.clearance = 0;
    in.parts.push_back(box_part(10, 8, {0}));
    NestingResult r = nest(in);
    CHECK(r.status == Status::DoesNotFitStripWidth);
}

void test_simple_packing() {
    NestingInput in;
    in.strip_width = 10;
    in.clearance = 0;
    in.restarts = 2;
    for (int i = 0; i < 4; ++i)
        in.parts.push_back(box_part(2, 2, {0}));
    NestingResult r = nest(in);
    CHECK(r.status == Status::Ok);
    CHECK(r.placements.size() == 4);
    CHECK(r.length > 0);
    // Four 2x2 boxes (area 16) in a width-10 strip; optimal length is 4.
    CHECK_NEAR(r.length, 4.0, 1e-9);
    CHECK_NEAR(r.utilization, 16.0L / (4.0L * 10.0L), 1e-9);
    // Verify zero overlap and containment independently.
    verify_placements(in, r);
}

void test_clearance_respected() {
    NestingInput in;
    in.strip_width = 20;
    in.clearance = 0.5;
    in.restarts = 1;
    for (int i = 0; i < 3; ++i)
        in.parts.push_back(box_part(2, 2, {0}));
    NestingResult r = nest(in);
    CHECK(r.status == Status::Ok);
    verify_placements(in, r, 0.5);
}

void test_rotation_choice() {
    NestingInput in;
    in.strip_width = 6;
    in.clearance = 0;
    in.restarts = 1;
    // Part 8 wide x 5 tall: at rot 0 height 5 fits; a 90deg rotation makes
    // height 8 which does not fit, so the solver keeps rot 0 and uses length.
    in.parts.push_back(box_part(8, 5, {0, PI / 2}));
    NestingResult r = nest(in);
    CHECK(r.status == Status::Ok);
    CHECK_NEAR(r.placements.front().rotation, 0, 1e-12);

    // Conversely a 5 wide x 8 tall part fits only after a 90deg rotation.
    NestingInput in2;
    in2.strip_width = 6;
    in2.clearance = 0;
    in2.restarts = 1;
    in2.parts.push_back(box_part(5, 8, {0, PI / 2}));
    NestingResult r2 = nest(in2);
    CHECK(r2.status == Status::Ok);
    CHECK_NEAR(r2.placements.front().rotation, PI / 2, 1e-12);
}

void test_hole_nesting() {
    // Big plate with a large hole; small parts should be allowed inside.
    NestingInput in;
    in.strip_width = 30;
    in.clearance = 0.2;
    in.restarts = 2;

    Part plate;
    plate.outer = rect(0, 0, 20, 20);
    plate.holes.push_back(rect(6, 6, 14, 14));  // 8x8 hole
    plate.allowed_rotations = {0};
    in.parts.push_back(plate);
    for (int i = 0; i < 2; ++i)
        in.parts.push_back(box_part(3, 3, {0}));

    NestingResult r = nest(in);
    CHECK(r.status == Status::Ok);
    verify_placements(in, r, 0.2);
}

// Rebuild transformed parts and exhaustively check bounds + clearance.
void verify_placements(const NestingInput& in, const NestingResult& r,
                       real clearance) {
    std::vector<PlacedPart> placed;
    for (const Placement& pl : r.placements) {
        const Part& p = in.parts[pl.part_index];
        PlacedPart pp = make_placed(p, pl.rotation, pl.pos);
        CHECK(pp.box.miny >= clearance - 1e-11);
        CHECK(pp.box.maxy <= in.strip_width - clearance + 1e-11);
        for (const PlacedPart& q : placed) {
            bool cross = false;
            real md = std::numeric_limits<real>::infinity();
            for (const Loop& la : pp.loops)
                for (const Curve& ca : la.curves)
                    for (const Loop& lb : q.loops)
                        for (const Curve& cb : lb.curves) {
                            if (curves_cross(ca, cb)) cross = true;
                            md = std::min(md, min_curve_distance(ca, cb));
                        }
            CHECK(!cross);
            SolidPart sa{&pp.loops[0], {}}, sb{&q.loops[0], {}};
            for (size_t i = 1; i < pp.loops.size(); ++i)
                sa.holes.push_back(&pp.loops[i]);
            for (size_t i = 1; i < q.loops.size(); ++i)
                sb.holes.push_back(&q.loops[i]);
            bool overlap = solids_area_overlap(sa, sb);
            if (overlap) {
                std::printf("OVERLAP md=%.4f boxA=(%.2f,%.2f,%.2f,%.2f) "
                            "boxB=(%.2f,%.2f,%.2f,%.2f)\n", double(md),
                            double(pp.box.minx), double(pp.box.miny),
                            double(pp.box.maxx), double(pp.box.maxy),
                            double(q.box.minx), double(q.box.miny),
                            double(q.box.maxx), double(q.box.maxy));
            }
            CHECK(!overlap);
            CHECK(md + 1e-11 >= clearance);
        }
        placed.push_back(pp);
    }
}

// L-shaped concave part (CCW): an 4x4 square missing its top-right 2x2.
Part l_shape(const std::vector<real>& rots) {
    Part p;
    p.name = "L";
    p.outer.curves = {
        seg({0, 0}, {4, 0}), seg({4, 0}, {4, 2}),
        seg({4, 2}, {2, 2}), seg({2, 2}, {2, 4}),
        seg({2, 4}, {0, 4}), seg({0, 4}, {0, 0}),
    };
    p.allowed_rotations = rots;
    return p;
}

void test_concave_interlock() {
    NestingInput in;
    in.strip_width = 12;
    in.clearance = 0;
    in.restarts = 2;
    for (int i = 0; i < 4; ++i)
        in.parts.push_back(l_shape({0, PI / 2, PI, 3 * PI / 2}));
    NestingResult r = nest(in);
    CHECK(r.status == Status::Ok);
    CHECK(r.placements.size() == 4);
    verify_placements(in, r);
}

void test_arc_packing() {
    NestingInput in;
    in.strip_width = 20;
    in.clearance = 0.1;
    in.restarts = 2;
    for (int i = 0; i < 5; ++i) {
        Part p;
        p.name = "disc";
        p.outer = circle(0, 0, 1.5);  // full circular loop from arcs
        p.allowed_rotations = {0};
        in.parts.push_back(p);
    }
    NestingResult r = nest(in);
    CHECK(r.status == Status::Ok);
    CHECK(r.placements.size() == 5);
    verify_placements(in, r, 0.1);
}

void test_error_codes() {
    NestingInput in;
    in.strip_width = 10;
    in.clearance = 0;
    Part p = box_part(2, 2, {0});
    in.parts.push_back(p);

    // Missing allowed rotation.
    NestingInput bad = in;
    bad.parts[0].allowed_rotations.clear();
    CHECK(nest(bad).status == Status::NoAllowedRotation);

    // Invalid (zero/negative) strip width.
    NestingInput bad2 = in;
    bad2.strip_width = -1;
    CHECK(nest(bad2).status == Status::InvalidArgument);

    // Self-intersecting loop.
    NestingInput bad3 = in;
    bad3.parts[0].outer.curves = {
        seg({0, 0}, {2, 2}), seg({2, 2}, {2, 0}),
        seg({2, 0}, {0, 2}), seg({0, 2}, {0, 0})};
    CHECK(nest(bad3).status == Status::SelfIntersectingOrInvalidLoop);
}

}  // namespace

int main() {
    test_concave_interlock();
    test_arc_packing();
    test_error_codes();
    test_vector_math();
    test_seg_distances();
    test_arc_geometry();
    test_self_intersection();
    test_hole_topology();
    test_does_not_fit();
    test_simple_packing();
    test_clearance_respected();
    test_rotation_choice();
    test_hole_nesting();
    std::printf("checks=%d failures=%d\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
