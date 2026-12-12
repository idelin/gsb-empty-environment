#include "planar/planar.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void check(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(1);
    }
}

void check_close(double actual, double expected, double tolerance, const std::string& message) {
    check(std::isfinite(actual), message + " (non-finite result)");
    check(std::fabs(actual - expected) <= tolerance, message);
}

void check_dcel(const planar::Arrangement& arrangement) {
    for (const planar::HalfEdge& edge : arrangement.half_edges()) {
        check(edge.twin < arrangement.half_edges().size(), "twin in range");
        check(edge.next < arrangement.half_edges().size(), "next in range");
        check(edge.prev < arrangement.half_edges().size(), "prev in range");
        check(arrangement.half_edges()[edge.twin].twin == edge.id, "twin symmetry");
        check(arrangement.half_edges()[edge.next].prev == edge.id, "next/prev symmetry");
        check(arrangement.half_edges()[edge.prev].next == edge.id, "prev/next symmetry");
        check(arrangement.half_edges()[edge.next].origin == edge.target, "next starts at target");
    }
}

void check_rectangles(
    const std::vector<planar::Segment>& segments,
    std::size_t expected_vertices,
    std::size_t expected_edges,
    std::size_t expected_faces,
    double bounded_area) {
    planar::Arrangement arrangement = planar::build(segments);
    check_dcel(arrangement);
    check(arrangement.vertex_count() == expected_vertices, "vertex count");
    check(arrangement.edge_count() == expected_edges, "edge count");
    check(arrangement.face_count() == expected_faces, "face count");
    double area = 0.0;
    for (const planar::Face& face : arrangement.faces()) {
        if (face.bounded) {
            area += face.area;
        }
    }
    check_close(area, bounded_area, 1e-12, "bounded area sum");
    check(
        arrangement.euler_characteristic()
            == static_cast<double>(arrangement.connected_components() + 1U),
        "Euler characteristic");
}

void square_tests() {
    const std::vector<planar::Segment> square = {
        {{0.0, 0.0}, {1.0, 0.0}},
        {{1.0, 0.0}, {1.0, 1.0}},
        {{1.0, 1.0}, {0.0, 1.0}},
        {{0.0, 1.0}, {0.0, 0.0}}
    };
    check_rectangles(square, 4, 4, 2, 1.0);
    planar::Arrangement arrangement = planar::build(square);
    const planar::QueryResult inside = arrangement.locate({0.5, 0.5});
    check(inside.location == planar::Location::inside, "point inside square");
    check(arrangement.faces()[inside.face].bounded, "inside face bounded");
    check_close(arrangement.faces()[inside.face].area, 1.0, 1e-12, "square area");
    check(arrangement.locate({0.0, 0.0}).location == planar::Location::vertex,
          "corner is vertex");
    check(arrangement.locate({0.5, 0.0}).location == planar::Location::edge,
          "edge midpoint is edge");
    check(arrangement.locate({2.0, 0.5}).location == planar::Location::unbounded,
          "outside is unbounded");
    check(arrangement.locate({0.5, 2.0}).face == arrangement.unbounded_face(),
          "outer face id");
}

void overlap_tests() {
    const std::vector<planar::Segment> overlap = {
        {{0.0, 0.0}, {2.0, 0.0}},
        {{1.0, 0.0}, {3.0, 0.0}}
    };
    planar::Arrangement arrangement = planar::build(overlap);
    check_dcel(arrangement);
    check(arrangement.vertex_count() == 4, "overlap split vertices");
    check(arrangement.edge_count() == 3, "overlap merged edges");
    check(arrangement.face_count() == 1, "overlap only unbounded face");
    check(arrangement.locate({1.5, 0.0}).location == planar::Location::edge,
          "overlap interval is edge");
    check(arrangement.locate({1.5, 0.1}).location == planar::Location::unbounded,
          "outside overlap");
}

void concurrent_lines_tests() {
    const std::vector<planar::Line> lines = {
        {{-1.0, 0.0}, {1.0, 0.0}},
        {{0.0, -1.0}, {0.0, 1.0}},
        {{-1.0, -1.0}, {1.0, 1.0}}
    };
    planar::Arrangement arrangement = planar::build({}, lines);
    check_dcel(arrangement);
    check(arrangement.vertex_count() == 9, "three concurrent lines vertex count");
    check(arrangement.edge_count() == 14, "three concurrent lines edge count");
    check(arrangement.face_count() == 7, "three concurrent lines face count");
    check(
        arrangement.locate({0.0, 0.0}).location == planar::Location::vertex,
        "concurrent vertex");
    check(
        arrangement.locate({0.2, 0.1}).location != planar::Location::edge,
        "sector point is not edge");
    check(
        arrangement.locate({-0.2, 0.1}).location != planar::Location::edge,
        "other sector point is not edge");
}

