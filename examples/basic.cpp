#include "gsb/tensor_stats/tensor_stats.hpp"

#include <iomanip>
#include <iostream>
#include <vector>

using namespace gsb::tensor_stats;

int main() {
  constexpr std::size_t n = 3;
  const std::vector<double> first = {
      2.0, 0.20, 0.05,
      0.20, 1.5, 0.10,
      0.05, 0.10, 1.0};
  const std::vector<double> second = {
      1.5, -0.10, 0.00,
      -0.10, 2.0, 0.20,
      0.00, 0.20, 1.25};
  const std::vector<double> third = {
      1.25, 0.10, 0.15,
      0.10, 1.0, -0.05,
      0.15, -0.05, 1.75};

  LogEuclideanStream stream(n);
  if (stream.add(first, 1.0) != Status::Ok ||
      stream.add(second, 2.0) != Status::Ok ||
      stream.add(third, 3.0) != Status::Ok) {
    std::cerr << "Failed to add tensors\n";
    return 1;
  }

  StatisticsResult statistics;
  if (stream.compute(statistics) != Status::Ok) {
    std::cerr << "Failed to compute statistics\n";
    return 1;
  }

  std::cout << std::fixed << std::setprecision(6);
  std::cout << "Weighted Log-Euclidean mean:\n";
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t j = 0; j < n; ++j) {
      std::cout << std::setw(12) << statistics.mean[i * n + j];
    }
    std::cout << '\n';
  }
  std::cout << "Total geodesic dispersion (normalized): "
            << static_cast<double>(statistics.dispersion) << '\n';
  std::cout << "Unnormalized dispersion sum: "
            << static_cast<double>(statistics.dispersion_sum) << '\n';
  std::cout << "State bytes: " << stream.resident_bytes() << '\n';
  return 0;
}
