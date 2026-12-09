#include "nufft/nufft.hpp"

#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace nufft;
using cd = Complex;

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const std::string& message) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::cerr << "FAIL: " << message << "\n";
  }
}

double relative_error(const std::vector<cd>& actual, const std::vector<cd>& reference) {
  double numerator = 0.0;
  double denominator = 0.0;
  for (std::size_t i = 0; i < actual.size(); ++i) {
    numerator += std::norm(actual[i] - reference[i]);
    denominator += std::norm(reference[i]);
  }
  return std::sqrt(numerator) / std::sqrt(std::max(denominator, 1.0e-300));
}

std::vector<cd> direct_type1(const std::vector<double>& coordinates, const std::vector<cd>& values,
                             int dim, const std::array<int, 3>& modes,
                             const std::array<int, 3>& first, int sign, bool fold_coordinates) {
  std::size_t modes_count = 1;
  for (int d = 0; d < dim; ++d) modes_count *= static_cast<std::size_t>(modes[d]);
  std::vector<cd> result(modes_count);
  std::array<int, 3> index{};
  for (std::size_t linear = 0; linear < modes_count; ++linear) {
    std::size_t temp = linear;
    for (int d = dim - 1; d >= 0; --d) {
      index[d] = static_cast<int>(temp % static_cast<std::size_t>(modes[d]));
      temp /= static_cast<std::size_t>(modes[d]);
    }
    long double real = 0.0L;
    long double imaginary = 0.0L;
    for (std::size_t j = 0; j < values.size(); ++j) {
      long double phase = 0.0L;
      for (int d = 0; d < dim; ++d) {
        double x = coordinates[j * dim + d];
        if (fold_coordinates) x = fold_periodic(x);
        phase += static_cast<long double>(sign) *
                 static_cast<long double>(first[d] + index[d]) * static_cast<long double>(x);
      }
      const long double cosine = cosl(phase);
      const long double sine = sinl(phase);
      const long double vr = values[j].real();
      const long double vi = values[j].imag();
      real += vr * cosine - vi * sine;
      imaginary += vr * sine + vi * cosine;
    }
    result[linear] = cd(static_cast<double>(real), static_cast<double>(imaginary));
  }
  return result;
}

std::vector<cd> direct_type2(const std::vector<double>& coordinates,
                             const std::vector<cd>& spectrum, int dim,
                             const std::array<int, 3>& modes,
                             const std::array<int, 3>& first, int sign, bool fold_coordinates) {
  std::vector<cd> result(coordinates.size() / static_cast<std::size_t>(dim));
  std::array<int, 3> index{};
  for (std::size_t j = 0; j < result.size(); ++j) {
    long double real = 0.0L;
    long double imaginary = 0.0L;
    std::size_t linear = 0;
    for (int i0 = 0; i0 < modes[0]; ++i0) {
      for (int i1 = 0; i1 < (dim > 1 ? modes[1] : 1); ++i1) {
        for (int i2 = 0; i2 < (dim > 2 ? modes[2] : 1); ++i2) {
          index[0] = i0; index[1] = i1; index[2] = i2;
          long double phase = 0.0L;
          for (int d = 0; d < dim; ++d) {
            double x = coordinates[j * dim + d];
            if (fold_coordinates) x = fold_periodic(x);
            phase += static_cast<long double>(sign) *
                     static_cast<long double>(first[d] + index[d]) * static_cast<long double>(x);
          }
          const long double cosine = cosl(phase);
          const long double sine = sinl(phase);
          const long double sr = spectrum[linear].real();
          const long double si = spectrum[linear].imag();
          real += sr * cosine - si * sine;
          imaginary += sr * sine + si * cosine;
          ++linear;
        }
      }
    }
    result[j] = cd(static_cast<double>(real), static_cast<double>(imaginary));
  }
  return result;
}