void near_parallel_and_translation_tests() {
    std::vector<planar::Primitive> primitives;
    primitives.push_back(planar::Primitive::line({1000000.0, 1000000.0},
                                                  {1000001.0, 1000000.0}));
    primitives.push_back(planar::Primitive::line({1000000.0, 1000000.0000000001},
                                                  {1000001.0, 1000000.0000000001}));
    planar::Arrangement bands = planar::build(primitives);
    check_dcel(bands);
    check(bands.uses_clip_box(), "lines use clip box");
    check(bands.face_count() >= 3, "near-parallel bands");

    const double ox = 1000000.0;
    const double oy = 1000000.0;
    const std::vector<planar::Segment> square = {
        {{ox, oy}, {ox + 1.0, oy}},
        {{ox + 1.0, oy}, {ox + 1.0, oy + 1.0}},
        {{ox + 1.0, oy + 1.0}, {ox, oy + 1.0}},
        {{ox, oy + 1.0}, {ox, oy}}
    };
    planar::Arrangement shifted = planar::build(square);
    check_dcel(shifted);
    const planar::QueryResult center = shifted.locate({ox + 0.5, oy + 0.5});
    check(center.location == planar::Location::inside, "translated square inside");
    check_close(shifted.faces()[center.face].area, 1.0, 1e-12,
                "translated square area");
}

void nearly_parallel_concurrency_tests() {
    std::vector<planar::Line> lines;
    for (int i = -5; i <= 5; ++i) {
        const double slope = static_cast<double>(i) * 1e-10;
        lines.push_back({{0.0, 0.0}, {1.0, slope}});
    }
    planar::Arrangement arrangement = planar::build({}, lines);
    check_dcel(arrangement);
    check(arrangement.vertex_count() == 27, "near-parallel concurrency vertices");
    check(arrangement.edge_count() == 48, "near-parallel concurrency edges");
    check(arrangement.face_count() == 23, "near-parallel concurrency faces");
    check(arrangement.locate({0.0, 0.0}).location == planar::Location::vertex,
          "near-parallel common vertex");
}

void far_line_intersection_test() {
    const std::vector<planar::Line> lines = {
        {{0.0, 0.0}, {1.0, 0.0}},
        {{0.0, 1.0}, {1.0, 1.00000001}}
    };
    planar::Arrangement arrangement = planar::build({}, lines);
    check_dcel(arrangement);
    check(
        arrangement.euler_characteristic()
            == static_cast<double>(arrangement.connected_components() + 1U),
        "far intersection Euler");
    bool found = false;
    for (const planar::Vertex& vertex : arrangement.vertices()) {
        if (std::fabs(vertex.x + 100000000.0) < 1.0
            && std::fabs(vertex.y) < 1e-6) {
            found = true;
        }
    }
    check(found, "far line intersection is included");
}

void line_triangle_area_test() {
    const std::vector<planar::Line> lines = {
        {{-1.0, 0.0}, {1.0, 0.0}},
        {{0.0, -1.0}, {0.0, 1.0}},
        {{1.0, 0.0}, {0.0, 1.0}}
    };
    planar::Arrangement arrangement = planar::build({}, lines);
    check_dcel(arrangement);
    double bounded_area = 0.0;
    std::size_t bounded_faces = 0;
    for (const planar::Face& face : arrangement.faces()) {
        if (face.bounded) {
            ++bounded_faces;
            bounded_area += face.area;
        }
    }
    check(bounded_faces == 1, "line triangle bounded face");
    check_close(bounded_area, 0.5, 1e-12, "line triangle area");
    check(arrangement.locate({0.2, 0.2}).location == planar::Location::inside,
          "line triangle interior");
}

void t_junction_tests() {
    const std::vector<planar::Segment> t_junction = {
        {{0.0, 0.0}, {2.0, 0.0}},
        {{1.0, 0.0}, {1.0, 1.0}}
    };
    planar::Arrangement arrangement = planar::build(t_junction);
    check_dcel(arrangement);
    check(arrangement.vertex_count() == 4, "T-junction vertices");
    check(arrangement.edge_count() == 3, "T-junction edges");
    check(arrangement.face_count() == 1, "T-junction faces");
    check(arrangement.locate({1.0, 0.0}).location == planar::Location::vertex,
          "T-junction center is vertex");
}

