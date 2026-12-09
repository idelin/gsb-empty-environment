#include "nufft/type3.hpp"
#include <cmath>
#include <iostream>
#include <random>
#include <vector>
using namespace nufft;
using cd = Complex;
int main() {
  std::mt19937_64 rng(99);
  std::uniform_real_distribution<double> source_dist(-1.0, 1.0);
  std::uniform_real_distribution<double> sign_dist(-1.0, 1.0);
  const int P = 64, L = 24;
  std::vector<double> source(P), target(L);
  std::vector<cd> values(P);
  for (double& x : source) x = source_dist(rng);
  for (int l = 0; l < L; ++l) {
    double magnitude = std::pow(10.0, -3.0 + 8.0 * static_cast<double>(l) / (L - 1));
    target[l] = (sign_dist(rng) < 0 ? -1.0 : 1.0) * magnitude;
  }
  for (cd& c : values) c = cd(source_dist(rng), source_dist(rng));
  Type3Config config;
  config.dim = 1;
  config.max_sources = P + 4;
  config.max_targets = L + 4;
  config.max_intermediate_modes = {300000, 1, 1};
  Type3Plan plan(config);
  for (int sign : {-1, +1}) {
    std::vector<cd> actual(L);
    Status status = plan.type3(source, values, target, actual, static_cast<Sign>(sign));
    std::vector<cd> reference(L);
    for (int l = 0; l < L; ++l) {
      long double re = 0, im = 0;
      for (int j = 0; j < P; ++j) {
        long double phase = (long double)sign * (long double)source[j] * (long double)target[l];
        long double co = cosl(phase), si = sinl(phase);
        long double vr = values[j].real(), vi = values[j].imag();
        re += vr * co - vi * si;
        im += vr * si + vi * co;
      }
      reference[l] = cd((double)re, (double)im);
    }
    double num = 0, den = 0, max_abs = 0;
    for (int l = 0; l < L; ++l) {
      num += norm(actual[l] - reference[l]);
      den += norm(reference[l]);
      max_abs = std::max(max_abs, std::abs(actual[l] - reference[l]));
    }
    std::cout << "wide sign=" << sign << " status=" << (int)status
              << " rel=" << std::scientific << std::sqrt(num / den)
              << " max_abs=" << max_abs << " qgrid?\n";
    if (status != Status::Ok || std::sqrt(num / den) >= 1e-12) return 1;
  }
  return 0;
}