std::vector<cd> direct_type3(const std::vector<double>& sources, const std::vector<cd>& values,
                             const std::vector<double>& targets, int dim, int sign) {
  const std::size_t target_count = targets.size() / dim;
  std::vector<cd> result(target_count);
  for (std::size_t l = 0; l < target_count; ++l) {
    long double real = 0.0L;
    long double imaginary = 0.0L;
    for (std::size_t j = 0; j < values.size(); ++j) {
      long double phase = 0.0L;
      for (int d = 0; d < dim; ++d)
        phase += static_cast<long double>(sign) *
                 static_cast<long double>(sources[j * dim + d]) *
                 static_cast<long double>(targets[l * dim + d]);
      const long double cosine = cosl(phase);
      const long double sine = sinl(phase);
      const long double vr = values[j].real();
      const long double vi = values[j].imag();
      real += vr * cosine - vi * sine;
      imaginary += vr * sine + vi * cosine;
    }
    result[l] = cd(static_cast<double>(real), static_cast<double>(imaginary));
  }
  return result;
}

std::vector<double> make_coordinates(int dim, std::size_t count, uint64_t seed, int distribution) {
  std::mt19937_64 rng(seed);
  std::uniform_real_distribution<double> uniform(0.0, kTwoPi);
  std::normal_distribution<double> normal(0.0, 0.025);
  std::vector<double> coordinates(count * dim);
  std::array<double, 4> centers{0.15 * kTwoPi, 0.38 * kTwoPi, 0.67 * kTwoPi, 0.91 * kTwoPi};
  for (std::size_t j = 0; j < count; ++j) {
    for (int d = 0; d < dim; ++d) {
      double value;
      if (distribution == 1 && (j % 3 != 0)) {
        value = centers[(j + d) % centers.size()] + normal(rng) +
                0.004 * std::sin(static_cast<double>(j));
        value = std::fmod(value, kTwoPi);
        if (value < 0) value += kTwoPi;
      } else if (distribution == 2) {
        const double edge = (j % 2 == 0) ? 0.0 : kTwoPi;
        value = edge + (uniform(rng) - kPi) * 2.0e-5;
        value = fold_periodic(value);
      } else {
        value = uniform(rng);
      }
      coordinates[j * dim + d] = value;
    }
  }
  if (count > 2) {
    coordinates[0] = 0.0;
    coordinates[dim] = kTwoPi - 1.0e-12;
    coordinates[2 * dim] = -1.0e-13;
  }
  return coordinates;
}

std::vector<cd> make_values(std::size_t count, uint64_t seed) {
  std::mt19937_64 rng(seed);
  std::uniform_real_distribution<double> uniform(-1.0, 1.0);
  std::vector<cd> values(count);
  for (std::size_t i = 0; i < count; ++i) values[i] = cd(uniform(rng), uniform(rng));
  if (count > 0) values[0] = cd(0.0, 0.0);
  return values;
}

