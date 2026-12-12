#include "roofskel/straight_skeleton.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#if defined(__APPLE__) || defined(__unix__)
#include <sys/resource.h>
#endif

int main(int argc, char** argv) {
  const int n = argc > 1 ? std::atoi(argv[1]) : 2000;
  const int k = argc > 2 ? std::atoi(argv[2]) : 64;
  const double wobble = argc > 3 ? std::atof(argv[3]) : 4.0;
  if (n < 3 || k < 0) {
    return EXIT_FAILURE;
  }
  roofskel::Polygon poly;
  poly.outer.reserve(static_cast<std::size_t>(n));
  for (int i = 0; i < n; ++i) {
    const double a = 2.0 * 3.14159265358979323846 * i / n;
    const double r = 100.0 + wobble * std::sin(7.0 * a);
    poly.outer.push_back({r * std::cos(a), r * std::sin(a)});
  }
  std::vector<double> offsets(static_cast<std::size_t>(k));
  for (int i = 0; i < k; ++i) {
    offsets[static_cast<std::size_t>(i)] =
        4.0 * static_cast<double>(i) / std::max(1, k);
  }
  const auto t0 = std::chrono::steady_clock::now();
  auto result = roofskel::build(poly, offsets);
  const auto t1 = std::chrono::steady_clock::now();
  if (!result.ok()) {
    std::fprintf(stderr, "%s\n", result.status.message.c_str());
    return EXIT_FAILURE;
  }
  const double sec =
      std::chrono::duration<double>(t1 - t0).count();
  long peak_kb = 0;
#if defined(__APPLE__) || defined(__unix__)
  struct rusage usage {};
  if (getrusage(RUSAGE_SELF, &usage) == 0) {
    peak_kb = usage.ru_maxrss / 1024;
  }
#endif
  std::printf(
      "n=%d offsets=%d nodes=%zu edges=%zu time=%.6f s peak=%.1f MiB\n", n,
      k, result.skeleton.nodes.size(), result.skeleton.edges.size(), sec,
      static_cast<double>(peak_kb) / 1024.0);
  return EXIT_SUCCESS;
}
