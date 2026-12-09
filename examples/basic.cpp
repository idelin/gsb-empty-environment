#include "nufft/nufft.hpp"

#include <cmath>
#include <iostream>
#include <random>
#include <vector>

using namespace nufft;
using Complex = std::complex<double>;

int main() {
  PlanConfig config;
  config.dim = 2;
  config.modes = {64, 64, 1};
  config.max_points = 4096;
  config.tolerance = 1.0e-13;
  NufftPlan plan(config);

  constexpr std::size_t points = 4096;
  std::vector<double> coordinates(points * 2);
  std::vector<Complex> strengths(points);
  std::mt19937_64 rng(42);
  std::uniform_real_distribution<double> coordinate_distribution(0.0, kTwoPi);
  std::uniform_real_distribution<double> strength_distribution(-1.0, 1.0);
  for (std::size_t j = 0; j < points; ++j) {
    coordinates[2 * j] = coordinate_distribution(rng);
    coordinates[2 * j + 1] = coordinate_distribution(rng);
    strengths[j] = Complex(strength_distribution(rng), strength_distribution(rng));
  }

  std::vector<Complex> spectrum(plan.mode_count());
  Status status = plan.type1(coordinates, strengths, spectrum, Sign::Negative);
  if (status != Status::Ok) return 1;

  std::vector<Complex> reconstructed(points);
  status = plan.type2(coordinates, spectrum, reconstructed, Sign::Positive);
  if (status != Status::Ok) return 2;

  Type3Config type3_config;
  type3_config.dim = 2;
  type3_config.max_sources = points;
  type3_config.max_targets = points;
  Type3Plan type3(type3_config);
  std::vector<double> targets(points * 2);
  for (double& value : targets) value = strength_distribution(rng) * 20.0;
  std::vector<Complex> type3_output(points);
  status = type3.type3(coordinates, strengths, targets, type3_output, Sign::Negative);
  if (status != Status::Ok) return 3;

  double norm = 0.0;
  for (Complex value : reconstructed) norm += std::norm(value);
  std::cout << "NUFFT example completed: modes=" << plan.mode_count()
            << " type2_norm=" << std::sqrt(norm)
            << " type3_first=" << type3_output[0] << "\n";
  return 0;
}