void grid_and_area_tests() {
    std::vector<planar::Segment> grid;
    for (int x = 0; x <= 2; ++x) {
        grid.push_back({{static_cast<double>(x), 0.0},
                        {static_cast<double>(x), 2.0}});
    }
    for (int y = 0; y <= 2; ++y) {
        grid.push_back({{0.0, static_cast<double>(y)},
                        {2.0, static_cast<double>(y)}});
    }
    planar::Arrangement arrangement = planar::build(grid);
    check_dcel(arrangement);
    check(arrangement.vertex_count() == 9, "grid vertices");
    check(arrangement.edge_count() == 12, "grid edges");
    check(arrangement.face_count() == 5, "grid faces");
    double area = 0.0;
    for (const planar::Face& face : arrangement.faces()) {
        if (face.bounded) {
            check(face.area > 0.999999999999 && face.area < 1.000000000001,
                  "grid cell area");
            area += face.area;
        }
    }
    check_close(area, 4.0, 1e-12, "grid total area");
    check(arrangement.locate({0.5, 0.5}).location == planar::Location::inside,
          "grid cell point");

    const std::vector<planar::Segment> triangle = {
        {{0.0, 0.0}, {3.0, 0.0}},
        {{3.0, 0.0}, {0.0, 4.0}},
        {{0.0, 4.0}, {0.0, 0.0}}
    };
    planar::Arrangement triangle_arrangement = planar::build(triangle);
    check_close(triangle_arrangement.faces()[triangle_arrangement.locate(
        {1.0, 1.0}).face].area, 6.0, 1e-12, "triangle area");
}

void bridge_edge_tests() {
    const std::vector<planar::Segment> with_bridge = {
        {{0.0, 0.0}, {1.0, 0.0}},
        {{1.0, 0.0}, {1.0, 1.0}},
        {{1.0, 1.0}, {0.0, 1.0}},
        {{0.0, 1.0}, {0.0, 0.0}},
        {{0.0, 0.0}, {-1.0, -1.0}}
    };
    planar::Arrangement arrangement = planar::build(with_bridge);
    check_dcel(arrangement);
    check(arrangement.vertex_count() == 5, "bridge vertices");
    check(arrangement.edge_count() == 5, "bridge edges");
    check(arrangement.face_count() == 2, "bridge faces");
    check(
        arrangement.euler_characteristic()
            == static_cast<double>(arrangement.connected_components() + 1U),
        "bridge Euler");
    check(arrangement.locate({0.5, 0.5}).location == planar::Location::inside,
          "bridge square interior");
    const planar::QueryResult bridge_mid =
        arrangement.locate({-0.5, -0.5});
    if (bridge_mid.location != planar::Location::edge) {
        std::cerr << "bridge mid loc="
                  << planar::to_string(bridge_mid.location)
                  << " face=" << bridge_mid.face
                  << " edge=" << bridge_mid.edge << '\n';
    }
    check(bridge_mid.location == planar::Location::edge,
          "bridge segment edge");
    check(arrangement.locate({-0.5, -0.4}).location == planar::Location::unbounded,
          "bridge outside");
}

void nested_and_disconnected_tests() {
    const std::vector<planar::Segment> nested = {
        {{0.0, 0.0}, {10.0, 0.0}},
        {{10.0, 0.0}, {10.0, 10.0}},
        {{10.0, 10.0}, {0.0, 10.0}},
        {{0.0, 10.0}, {0.0, 0.0}},
        {{2.0, 2.0}, {8.0, 2.0}},
        {{8.0, 2.0}, {8.0, 8.0}},
        {{8.0, 8.0}, {2.0, 8.0}},
        {{2.0, 8.0}, {2.0, 2.0}}
    };
    planar::Arrangement arrangement = planar::build(nested);
    check_dcel(arrangement);
    check(arrangement.connected_components() == 2, "nested components");
    check(arrangement.face_count() == 3, "nested faces");
    double area = 0.0;
    for (const planar::Face& face : arrangement.faces()) {
        if (face.bounded) {
            area += face.area;
        }
    }
    check_close(area, 100.0, 1e-12, "nested total bounded area");
    check(arrangement.locate({1.0, 1.0}).location == planar::Location::inside,
          "annulus is inside");
    check(arrangement.locate({5.0, 5.0}).location == planar::Location::inside,
          "inner square is inside");
    const std::size_t annulus_face =
        arrangement.locate({1.0, 1.0}).face;
    const std::size_t inner_face =
        arrangement.locate({5.0, 5.0}).face;
    check(annulus_face != inner_face, "nested faces distinct");
    check_close(arrangement.faces()[annulus_face].area, 64.0, 1e-12,
                "annulus area");
    check_close(arrangement.faces()[inner_face].area, 36.0, 1e-12,
                "inner area");
    check(arrangement.faces()[annulus_face].inner_rings.size() == 1,
          "annulus has one hole");
}

