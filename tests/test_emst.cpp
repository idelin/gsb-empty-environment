#include "emst/emst.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <random>
#include <string>
#include <vector>

namespace {

using emst::Edge;
using emst::Point3;
using emst::Result;

#define CHECK(condition)                                                         \
  do {                                                                            \
    if (!(condition)) {                                                           \
      std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__,   \
                    #condition);                                                  \
      return 1;                                                                  \
    }                                                                             \
  } while (0)

class Dsu {
 public:
  explicit Dsu(std::uint32_t n) : parent_(n), size_(n, 1) {
    std::iota(parent_.begin(), parent_.end(), std::uint32_t{0});
  }
  std::uint32_t find(std::uint32_t x) {
    while (parent_[x] != x) {
      parent_[x] = parent_[parent_[x]];
      x = parent_[x];
    }
    return x;
  }
  bool unite(std::uint32_t a, std::uint32_t b) {
    a = find(a);
    b = find(b);
    if (a == b) return false;
    if (size_[a] < size_[b]) std::swap(a, b);
    parent_[b] = a;
    size_[a] += size_[b];
    return true;
  }

 private:
  std::vector<std::uint32_t> parent_;
  std::vector<std::uint32_t> size_;
};

struct ReferenceEdge {
  long double weight;
  std::uint32_t u;
  std::uint32_t v;
};

Result reference_emst(const std::vector<Point3>& points) {
  const std::uint32_t n = static_cast<std::uint32_t>(points.size());
  std::vector<ReferenceEdge> edges;
  edges.reserve(static_cast<std::size_t>(n) * (n - 1) / 2);

  for (std::uint32_t i = 0; i < n; ++i) {
    for (std::uint32_t j = i + 1; j < n; ++j) {
      const long double dx =
          static_cast<long double>(points[i].x) - points[j].x;
      const long double dy =
          static_cast<long double>(points[i].y) - points[j].y;
      const long double dz =
          static_cast<long double>(points[i].z) - points[j].z;
      const long double magnitude =
          std::max(std::fabs(dx),
                   std::max(std::fabs(dy), std::fabs(dz)));
      long double distance = 0.0L;
      if (magnitude != 0.0L) {
        const long double rx = dx / magnitude;
        const long double ry = dy / magnitude;
        const long double rz = dz / magnitude;
        distance = magnitude * std::sqrtl(rx * rx + ry * ry + rz * rz);
      }
      edges.push_back({distance, i, j});
    }
  }

  std::sort(edges.begin(), edges.end(),
            [](const ReferenceEdge& lhs, const ReferenceEdge& rhs) {
              if (lhs.weight != rhs.weight) return lhs.weight < rhs.weight;
              if (lhs.u != rhs.u) return lhs.u < rhs.u;
              return lhs.v < rhs.v;
            });

  Dsu dsu(n);
  Result result;
  long double total = 0.0L;
  for (const ReferenceEdge& edge : edges) {
    if (dsu.unite(edge.u, edge.v)) {
      result.edges.push_back(
          {edge.u, edge.v, static_cast<double>(edge.weight)});
      total += edge.weight;
      if (result.edges.size() == n - 1) break;
    }
  }
  result.total_weight = static_cast<double>(total);
  return result;
}

bool check_tree(const Result& result, std::size_t n) {
  if (result.edges.size() != n - 1) return false;
  Dsu dsu(static_cast<std::uint32_t>(n));
  for (const Edge& edge : result.edges) {
    if (edge.u >= n || edge.v >= n || edge.u == edge.v) return false;
    if (!std::isfinite(edge.weight) || edge.weight < 0.0) return false;
    if (!dsu.unite(edge.u, edge.v)) return false;
  }
  return true;
}

double relative_difference(double actual, long double expected) {
  if (expected == 0.0L) {
    return static_cast<double>(std::abs(static_cast<long double>(actual)));
  }
  return static_cast<double>(
      std::abs(static_cast<long double>(actual) - expected) / expected);
}

int test_random_matches_reference() {
  std::mt19937_64 rng(0x123456789abcdefULL);
  for (int seed = 1; seed <= 8; ++seed) {
    std::uniform_real_distribution<double> distribution(-10.0, 10.0);
    const std::uint32_t n = 1 + seed * 11;
    std::vector<Point3> points(n);
    for (Point3& point : points) {
      point = {distribution(rng), distribution(rng), distribution(rng)};
    }

    const Result expected = reference_emst(points);
    for (std::uint32_t leaf_size : {1u, 2u, 8u, 16u, 32u, 64u}) {
      emst::Options options;
      options.leaf_size = leaf_size;
      const Result actual = emst::compute_emst(points, options);
      CHECK(check_tree(actual, n));
      const double error =
          relative_difference(actual.total_weight,
                              static_cast<long double>(expected.total_weight));
      std::printf("random seed=%d n=%u leaf=%u total=%.17g relerr=%.3e\n",
                  seed, n, leaf_size, actual.total_weight, error);
      CHECK(error < 1e-12);
    }
  }
  return 0;
}

int test_duplicates_and_coincident_points() {
  std::vector<Point3> points;
  std::mt19937_64 rng(987654321ULL);
  std::uniform_real_distribution<double> distribution(-3.0, 3.0);

  std::vector<Point3> unique;
  for (int i = 0; i < 12; ++i) {
    unique.push_back({distribution(rng), distribution(rng), distribution(rng)});
  }
  for (std::uint32_t i = 0; i < 120; ++i) {
    points.push_back(unique[i % unique.size()]);
  }
  for (int i = 0; i < 25; ++i) {
    points.push_back({distribution(rng), distribution(rng), distribution(rng)});
  }

  const Result expected = reference_emst(points);
  const Result actual = emst::compute_emst(points);
  CHECK(check_tree(actual, points.size()));
  const double error = relative_difference(
      actual.total_weight, static_cast<long double>(expected.total_weight));
  std::printf("duplicates n=%zu unique=%llu relerr=%.3e total=%.17g\n",
              points.size(),
              static_cast<unsigned long long>(actual.stats.unique_points),
              error, actual.total_weight);
  CHECK(actual.stats.unique_points == 37);
  CHECK(error < 1e-12);

  std::vector<Point3> identical(1000, Point3{4.0, -2.5, 7.25});
  const Result zero = emst::compute_emst(identical);
  CHECK(check_tree(zero, identical.size()));
  CHECK(zero.total_weight == 0.0);
  for (const Edge& edge : zero.edges) CHECK(edge.weight == 0.0);
  return 0;
}

int test_planar_and_collinear() {
  std::mt19937_64 rng(424242ULL);
  std::uniform_real_distribution<double> distribution(-100.0, 100.0);

  std::vector<Point3> planar(300);
  for (Point3& point : planar) {
    point = {distribution(rng), distribution(rng), 0.0};
  }
  const Result planar_expected = reference_emst(planar);
  const Result planar_actual = emst::compute_emst(planar);
  CHECK(check_tree(planar_actual, planar.size()));
  CHECK(relative_difference(
            planar_actual.total_weight,
            static_cast<long double>(planar_expected.total_weight)) <
        1e-12);

  std::vector<Point3> line(101);
  for (std::uint32_t i = 0; i < line.size(); ++i) {
    line[i] = {static_cast<double>(i) * 0.5, 0.0, 0.0};
  }
  const Result line_actual = emst::compute_emst(line);
  CHECK(check_tree(line_actual, line.size()));
  CHECK(std::abs(line_actual.total_weight - 50.0) < 1e-12);
  return 0;
}

int test_extreme_scales() {
  std::mt19937_64 rng(0xabcdef1234567890ULL);
  std::uniform_real_distribution<double> distribution(-1.0, 1.0);
  std::vector<Point3> base(80);
  for (Point3& point : base) {
    point = {distribution(rng), distribution(rng), distribution(rng)};
  }

  const double scales[] = {1e-12, 1e-100, 1e-300, 1e-320,
                          1e12, 1e100};
  for (double scale : scales) {
    std::vector<Point3> scaled(base.size());
    for (std::size_t i = 0; i < base.size(); ++i) {
      scaled[i] = {base[i].x * scale, base[i].y * scale, base[i].z * scale};
    }
    const Result expected = reference_emst(scaled);
    const Result actual = emst::compute_emst(scaled);
    CHECK(check_tree(actual, scaled.size()));
    const double error = relative_difference(
        actual.total_weight,
        static_cast<long double>(expected.total_weight));
    std::printf("scale=%.0e total=%.3Le ref=%.3Le relerr=%.3e\n", scale,
                static_cast<long double>(actual.total_weight),
                static_cast<long double>(expected.total_weight), error);
    CHECK(error < 1e-10);
  }

  std::vector<Point3> offset(80);
  for (Point3& point : offset) {
    point = {1.0e9 + distribution(rng), -1.0e9 + distribution(rng),
             1.0e6 * distribution(rng)};
  }
  const Result expected = reference_emst(offset);
  const Result actual = emst::compute_emst(offset);
  CHECK(check_tree(actual, offset.size()));
  CHECK(relative_difference(
            actual.total_weight,
            static_cast<long double>(expected.total_weight)) <
        1e-10);
  return 0;
}

int test_tiny_and_single_point() {
  const std::vector<Point3> one{{1.0, 2.0, 3.0}};
  const Result one_result = emst::compute_emst(one);
  CHECK(one_result.edges.empty());
  CHECK(one_result.total_weight == 0.0);

  const std::vector<Point3> two{{0.0, 0.0, 0.0}, {3.0, 4.0, 0.0}};
  const Result two_result = emst::compute_emst(two);
  CHECK(check_tree(two_result, 2));
  CHECK(std::abs(two_result.total_weight - 5.0) < 1e-15);
  return 0;
}

int test_medium_reference_and_api_overloads() {
  std::mt19937_64 rng(0x5151515151515151ULL);
  std::uniform_real_distribution<double> distribution(-50.0, 50.0);
  const std::uint32_t n = 500;
  std::vector<Point3> points(n);
  std::vector<double> xyz(static_cast<std::size_t>(n) * 3);
  for (std::uint32_t i = 0; i < n; ++i) {
    points[i] = {distribution(rng), distribution(rng), distribution(rng)};
    xyz[3 * i] = points[i].x;
    xyz[3 * i + 1] = points[i].y;
    xyz[3 * i + 2] = points[i].z;
  }

  const Result expected = reference_emst(points);
  emst::Options options;
  options.leaf_size = 7;
  const Result from_points = emst::compute_emst(points, options);
  CHECK(check_tree(from_points, n));
  CHECK(relative_difference(
            from_points.total_weight,
            static_cast<long double>(expected.total_weight)) < 1e-12);

  const Result from_xyz = emst::compute_emst(xyz.data(), n, options);
  CHECK(check_tree(from_xyz, n));
  CHECK(from_xyz.total_weight == from_points.total_weight);

  const Result from_vector_xyz = emst::compute_emst(xyz, options);
  CHECK(check_tree(from_vector_xyz, n));
  CHECK(from_vector_xyz.total_weight == from_points.total_weight);
  return 0;
}

}  // namespace

int main() {
  if (test_tiny_and_single_point() != 0) return 1;
  if (test_random_matches_reference() != 0) return 1;
  if (test_duplicates_and_coincident_points() != 0) return 1;
  if (test_planar_and_collinear() != 0) return 1;
  if (test_extreme_scales() != 0) return 1;
  if (test_medium_reference_and_api_overloads() != 0) return 1;
  std::printf("all emst tests passed\n");
  return 0;
}