void test_type12_dimension(int dim, const std::array<int, 3>& modes, std::size_t points,
                           uint64_t seed) {
  PlanConfig config;
  config.dim = dim;
  config.modes = modes;
  config.max_points = points + 16;
  config.tolerance = 1.0e-13;
  config.centered_modes = true;
  if (const char* override_width = std::getenv("NUFFT_TEST_CORE_M"))
    config.halfwidth = std::atoi(override_width);
  NufftPlan plan(config);
  const std::size_t modes_count = plan.mode_count();
  const std::array<int, 3> first{-modes[0] / 2, -modes[1] / 2, -modes[2] / 2};

  for (int distribution = 0; distribution < 3; ++distribution) {
    auto coordinates = make_coordinates(dim, points, seed + distribution * 1009, distribution);
    auto values = make_values(points, seed + 77);

    std::vector<cd> actual_minus(modes_count);
    Status status = plan.type1(coordinates, values, actual_minus, Sign::Negative);
    check(status == Status::Ok, "type1 negative status");
    auto reference_minus = direct_type1(coordinates, values, dim, modes, first, -1, false);
    const double error_minus = relative_error(actual_minus, reference_minus);
    std::cout << "type1 d=" << dim << " dist=" << distribution << " err-=" << std::scientific
              << error_minus << " m=" << plan.kernel_halfwidth() << "\n";
    check(error_minus < 1.0e-12, "type1 negative error below 1e-12");

    std::vector<cd> actual_plus(modes_count);
    status = plan.type1(coordinates, values, actual_plus, Sign::Positive);
    check(status == Status::Ok, "type1 positive status");
    auto reference_plus = direct_type1(coordinates, values, dim, modes, first, +1, false);
    const double error_plus = relative_error(actual_plus, reference_plus);
    std::cout << "type1 d=" << dim << " dist=" << distribution << " err+=" << error_plus << "\n";
    check(error_plus < 1.0e-12, "type1 positive error below 1e-12");

    auto spectrum = make_values(modes_count, seed + 991);
    std::vector<cd> output_plus(points);
    status = plan.type2(coordinates, spectrum, output_plus, Sign::Positive);
    check(status == Status::Ok, "type2 positive status");
    auto reference_type2_plus = direct_type2(coordinates, spectrum, dim, modes, first, +1, false);
    const double error_type2_plus = relative_error(output_plus, reference_type2_plus);
    std::cout << "type2 d=" << dim << " dist=" << distribution << " err+=" << error_type2_plus << "\n";
    check(error_type2_plus < 1.0e-12, "type2 positive error below 1e-12");

    std::vector<cd> output_minus(points);
    status = plan.type2(coordinates, spectrum, output_minus, Sign::Negative);
    check(status == Status::Ok, "type2 negative status");
    auto reference_type2_minus = direct_type2(coordinates, spectrum, dim, modes, first, -1, false);
    const double error_type2_minus = relative_error(output_minus, reference_type2_minus);
    std::cout << "type2 d=" << dim << " dist=" << distribution << " err-=" << error_type2_minus << "\n";
    check(error_type2_minus < 1.0e-12, "type2 negative error below 1e-12");

    auto adjoint_values = make_values(points, seed + 1234);
    auto adjoint_spectrum = make_values(modes_count, seed + 4321);
    std::vector<cd> adjoint_y(modes_count);
    std::vector<cd> adjoint_z(points);
    check(plan.type1(coordinates, adjoint_values, adjoint_y, Sign::Negative) == Status::Ok,
          "adjoint type1");
    check(plan.type2(coordinates, adjoint_spectrum, adjoint_z, Sign::Positive) == Status::Ok,
          "adjoint type2");
    cd left{0, 0};
    cd right{0, 0};
    double norm_y = 0.0;
    double norm_spectrum = 0.0;
    double norm_c = 0.0;
    double norm_z = 0.0;
    for (std::size_t i = 0; i < modes_count; ++i) {
      left += std::conj(adjoint_y[i]) * adjoint_spectrum[i];
      norm_y += std::norm(adjoint_y[i]);
      norm_spectrum += std::norm(adjoint_spectrum[i]);
    }
    for (std::size_t j = 0; j < points; ++j) {
      right += std::conj(adjoint_values[j]) * adjoint_z[j];
      norm_c += std::norm(adjoint_values[j]);
      norm_z += std::norm(adjoint_z[j]);
    }
    const double adjoint_error = std::abs(left - right) /
                                 (std::sqrt(norm_y * norm_spectrum) + std::sqrt(norm_c * norm_z));
    std::cout << "adjoint d=" << dim << " dist=" << distribution << " err=" << adjoint_error
              << " left=" << left << " right=" << right << "\n";
    check(adjoint_error < 1.0e-12, "adjoint inner-product conservation below 1e-12");
  }
}

