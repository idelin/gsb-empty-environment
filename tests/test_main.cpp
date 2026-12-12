#include "roofskel/straight_skeleton.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string& text) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", text.c_str());
    ++failures;
  }
}

void check_near(double a, double b, double tol, const std::string& text) {
  const double scale = std::max({1.0, std::fabs(a), std::fabs(b)});
  if (std::fabs(a - b) > tol * scale) {
    std::fprintf(stderr, "FAIL: %s: %.17g vs %.17g\n", text.c_str(), a, b);
    ++failures;
  }
}

roofskel::Point p(double x, double y) { return {x, y}; }

roofskel::Polygon rectangle(double w, double h) {
  return {{{0, 0}, {w, 0}, {w, h}, {0, h}}, {}};
}

void test_triangle() {
  roofskel::Polygon poly{{{0, 0}, {4, 0}, {0, 3}}, {}};
  auto r = roofskel::build(poly, {0.0, 0.25, 1.0});
  check(r.ok(), "triangle build");
  if (!r.ok()) {
    std::fprintf(stderr, "%s\n", r.status.message.c_str());
    return;
  }
  check_near(r.skeleton.collapse_time, 1.0, 1e-12, "triangle collapse");
  check(r.skeleton.nodes.size() == 4, "triangle node count");
  check(r.skeleton.edges.size() == 3, "triangle edge count");
  check_near(r.skeleton.offsets[1].area, 6.0 * (1.0 - 0.25) * (1.0 - 0.25),
             1e-12,
             "triangle offset area");
  check(r.skeleton.offsets[2].rings.empty(), "triangle degenerate final offset");
}

void test_rectangle() {
  auto r = roofskel::build(rectangle(4, 2), {0.25, 1.0, 1.25});
  check(r.ok(), "rectangle build");
  if (!r.ok()) {
    std::fprintf(stderr, "%s\n", r.status.message.c_str());
    return;
  }
  check_near(r.skeleton.collapse_time, 1.0, 1e-12, "rectangle collapse");
  check_near(r.skeleton.offsets[0].area, 3.5 * 1.5, 1e-12,
             "rectangle offset area");
  check(r.skeleton.offsets[1].rings.empty(), "rectangle final offset");
  check(r.skeleton.offsets[2].rings.empty(), "rectangle beyond offset");
  check(r.skeleton.nodes.size() == 6, "rectangle node count");
  check(r.skeleton.edges.size() == 5, "rectangle edge count");
}

void test_square_frame() {
  roofskel::Polygon poly;
  poly.outer = {{-5, -5}, {5, -5}, {5, 5}, {-5, 5}};
  poly.holes.push_back({{-1, -1}, {-1, 1}, {1, 1}, {1, -1}});
  roofskel::Options options;
  options.validate_output = true;
  auto r = roofskel::build(poly, {0.0, 0.5, 1.0, 1.5, 2.0, 2.5},
                           options);
  check(r.ok(), "square frame build");
  if (!r.ok()) {
    std::fprintf(stderr, "%s\n", r.status.message.c_str());
    return;
  }
  check_near(r.skeleton.collapse_time, 2.0, 1e-12, "frame collapse");
  check_near(r.skeleton.offsets[0].area, 96.0, 1e-12, "frame area 0");
  check_near(r.skeleton.offsets[1].area, 72.0, 1e-12, "frame area .5");
  check_near(r.skeleton.offsets[2].area, 48.0, 1e-12, "frame area 1");
  check_near(r.skeleton.offsets[3].area, 24.0, 1e-12, "frame area 1.5");
  check(r.skeleton.offsets[4].rings.empty(), "frame final offset");
  std::printf("frame: nodes=%zu edges=%zu\n", r.skeleton.nodes.size(),
              r.skeleton.edges.size());
}

void test_l_shape() {
  roofskel::Polygon poly;
  poly.outer = {{0, 0}, {4, 0}, {4, 2}, {2, 2}, {2, 4}, {0, 4}};
  roofskel::Options options;
  options.validate_output = true;
  auto r = roofskel::build(poly, {0.25, 1.0}, options);
  check(r.ok(), "L build");
  if (!r.ok()) {
    std::fprintf(stderr, "%s\n", r.status.message.c_str());
    return;
  }
  check_near(r.skeleton.offsets[0].area, 8.25, 1e-12, "L area .25");
  check(r.skeleton.collapse_time > 0.0, "L collapse");
  std::printf("L: nodes=%zu edges=%zu collapse=%.17g\n",
              r.skeleton.nodes.size(), r.skeleton.edges.size(),
              r.skeleton.collapse_time);
}

void test_u_shape_split() {
  roofskel::Polygon poly;
  poly.outer = {{0, 0}, {10, 0}, {10, 10}, {7, 10},
                {7, 4}, {3, 4}, {3, 10}, {0, 10}};
  roofskel::Options options;
  options.validate_output = true;
  auto r = roofskel::build(poly, {0.5, 1.0, 1.5, 2.0}, options);
  check(r.ok(), "U build");
  if (!r.ok()) {
    std::fprintf(stderr, "%s\n", r.status.message.c_str());
    return;
  }
  check_near(r.skeleton.offsets[0].area, 51.0, 1e-12, "U area .5");
  check_near(r.skeleton.offsets[1].area, 28.0, 1e-12, "U area 1");
  check_near(r.skeleton.offsets[2].area, 7.0, 1e-12, "U area 1.5");
  check(r.skeleton.offsets[3].rings.empty(), "U final offset");
  check_near(r.skeleton.collapse_time, 2.0, 1e-12, "U collapse");
}

