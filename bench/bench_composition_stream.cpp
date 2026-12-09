#include "gsb/composition_stream.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <sys/resource.h>
#include <vector>

namespace {

double wallMilliseconds() {
  return std::chrono::duration<double, std::milli>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

double cpuMilliseconds() {
  rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage) != 0) {
    return -1.0;
  }
  return static_cast<double>(usage.ru_utime.tv_sec) * 1000.0 +
         static_cast<double>(usage.ru_utime.tv_usec) / 1000.0;
}

std::uint64_t mix(std::uint64_t value) {
  value += 0x9e3779b97f4a7c15ULL;
  value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
  value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
  return value ^ (value >> 31);
}

std::vector<double> makeData(std::size_t rows, std::size_t dimension) {
  std::vector<double> data(rows * dimension);
  std::uint64_t state = 0x123456789abcdef0ULL;
  const double inverseTwo53 = 1.0 / 9007199254740992.0;
  for (std::size_t k = 0; k < data.size(); ++k) {
    state = mix(state + static_cast<std::uint64_t>(k));
    const double unit =
        static_cast<double>(state >> 11) * inverseTwo53;
    data[k] = std::pow(10.0, -12.0 * unit);
  }
  return data;
}

}  // namespace

int main(int argc, char** argv) {
  std::size_t rows = 2'000'000;
  std::size_t dimension = 64;
  for (int i = 1; i < argc; ++i) {
    std::string argument = argv[i];
    if (argument == "--rows" && i + 1 < argc) {
      rows = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
    } else if (argument == "--dim" && i + 1 < argc) {
      dimension = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
    } else if (argument == "--quick") {
      rows = 200'000;
      dimension = 64;
    }
  }

  if (dimension > gsb::composition::kMaxDimensions || dimension == 0) {
    std::fprintf(stderr, "dimension must be in [1, 128]\n");
    return EXIT_FAILURE;
  }

  std::printf("generating rows=%zu dim=%zu data_mib=%.1f\n", rows, dimension,
              static_cast<double>(rows * dimension * sizeof(double)) /
                  (1024.0 * 1024.0));
  std::vector<double> data = makeData(rows, dimension);

  gsb::composition::CompositionStream stream(dimension);
  const double cpuStart = cpuMilliseconds();
  const double wallStart = wallMilliseconds();
  const gsb::composition::Status status =
      stream.addBatch(data.data(), rows);
  const double wallEnd = wallMilliseconds();
  const double cpuEnd = cpuMilliseconds();
  if (status != gsb::composition::Status::Ok) {
    std::fprintf(stderr, "addBatch failed: %s\n",
                gsb::composition::statusMessage(status));
    return EXIT_FAILURE;
  }

  const double finalizeStart = wallMilliseconds();
  const std::vector<double> center = stream.center();
  const std::vector<double> covariance = stream.covariance(1);
  const std::vector<double> distance = stream.componentDistanceMatrix(1);
  const double finalizeEnd = wallMilliseconds();

  double checksum = center[0] + covariance[0] + distance[0] +
                    covariance[dimension * dimension - 1] +
                    distance[dimension * dimension - 1];
  if (!std::isfinite(checksum)) {
    std::fprintf(stderr, "non-finite benchmark result\n");
    return EXIT_FAILURE;
  }

  const double addWallMs = wallEnd - wallStart;
  const double addCpuMs = cpuEnd - cpuStart;
  const double throughputMillionRowsPerSecond =
      static_cast<double>(rows) / 1000.0 / (addWallMs / 1000.0);
  std::printf("BENCH rows=%zu dim=%zu add_wall_ms=%.3f add_cpu_ms=%.3f "
              "finalize_wall_ms=%.3f state_bytes=%zu "
              "wall_mrows_s=%.3f cpu_mrows_s=%.3f check=%.17g\n",
              rows, dimension, addWallMs, addCpuMs, finalizeEnd - finalizeStart,
              stream.memoryBytes(), throughputMillionRowsPerSecond,
              static_cast<double>(rows) / 1000.0 / (addCpuMs / 1000.0),
              checksum);
  return EXIT_SUCCESS;
}