void test_edge_cases() {
  PlanConfig config;
  config.dim = 1;
  config.modes = {3, 1, 1};
  config.max_points = 16;
  config.tolerance = 1.0e-13;
  NufftPlan plan(config);
  const std::array<int, 3> modes{3, 1, 1};
  const std::array<int, 3> first{-1, 0, 0};

  const std::vector<double> huge = {0.0, kTwoPi, kTwoPi - 1.0e-12, -1.0e-13,
                                     1.0e12 + 0.37, -1.0e15 - 0.71, 1.0e20};
  const auto values = make_values(huge.size(), 9);
  std::vector<cd> output(3);
  check(plan.type1(huge, values, output, Sign::Negative) == Status::Ok, "huge coordinate call");
  auto reference = direct_type1(huge, values, 1, modes, first, -1, true);
  const double error = relative_error(output, reference);
  std::cout << "huge-fold error=" << std::scientific << error << "\n";
  check(error < 1.0e-12, "huge periodic folding accuracy");

  PlanConfig single_config;
  single_config.dim = 1;
  single_config.modes = {1, 1, 1};
  single_config.max_points = 32;
  single_config.tolerance = 1.0e-13;
  NufftPlan single_plan(single_config);
  const std::vector<double> single_x = {0.2, 1.7, 4.2, 9.0, -3.0};
  const auto single_c = make_values(single_x.size(), 55);
  std::vector<cd> single_y(1);
  check(single_plan.type1(single_x, single_c, single_y) == Status::Ok, "single mode type1");
  cd sum{0, 0};
  for (cd value : single_c) sum += value;
  const double single_error = std::abs(single_y[0] - sum) / std::abs(sum);
  std::cout << "single-mode error=" << single_error << " got=" << single_y[0] << " ref=" << sum << "\n";
  check(single_error < 1.0e-12, "single modal grid exact DC");

  std::vector<cd> single_spec{cd(0.7, -0.3)};
  std::vector<cd> single_out(single_x.size());
  check(single_plan.type2(single_x, single_spec, single_out) == Status::Ok, "single mode type2");
  for (cd value : single_out) check(std::abs(value - single_spec[0]) < 1.0e-12, "single mode type2 constant");

  const std::vector<double> empty_x;
  const std::vector<cd> empty_c;
  std::vector<cd> zero_output(3, cd(1, 2));
  check(plan.type1(empty_x, empty_c, zero_output) == Status::Ok, "zero points status");
  for (cd value : zero_output) check(value == cd(0, 0), "zero point output cleared");

  std::vector<cd> spectrum = make_values(3, 123);
  std::vector<cd> empty_output;
  check(plan.type2(empty_x, spectrum, empty_output) == Status::Ok, "zero targets status");

  std::vector<double> nan_x{std::numeric_limits<double>::quiet_NaN()};
  std::vector<cd> nan_c{cd(1, 0)};
  std::vector<cd> nan_y(3);
  check(plan.type1(nan_x, nan_c, nan_y) == Status::NonFiniteInput, "NaN coordinate rejected");
  std::vector<double> inf_x{std::numeric_limits<double>::infinity()};
  check(plan.type1(inf_x, nan_c, nan_y) == Status::NonFiniteInput, "Inf coordinate rejected");
  std::vector<cd> nan_value_c{cd(std::numeric_limits<double>::quiet_NaN(), 0)};
  check(plan.type1(std::vector<double>{0.1}, nan_value_c, nan_y) == Status::NonFiniteInput,
        "NaN strength rejected");
  std::vector<cd> nan_spectrum(3, cd(std::numeric_limits<double>::quiet_NaN(), 0));
  std::vector<cd> one_out(1);
  check(plan.type2(std::vector<double>{0.1}, nan_spectrum, one_out) == Status::NonFiniteInput,
        "NaN spectrum rejected");

  PlanConfig small_capacity;
  small_capacity.dim = 1;
  small_capacity.modes = {2, 1, 1};
  small_capacity.max_points = 2;
  NufftPlan limited(small_capacity);
  std::vector<cd> limited_values(3);
  std::vector<cd> limited_output(2);
  check(limited.type1(std::vector<double>{0.1, 0.2, 0.3}, limited_values, limited_output) ==
            Status::CapacityExceeded,
        "point capacity enforced via lvalues");
}

