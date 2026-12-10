#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace emst {

struct Point3 {
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
};

struct Edge {
  std::uint32_t u = 0;
  std::uint32_t v = 0;
  double weight = 0.0;
};

struct Options {
  // Maximum number of compressed points stored in one kd-tree leaf.
  std::uint32_t leaf_size = 16;

  // Canonicalize endpoints and sort returned edges by (u, v).
  bool sort_edges = true;
};

struct Stats {
  std::uint64_t input_points = 0;
  std::uint64_t unique_points = 0;
  std::uint64_t duplicate_edges = 0;
  std::uint64_t boruvka_rounds = 0;
  std::uint64_t nearest_external_queries = 0;
  std::uint64_t leaf_distance_evaluations = 0;
  std::uint64_t kd_node_visits = 0;
  std::uint64_t same_component_skips = 0;
  double normalization_scale = 1.0;
};

struct Result {
  std::vector<Edge> edges;
  double total_weight = 0.0;
  Stats stats;
};

// Build the exact Euclidean minimum spanning tree of n finite 3D points.
// The returned edge vector contains exactly n - 1 edges for n > 1.
Result compute_emst(const Point3* points, std::size_t count,
                    const Options& options = {});

Result compute_emst(std::span<const Point3> points,
                    const Options& options = {});

// xyz must contain count * 3 doubles in x, y, z order.
Result compute_emst(const double* xyz, std::size_t count,
                    const Options& options = {});

Result compute_emst(const std::vector<Point3>& points,
                    const Options& options = {});

Result compute_emst(const std::vector<double>& xyz,
                    const Options& options = {});

}  // namespace emst