void randomized_topology_tests() {
    std::mt19937 random(0x12345678U);
    std::uniform_int_distribution<int> coordinate(-8, 8);
    for (int trial = 0; trial < 120; ++trial) {
        std::vector<planar::Segment> segments;
        const int count = 8 + trial % 30;
        for (int i = 0; i < count; ++i) {
            planar::Point2 a{
                static_cast<double>(coordinate(random)),
                static_cast<double>(coordinate(random))};
            planar::Point2 b = a;
            while (b == a) {
                b = {
                    static_cast<double>(coordinate(random)),
                    static_cast<double>(coordinate(random))};
            }
            segments.push_back({a, b});
        }
        planar::Arrangement arrangement = planar::build(segments);
        check_dcel(arrangement);
        check(
            arrangement.euler_characteristic()
                == static_cast<double>(arrangement.connected_components() + 1U),
            "random Euler characteristic");
        for (const planar::HalfEdge& edge : arrangement.half_edges()) {
            const planar::Vertex& a = arrangement.vertices()[edge.origin];
            const planar::Vertex& b = arrangement.vertices()[edge.target];
            const planar::QueryResult midpoint = arrangement.locate(
                {(a.x + b.x) * 0.5, (a.y + b.y) * 0.5});
            if (midpoint.location != planar::Location::edge) {
                std::cerr << "trial=" << trial << " edge=" << edge.id
                          << " a=(" << a.x << ',' << a.y
                          << ") b=(" << b.x << ',' << b.y
                          << ") got=" << planar::to_string(midpoint.location)
                          << " face=" << midpoint.face << '\n';
                const double qx = (a.x + b.x) * 0.5;
                const double qy = (a.y + b.y) * 0.5;
                for (const planar::HalfEdge& candidate : arrangement.half_edges()) {
                    const planar::Vertex& u = arrangement.vertices()[candidate.origin];
                    const planar::Vertex& v = arrangement.vertices()[candidate.target];
                    const double vx = v.x - u.x;
                    const double vy = v.y - u.y;
                    const double wx = qx - u.x;
                    const double wy = qy - u.y;
                    const double l2 = vx * vx + vy * vy;
                    double t = l2 > 0.0 ? (wx * vx + wy * vy) / l2 : 0.0;
                    t = std::clamp(t, 0.0, 1.0);
                    const double d = std::hypot(qx - (u.x + t * vx),
                                                qy - (u.y + t * vy));
                    if (d < 1e-12) {
                        std::cerr << "  near h=" << candidate.id
                                  << " u=(" << u.x << ',' << u.y
                                  << ") v=(" << v.x << ',' << v.y
                                  << ") t=" << t << " d=" << d << '\n';
                    }
                }
                check(false, "random edge midpoint");
            }
        }
    }
}

void error_tests() {
    bool threw = false;
    try {
        (void)planar::build(std::vector<planar::Segment>{});
    } catch (...) {
        threw = true;
    }
    check(!threw, "empty input is valid");

    threw = false;
    try {
        (void)planar::build(std::vector<planar::Segment>{{{0.0, 0.0}, {0.0, 0.0}}});
    } catch (const planar::GeometryError& error) {
        threw = error.code() == planar::ErrorCode::degenerate_segment;
    }
    check(threw, "zero-length segment rejected");

    threw = false;
    try {
        (void)planar::build(std::vector<planar::Segment>{
            {{0.0, 0.0}, {std::numeric_limits<double>::quiet_NaN(), 1.0}}});
    } catch (const planar::GeometryError& error) {
        threw = error.code() == planar::ErrorCode::non_finite_coordinate;
    }
    check(threw, "NaN rejected");
}

} // namespace

int main() {
    square_tests();
    overlap_tests();
    concurrent_lines_tests();
    near_parallel_and_translation_tests();
    nearly_parallel_concurrency_tests();
    far_line_intersection_test();
    line_triangle_area_test();
    t_junction_tests();
    grid_and_area_tests();
    bridge_edge_tests();
    nested_and_disconnected_tests();
    randomized_topology_tests();
    error_tests();
    std::cout << "all planar tests passed\n";
    return 0;
}
