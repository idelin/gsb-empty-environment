#include "bench_common.hpp"

#include <algorithm>
#include <limits>
#include <string>

using namespace emst_bench;

int main(int argc, char** argv) {
  std::size_t n = 300000;
  std::string mode = "random";
  int runs = 1;
  std::uint32_t leaf_size = 16;
  bool validate = false;

  for (int i = 1; i < argc; ++i) {
    std::string argument = argv[i];
    auto next_value = [&](const char* name) -> std::string {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "missing value for %s\n", name);
        std::exit(2);
      }
      return argv[++i];
    };
    if (argument == "--n") {
      n = static_cast<std::size_t>(std::stoull(next_value("--n")));
    } else if (argument == "--mode") {
      mode = next_value("--mode");
    } else if (argument == "--runs") {
      runs = std::stoi(next_value("--runs"));
    } else if (argument == "--leaf-size") {
      leaf_size = static_cast<std::uint32_t>(
          std::stoul(next_value("--leaf-size")));
    } else if (argument == "--validate") {
      validate = true;
    } else if (argument == "--help" || argument == "-h") {
      std::printf("usage: emst_bench [--n N] [--mode random|planar|cluster|"
                  "filament|duplicate|all-duplicate|scale|offset] "
                  "[--runs R] "
                  "[--leaf-size K] [--validate]\n");
      return 0;
    } else {
      std::fprintf(stderr, "unknown argument: %s\n", argument.c_str());
      return 2;
    }
  }

  const std::vector<emst::Point3> points = generate_points(n, mode);
  emst::Options options;
  options.leaf_size = leaf_size;

  double best_seconds = std::numeric_limits<double>::infinity();
  emst::Result result;
  for (int run = 0; run < runs; ++run) {
    const double start = now_seconds();
    result = emst::compute_emst(points, options);
    const double elapsed = now_seconds() - start;
    best_seconds = std::min(best_seconds, elapsed);
  }

  if (validate && !validate_tree(result, n)) {
    std::fprintf(stderr, "tree validation failed\n");
    return 1;
  }

  std::printf(
      "BENCH mode=%s n=%zu unique=%llu rounds=%llu queries=%llu "
      "eval=%llu edges=%zu total=%.17g best_seconds=%.6f peak_rss_bytes=%lld "
      "node_visits=%llu same_skips=%llu leaf_size=%u\n",
      mode.c_str(), n,
      static_cast<unsigned long long>(result.stats.unique_points),
      static_cast<unsigned long long>(result.stats.boruvka_rounds),
      static_cast<unsigned long long>(result.stats.nearest_external_queries),
      static_cast<unsigned long long>(result.stats.leaf_distance_evaluations),
      result.edges.size(), result.total_weight, best_seconds,
      peak_rss_bytes(),
      static_cast<unsigned long long>(result.stats.kd_node_visits),
      static_cast<unsigned long long>(result.stats.same_component_skips),
      leaf_size);
  return 0;
}