void test_narrow_gap() {
  roofskel::Polygon poly;
  poly.outer = {{0, 0}, {20, 0}, {20, 10}, {0, 10}};
  poly.holes.push_back({{2, 3}, {4, 3}, {4, 7}, {2, 7}});
  poly.holes.push_back(
      {{4.000000001, 4}, {6, 4}, {6, 6}, {4.000000001, 6}});
  roofskel::Options options;
  options.validate_output = true;
  auto r = roofskel::build(poly, {0.0000000001, 0.4, 0.6, 2.1, 3.0},
                           options);
  check(r.ok(), "narrow gap build");
  if (!r.ok()) {
    std::fprintf(stderr, "%s\n", r.status.message.c_str());
    return;
  }
  check(r.skeleton.offsets[0].rings.size() == 3, "narrow gap pre-merge rings");
  check(r.skeleton.offsets[1].rings.size() == 2, "narrow gap merged rings");
  check(r.skeleton.offsets[2].rings.size() == 2, "narrow gap later rings");
  check(r.skeleton.collapse_time > 3.0, "narrow gap survives offsets");
}

void test_nested_rings() {
  roofskel::Polygon poly;
  poly.outer = {{0, 0}, {10, 0}, {10, 10}, {0, 10}};
  poly.holes.push_back({{2, 2}, {8, 2}, {8, 8}, {2, 8}});
  poly.holes.push_back({{4, 4}, {6, 4}, {6, 6}, {4, 6}});
  roofskel::Options options;
  options.validate_output = true;
  auto r = roofskel::build(poly, {0.25, 0.5}, options);
  check(r.ok(), "nested rings build");
  if (!r.ok()) {
    std::fprintf(stderr, "%s\n", r.status.message.c_str());
    return;
  }
  check_near(r.skeleton.offsets[0].area, 50.25, 1e-12,
             "nested offset area");
  check(r.skeleton.offsets[0].rings.size() == 3, "nested ring count");
}

void test_random_star() {
  std::mt19937_64 rng(1234567);
  std::uniform_real_distribution<double> radius(5.0, 8.0);
  for (int trial = 0; trial < 12; ++trial) {
    const int n = 24 + trial * 3;
    roofskel::Polygon poly;
    for (int i = 0; i < n; ++i) {
      const double a = 2.0 * 3.14159265358979323846 * i / n;
      const double r = radius(rng);
      poly.outer.push_back({r * std::cos(a), r * std::sin(a)});
    }
    roofskel::Options options;
    options.validate_output = true;
    auto r = roofskel::build(
        poly, {0.0, 0.2, 0.5, 0.77, 0.8, 0.82, 0.9}, options);
    if (!r.ok()) {
      std::fprintf(stderr, "random star trial %d: %s\n", trial,
                   r.status.message.c_str());
      for (const auto& p : poly.outer) {
        std::fprintf(stderr, "  %.17g %.17g\n", p.x, p.y);
      }
      ++failures;
      continue;
    }
    double previous = r.skeleton.offsets.front().area;
    for (const auto& off : r.skeleton.offsets) {
      check(off.area <= previous + 1e-10, "random star monotone area");
      previous = off.area;
    }
  }
}

void test_errors() {
  {
    roofskel::Polygon poly{{{0, 0}, {1, 1}, {0, 1}, {1, 0}}, {}};
    auto r = roofskel::build(poly, {});
    check(!r.ok() && r.status.code == roofskel::ErrorCode::self_intersection,
          "bow-tie rejected");
  }
  {
    auto r = roofskel::build(rectangle(1, 1), {-0.1});
    check(!r.ok() && r.status.code == roofskel::ErrorCode::negative_offset,
          "negative offset rejected");
  }
  {
    roofskel::Polygon poly{{{0, 0}, {0, 0}, {1, 0}, {0, 1}}, {}};
    auto r = roofskel::build(poly, {});
    check(r.ok(), "repeated first vertex normalized");
  }
  {
    roofskel::Polygon poly{{{0, 0}, {2, 0}, {2, 2}, {0, 2}}, {}};
    poly.holes.push_back({{3, 0}, {4, 0}, {4, 1}, {3, 1}});
    auto r = roofskel::build(poly, {});
    check(!r.ok(), "hole outside rejected");
  }
}

void test_collinear() {
  roofskel::Polygon poly{{{0, 0}, {1, 0}, {2, 0}, {2, 2}, {0, 2}}, {}};
  auto r = roofskel::build(poly, {0.5});
  check(r.ok(), "collinear vertex accepted");
  if (r.ok()) {
    check_near(r.skeleton.offsets[0].area, 1.0, 1e-12,
               "collinear rectangle area");
  }
}

}  // namespace

int main() {
  test_triangle();
  test_rectangle();
  test_square_frame();
  test_l_shape();
  test_u_shape_split();
  test_narrow_gap();
  test_nested_rings();
  test_random_star();
  test_errors();
  test_collinear();
  if (failures == 0) {
    std::puts("all tests passed");
    return EXIT_SUCCESS;
  }
  std::fprintf(stderr, "%d test(s) failed\n", failures);
  return EXIT_FAILURE;
}
