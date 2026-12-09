#include "nufft/nufft.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <numeric>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace nufft;
using cd = Complex;

volatile double sink_volatile = 0.0;

namespace {

double seconds_now() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct Report {
  std::string name;
  double minimum_ms = 0.0;
  double median_ms = 0.0;
  double mean_ms = 0.0;
  std::size_t operations = 0;
  double checksum = 0.0;
};

Report measure(const std::string& name, int repetitions, std::size_t operations,
               const std::function<void()>& operation) {
  for (int warmup = 0; warmup < 2; ++warmup) operation();
  std::vector<double> samples;
  samples.reserve(repetitions);
  double checksum = 0.0;
  for (int repetition = 0; repetition < repetitions; ++repetition) {
    const double start = seconds_now();
    operation();
    samples.push_back((seconds_now() - start) * 1000.0);
    checksum += samples.back();
  }
  std::vector<double> sorted = samples;
  std::sort(sorted.begin(), sorted.end());
  double sum = std::accumulate(samples.begin(), samples.end(), 0.0);
  Report report;
  report.name = name;
  report.minimum_ms = sorted.front();
  report.median_ms = sorted[sorted.size() / 2];
  report.mean_ms = sum / static_cast<double>(samples.size());
  report.operations = operations;
  report.checksum = checksum;
  std::cout << "BENCH " << name << " min_ms=" << report.minimum_ms
            << " median_ms=" << report.median_ms << " mean_ms=" << report.mean_ms
            << " updates=" << operations << "\n";
  std::cout.flush();
  return report;
}

std::vector<double> make_coordinates(int dim, std::size_t count, uint64_t seed, int distribution) {
  std::mt19937_64 rng(seed);
  std::uniform_real_distribution<double> uniform(0.0, kTwoPi);
  std::normal_distribution<double> normal(0.0, 0.012);
  std::vector<double> coordinates(count * static_cast<std::size_t>(dim));
  for (std::size_t point = 0; point < count; ++point) {
    const double t = static_cast<double>(point) / static_cast<double>(std::max<std::size_t>(2, count - 1));
    const double radius = 0.08 + 0.84 * std::sqrt(t);
    const double angle = kTwoPi * (7.0 * t + 0.35 * std::sin(11.0 * t));
    for (int d = 0; d < dim; ++d) {
      double value;
      if (distribution == 1 && point % 5 != 0) {
        double spiral_coordinate;
        if (dim == 1) {
          spiral_coordinate = 0.5 + 0.42 * std::sin(angle + d) * radius;
        } else if (dim == 2) {
          spiral_coordinate = 0.5 + 0.42 * radius * (d == 0 ? std::cos(angle) : std::sin(angle));
        } else {
          spiral_coordinate = d == 2 ? 0.5 + 0.38 * (t - 0.5)
                                     : 0.5 + 0.40 * radius * (d == 0 ? std::cos(angle) : std::sin(angle));
        }
        value = kTwoPi * std::clamp(spiral_coordinate + normal(rng) * 0.01, 0.0, 1.0);
      } else if (distribution == 2) {
        value = (point % 2 == 0 ? 0.0 : kTwoPi) + uniform(rng) * 2.0e-4;
        value = fold_periodic(value);
      } else {
        value = uniform(rng);
      }
      coordinates[point * dim + d] = value;
    }
  }
  return coordinates;
}

std::vector<cd> make_complex(std::size_t count, uint64_t seed) {
  std::mt19937_64 rng(seed);
  std::uniform_real_distribution<double> distribution(-1.0, 1.0);
  std::vector<cd> values(count);
  for (cd& value : values) value = cd(distribution(rng), distribution(rng));
  return values;
}

void bench_type12(int dim, const std::array<int, 3>& modes, std::size_t points,
                  int distribution, int repetitions) {
  PlanConfig config;
  config.dim = dim;
  config.modes = modes;
  config.max_points = points;
  config.tolerance = 1.0e-13;
  config.centered_modes = true;
  if (const char* width = std::getenv("NUFFT_BENCH_CORE_M"))
    config.halfwidth = std::atoi(width);
  NufftPlan plan(config);
  const std::size_t mode_count = plan.mode_count();
  const auto coordinates = make_coordinates(dim, points, 0x9e3779b97f4a7c15ULL + distribution, distribution);
  const auto values = make_complex(points, 101 + distribution);
  const auto spectrum = make_complex(mode_count, 202 + distribution);
  std::vector<cd> output(mode_count);
  std::vector<cd> evaluated(points);

  const std::size_t stencil_updates = points * static_cast<std::size_t>(std::pow(2 * plan.kernel_halfwidth() + 1, dim));
  auto type1 = measure("type1_d" + std::to_string(dim) + "_dist" + std::to_string(distribution) +
                            "_p" + std::to_string(points) + "_k" + std::to_string(mode_count),
                        repetitions, stencil_updates, [&] {
    Status status = plan.type1(coordinates, values, output, Sign::Negative);
    if (status != Status::Ok) throw std::runtime_error("type1 benchmark failed");
    sink_volatile += output[0].real() + output[mode_count - 1].imag();
  });
  auto type2 = measure("type2_d" + std::to_string(dim) + "_dist" + std::to_string(distribution) +
                            "_p" + std::to_string(points) + "_k" + std::to_string(mode_count),
                        repetitions, stencil_updates, [&] {
    Status status = plan.type2(coordinates, spectrum, evaluated, Sign::Positive);
    if (status != Status::Ok) throw std::runtime_error("type2 benchmark failed");
    sink_volatile += evaluated[0].real() + evaluated[points - 1].imag();
  });
  std::cout << "SUMMARY type12 dim=" << dim << " dist=" << distribution << " grid="
            << plan.grid_shape()[0] << 'x' << plan.grid_shape()[1] << 'x' << plan.grid_shape()[2]
            << " m=" << plan.kernel_halfwidth() << " type1_median_ms=" << type1.median_ms
            << " type2_median_ms=" << type2.median_ms << "\n";
}

void bench_type3(int dim, std::size_t source_count, std::size_t target_count, int wide,
                 int repetitions) {
  Type3Config config;
  config.dim = dim;
  config.max_sources = source_count;
  config.max_targets = target_count;
  config.tolerance = 1.0e-13;
  if (const char* width = std::getenv("NUFFT_BENCH_T3_W"))
    config.interpolation_halfwidth = std::atoi(width);
  if (const char* guard = std::getenv("NUFFT_BENCH_T3_GUARD"))
    config.nyquist_guard = std::atof(guard);
  if (const char* beta = std::getenv("NUFFT_BENCH_T3_BETA_RATIO"))
    config.interpolation_beta_ratio = std::atof(beta);
  if (dim == 1) config.max_intermediate_modes = {wide ? 2'000'000 : 20'000, 1, 1};
  if (dim == 2) config.max_intermediate_modes = {2048, 2048, 1};
  if (dim == 3) config.max_intermediate_modes = {128, 128, 128};
  Type3Plan plan(config);

  std::mt19937_64 rng(777 + dim + wide);
  std::uniform_real_distribution<double> source_distribution(-1.0, 1.0);
  std::vector<double> sources(source_count * dim);
  std::vector<double> targets(target_count * dim);
  for (double& value : sources) value = source_distribution(rng);
  std::uniform_real_distribution<double> target_distribution(-1.0, 1.0);
  std::uniform_real_distribution<double> magnitude_distribution(1.0e-3, 1.0e6);
  for (std::size_t point = 0; point < target_count; ++point) {
    for (int d = 0; d < dim; ++d) {
      double value = target_distribution(rng);
      if (wide) value = (value < 0.0 ? -1.0 : 1.0) * magnitude_distribution(rng);
      else value *= dim == 1 ? 100.0 : dim == 2 ? 20.0 : 8.0;
      targets[point * dim + d] = value;
    }
  }
  const auto values = make_complex(source_count, 888);
  std::vector<cd> output(target_count);
  const std::size_t interpolation_updates =
      target_count * static_cast<std::size_t>(std::pow(2 * plan.interpolation_halfwidth() + 1, dim));
  auto result = measure("type3_d" + std::to_string(dim) + "_wide" + std::to_string(wide) +
                            "_s" + std::to_string(source_count) + "_t" + std::to_string(target_count),
                        repetitions, interpolation_updates, [&] {
    Status status = plan.type3(sources, values, targets, output, Sign::Negative);
    if (status != Status::Ok) throw std::runtime_error("type3 benchmark failed: " +
                                                       std::string(status_name(status)));
    sink_volatile += output[0].real() + output[target_count - 1].imag();
  });
  std::cout << "SUMMARY type3 dim=" << dim << " wide=" << wide << " m="
            << plan.interpolation_halfwidth() << " median_ms=" << result.median_ms << "\n";
}

}  // namespace

int main(int argc, char** argv) {
  const std::string mode = argc > 1 ? argv[1] : "full";
  const int repetitions = argc > 2 ? std::atoi(argv[2]) : (mode == "quick" ? 3 : 7);
  std::cout << "NUFFT C++20 benchmark; hardware_concurrency=" << std::thread::hardware_concurrency()
            << " repetitions=" << repetitions << "\n";
  if (mode == "quick") {
    bench_type12(1, {100'000, 1, 1}, 100'000, 0, repetitions);
    bench_type12(2, {128, 128, 1}, 100'000, 1, repetitions);
    bench_type3(1, 25'000, 25'000, 0, repetitions);
  } else if (mode == "type12") {
    bench_type12(1, {1'000'000, 1, 1}, 1'000'000, 0, repetitions);
    bench_type12(2, {1000, 1000, 1}, 1'000'000, 0, repetitions);
    bench_type12(2, {1000, 1000, 1}, 1'000'000, 1, repetitions);
    bench_type12(3, {100, 100, 100}, 1'000'000, 0, repetitions);
  } else if (mode == "type3") {
    bench_type3(1, 250'000, 250'000, 0, repetitions);
    bench_type3(2, 250'000, 250'000, 0, repetitions);
    bench_type3(3, 250'000, 250'000, 0, repetitions);
    bench_type3(1, 250'000, 250'000, 1, repetitions);
  } else if (mode == "accept") {
    bench_type12(2, {1000, 1000, 1}, 1'000'000, 0, repetitions);
    bench_type12(3, {100, 100, 100}, 1'000'000, 0, repetitions);
    bench_type3(1, 250'000, 250'000, 0, repetitions);
    bench_type3(2, 250'000, 250'000, 0, repetitions);
  } else if (mode == "d2") {
    bench_type12(2, {1000, 1000, 1}, 1'000'000, 0, repetitions);
  } else if (mode == "d3") {
    bench_type12(3, {100, 100, 100}, 1'000'000, 0, repetitions);
  } else if (mode == "t3d1") {
    bench_type3(1, 250'000, 250'000, 0, repetitions);
  } else if (mode == "t3d2") {
    bench_type3(2, 250'000, 250'000, 0, repetitions);
  } else {
    bench_type12(1, {1'000'000, 1, 1}, 1'000'000, 0, repetitions);
    bench_type12(2, {1000, 1000, 1}, 1'000'000, 0, repetitions);
    bench_type12(2, {1000, 1000, 1}, 1'000'000, 1, repetitions);
    bench_type12(3, {100, 100, 100}, 1'000'000, 0, repetitions);
    bench_type3(1, 250'000, 250'000, 0, repetitions);
    bench_type3(2, 250'000, 250'000, 0, repetitions);
    bench_type3(3, 250'000, 250'000, 0, repetitions);
  }
  std::cout << "sink=" << sink_volatile << "\n";
  return 0;
}
