#include "gsb/path_planner.hpp"

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "CHECK FAILED: " << message << '\n';
        ++g_failures;
    }
}

bool near_length(double actual, double expected, double relative_tolerance = 1e-10) {
    const double scale = std::max(1.0, std::abs(expected));
    return std::abs(actual - expected) <= relative_tolerance * scale;
}

gsb::Domain square_domain() {
    gsb::Domain domain;
    domain.outer.vertices = {{0, 0}, {100, 0}, {100, 100}, {0, 100}};
    gsb::Polygon hole;
    hole.vertices = {{40, 40}, {60, 40}, {60, 60}, {40, 60}};
    domain.holes.push_back(hole);
    return domain;
}

void test_square_hole() {
    gsb::PathPlanner planner(square_domain());
    check(planner.ready(), "square planner ready: " + planner.error());

    gsb::PathResult horizontal = planner.solve({10, 50}, {90, 50});
    check(horizontal.ok(), "horizontal query status");
    check(horizontal.points.size() == 4, "horizontal has four polyline points");
    check(near_length(horizontal.length, 2.0 * std::hypot(30.0, 10.0) + 20.0, 1e-12),
          "horizontal length: " + std::to_string(horizontal.length));
    check(horizontal.points.front().x == 10.0 && horizontal.points.back().x == 90.0,
          "horizontal endpoints");

    gsb::PathResult diagonal = planner.solve({10, 10}, {90, 90});
    check(diagonal.ok(), "diagonal query status");
    check(near_length(diagonal.length, 2.0 * std::hypot(30.0, 50.0), 1e-12),
          "diagonal length: " + std::to_string(diagonal.length));

    gsb::PathResult boundary_start = planner.solve({0, 50}, {100, 50});
    check(boundary_start.ok(), "boundary start status");
    check(near_length(boundary_start.length, 2.0 * std::hypot(40.0, 10.0) + 20.0, 1e-12),
          "boundary-start length: " + std::to_string(boundary_start.length));

    gsb::PathResult corner_start = planner.solve({40, 40}, {90, 90});
    check(corner_start.ok(), "hole corner start status");
    check(near_length(corner_start.length, 20.0 + std::hypot(50.0, 30.0), 1e-12),
          "corner start length: " + std::to_string(corner_start.length));

    gsb::PathResult outside = planner.solve({-1, 50}, {90, 50});
    check(outside.status == gsb::PathStatus::kOutsideDomain, "outside start status");
    gsb::PathResult inside_hole = planner.solve({10, 10}, {50, 50});
    check(inside_hole.status == gsb::PathStatus::kOutsideDomain, "inside hole status");

    gsb::PathResult same = planner.solve({50, 50}, {50, 50});
    check(same.ok() && same.length == 0.0 && same.points.size() == 1, "same point");
}

void test_collinear_chain() {
    gsb::Domain domain = square_domain();
    domain.holes[0].vertices = {
        {40, 40}, {60, 40}, {60, 60}, {50, 60}, {40, 60}};
    gsb::PathPlanner planner(domain);
    check(planner.ready(), "collinear planner ready: " + planner.error());
    gsb::PathResult result = planner.solve({10, 50}, {90, 50});
    check(result.ok(), "collinear query status");
    check(near_length(result.length, 2.0 * std::hypot(30.0, 10.0) + 20.0, 1e-12),
          "collinear chain length: " + std::to_string(result.length));
}

void test_large_coordinate_span() {
    const double scale = 1'000'000.0;
    gsb::Domain domain;
    domain.outer.vertices = {
        {0, 0}, {100 * scale, 0}, {100 * scale, 100 * scale}, {0, 100 * scale}};
    gsb::Polygon hole;
    hole.vertices = {
        {40 * scale, 40 * scale}, {60 * scale, 40 * scale},
        {60 * scale, 60 * scale}, {40 * scale, 60 * scale}};
    domain.holes.push_back(hole);

    gsb::PathPlanner planner(domain);
    check(planner.ready(), "large-span planner ready: " + planner.error());
    gsb::PathResult result = planner.solve(
        {10 * scale, 50 * scale}, {90 * scale, 50 * scale});
    check(result.ok(), "large-span query status");
    const double expected = (2.0 * std::hypot(30.0, 10.0) + 20.0) * scale;
    check(near_length(result.length, expected, 1e-12),
          "large-span length " + std::to_string(result.length) + " expected " +
              std::to_string(expected));
}

void test_single_point_tangent_hole() {
    gsb::Domain domain;
    domain.outer.vertices = {{0, 0}, {100, 0}, {100, 100}, {0, 100}};
    gsb::Polygon tangent_hole;
    tangent_hole.vertices = {{50, 0}, {65, 25}, {35, 25}};
    domain.holes.push_back(tangent_hole);

    gsb::PathPlanner planner(domain);
    check(planner.ready(), "tangent planner ready: " + planner.error());

    gsb::PathResult horizontal = planner.solve({10, 10}, {90, 10});
    check(horizontal.ok(), "tangent horizontal status");
    check(horizontal.length > 80.0 && horizontal.length < 110.0,
          "tangent horizontal length plausible: " + std::to_string(horizontal.length));

    gsb::PathResult from_contact = planner.solve({50, 0}, {50, 100});
    check(from_contact.ok(), "query from tangent contact status");
    check(from_contact.length > 100.0 && from_contact.length < 120.0,
          "contact route length plausible: " + std::to_string(from_contact.length));
    check(gsb::point_in_closed_domain(domain, {50, 0}), "tangent contact is legal");
}

void test_batch_and_options() {
    gsb::PathPlanner planner(square_domain());
    std::vector<gsb::Query> queries = {
        {{10, 50}, {90, 50}},
        {{10, 10}, {90, 90}},
        {{200, 200}, {1, 1}}};
    std::vector<gsb::PathResult> results = planner.solve_batch(queries);
    check(results.size() == 3, "batch result count");
    check(results[0].ok() && results[1].ok(), "batch valid results");
    check(results[2].status == gsb::PathStatus::kOutsideDomain, "batch invalid status");

    gsb::PlannerOptions mesh_only;
    mesh_only.exact_vertex_limit = 0;
    gsb::PathPlanner mesh_planner(square_domain(), mesh_only);
    check(mesh_planner.ready(), "mesh-only planner ready");
    gsb::PathResult mesh_result = mesh_planner.solve({10, 50}, {90, 50});
    check(mesh_result.ok(), "mesh-only query status");
    check(near_length(mesh_result.length, 2.0 * std::hypot(30.0, 10.0) + 20.0, 1e-9),
          "mesh-only length: " + std::to_string(mesh_result.length));
}

}  // namespace

int main() {
    test_square_hole();
    test_collinear_chain();
    test_large_coordinate_span();
    test_single_point_tangent_hole();
    test_batch_and_options();
    if (g_failures == 0) {
        std::cout << "all core tests passed\n";
        return 0;
    }
    std::cerr << g_failures << " core test failure(s)\n";
    return 1;
}