void test_type3_dimension(int dim, std::size_t sources, std::size_t targets, uint64_t seed) {
  Type3Config config;
  config.dim = dim;
  config.max_sources = sources + 16;
  config.max_targets = targets + 16;
  config.tolerance = 1.0e-13;
  if (const char* override_width = std::getenv("NUFFT_TEST_T3_W"))
    config.interpolation_halfwidth = std::atoi(override_width);
  if (const char* guard = std::getenv("NUFFT_TEST_T3_GUARD"))
    config.nyquist_guard = std::atof(guard);
  if (const char* beta = std::getenv("NUFFT_TEST_T3_BETA_RATIO"))
    config.interpolation_beta_ratio = std::atof(beta);
  if (dim == 1) config.max_intermediate_modes = {20000, 1, 1};
  if (dim == 2) config.max_intermediate_modes = {1024, 1024, 1};
  if (dim == 3) config.max_intermediate_modes = {128, 128, 128};
  Type3Plan plan(config);

  std::mt19937_64 rng(seed);
  std::uniform_real_distribution<double> source_dist(-1.0, 1.0);
  std::uniform_real_distribution<double> target_dist(-1.0, 1.0);
  std::vector<double> sx(sources * dim);
  std::vector<double> ty(targets * dim);
  for (double& value : sx) value = source_dist(rng) * (dim == 3 ? 0.7 : 1.0);
  for (double& value : ty) value = target_dist(rng) * (dim == 1 ? 4.0 : dim == 2 ? 3.0 : 2.0);
  auto values = make_values(sources, seed + 17);

  for (int sign : {-1, +1}) {
    std::vector<cd> actual(targets);
    Status status = plan.type3(sx, values, ty, actual, static_cast<Sign>(sign));
    if (status != Status::Ok)
      std::cerr << "type3 debug dim=" << dim << " sign=" << sign << " status=" << status_name(status) << "\n";
    check(status == Status::Ok, "type3 status");
    auto reference = direct_type3(sx, values, ty, dim, sign);
    const double error = relative_error(actual, reference);
    std::cout << "type3 d=" << dim << " sign=" << sign << " err=" << std::scientific << error
              << " coreM=" << plan.core_halfwidth() << " interpM=" << plan.interpolation_halfwidth() << "\n";
    check(error < 1.0e-12, "type3 error below 1e-12");
  }

  std::vector<cd> zero_output(targets);
  check(plan.type3(std::vector<double>{}, std::vector<cd>{}, ty, zero_output) == Status::Ok,
        "type3 zero sources");
  for (cd value : zero_output) check(value == cd(0, 0), "type3 zero source output");
  std::vector<cd> empty_output;
  check(plan.type3(sx, values, std::vector<double>{}, empty_output) == Status::Ok,
        "type3 zero targets");
  std::vector<double> bad_target = ty;
  bad_target[0] = std::numeric_limits<double>::infinity();
  std::vector<cd> out(targets);
  check(plan.type3(sx, values, bad_target, out) == Status::NonFiniteInput, "type3 nonfinite target");
}

}  // namespace

int main() {
  test_type12_dimension(1, {97, 1, 1}, 500, 1001);
  test_type12_dimension(2, {37, 41, 1}, 700, 2002);
  test_type12_dimension(3, {7, 11, 13}, 500, 3003);
  test_edge_cases();
  test_type3_dimension(1, 400, 300, 4004);
  test_type3_dimension(2, 350, 250, 5005);
  test_type3_dimension(3, 250, 200, 6006);

  std::cout << "\nchecks=" << g_checks << " failures=" << g_failures << "\n";
  return g_failures == 0 ? 0 : 1;
}
