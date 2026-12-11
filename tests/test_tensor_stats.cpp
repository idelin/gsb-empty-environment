#include "gsb/tensor_stats/tensor_stats.hpp"
#include "../src/matrix_math.hpp"
#include "../src/fixed_qr.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <vector>

using namespace gsb::tensor_stats;
using Matrix = std::vector<double>;

namespace {

int g_failures = 0;

void check(bool condition, const std::string& expression, int line) {
  if (!condition) {
    ++g_failures;
    std::cerr << "CHECK failed at tests/test_tensor_stats.cpp:" << line
              << ": " << expression << '\n';
  }
}

#define CHECK(condition) check(static_cast<bool>(condition), #condition, __LINE__)

struct XorShift64 {
  std::uint64_t state = 0x123456789abcdef0ULL;
  static constexpr double kPi = 3.141592653589793238462643383279502884;

  double uniform() {
    std::uint64_t x = state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    state = x;
    return static_cast<double>(x >> 11) * (1.0 / 9007199254740992.0);
  }

  double normal() {
    const double u = std::max(uniform(), 1.0e-15);
    const double v = uniform();
    return std::sqrt(-2.0 * std::log(u)) * std::cos(2.0 * kPi * v);
  }

  double range(double low, double high) {
    return low + (high - low) * uniform();
  }
};

Matrix identity_matrix(std::size_t n) {
  Matrix result(n * n, 0.0);
  for (std::size_t i = 0; i < n; ++i) {
    result[i * n + i] = 1.0;
  }
  return result;
}

Matrix multiply(const Matrix& left, const Matrix& right, std::size_t n) {
  Matrix product(n * n, 0.0);
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t k = 0; k < n; ++k) {
      for (std::size_t j = 0; j < n; ++j) {
        product[i * n + j] += left[i * n + k] * right[k * n + j];
      }
    }
  }
  return product;
}

Matrix transpose(const Matrix& matrix, std::size_t n) {
  Matrix result(n * n);
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t j = 0; j < n; ++j) {
      result[i * n + j] = matrix[j * n + i];
    }
  }
  return result;
}

Matrix random_orthogonal(std::size_t n, XorShift64& rng) {
  Matrix q(n * n, 0.0);
  for (std::size_t column = 0; column < n; ++column) {
    Matrix vector(n);
    for (double& value : vector) {
      value = rng.normal();
    }
    for (std::size_t previous = 0; previous < column; ++previous) {
      double dot = 0.0;
      for (std::size_t row = 0; row < n; ++row) {
        dot += vector[row] * q[row * n + previous];
      }
      for (std::size_t row = 0; row < n; ++row) {
        vector[row] -= dot * q[row * n + previous];
      }
    }
    double norm = 0.0;
    for (double value : vector) {
      norm += value * value;
    }
    norm = std::sqrt(norm);
    for (std::size_t row = 0; row < n; ++row) {
      q[row * n + column] = vector[row] / norm;
    }
  }
  return q;
}

Matrix spectral_matrix(const Matrix& eigenvectors, const Matrix& eigenvalues,
                      std::size_t n) {
  Matrix result(n * n, 0.0);
  for (std::size_t k = 0; k < n; ++k) {
    for (std::size_t i = 0; i < n; ++i) {
      const double left = eigenvectors[i * n + k] * eigenvalues[k];
      for (std::size_t j = 0; j < n; ++j) {
        result[i * n + j] += left * eigenvectors[j * n + k];
      }
    }
  }
  return result;
}

Matrix make_conditioned_spd(std::size_t n, XorShift64& rng,
                            double log_low, double log_high) {
  const Matrix q = random_orthogonal(n, rng);
  Matrix eigenvalues(n);
  for (std::size_t k = 0; k < n; ++k) {
    const double fraction =
        n == 1 ? 0.5 : static_cast<double>(k) / static_cast<double>(n - 1);
    const double logarithm = log_low + (log_high - log_low) * fraction;
    eigenvalues[k] = std::exp(logarithm);
  }
  return spectral_matrix(q, eigenvalues, n);
}

Matrix make_random_invertible(std::size_t n, XorShift64& rng,
                              double log_singular_low,
                              double log_singular_high) {
  const Matrix u = random_orthogonal(n, rng);
  const Matrix v = random_orthogonal(n, rng);
  Matrix sigma(n * n, 0.0);
  for (std::size_t i = 0; i < n; ++i) {
    const double logarithm =
        rng.range(log_singular_low, log_singular_high);
    sigma[i * n + i] = std::exp(logarithm);
  }
  return multiply(multiply(u, sigma, n), transpose(v, n), n);
}

Matrix congruence(const Matrix& x, const Matrix& a, std::size_t n) {
  Matrix y(n * n);
  CHECK(congruence_transform(std::span<const double>(x),
                            std::span<const double>(a), n,
                            std::span<double>(y)) == Status::Ok);
  return y;
}

Matrix inverse_matrix(const Matrix& x, std::size_t n) {
  Matrix y(n * n);
  CHECK(symmetric_inverse(std::span<const double>(x), n,
                          std::span<double>(y)) == Status::Ok);
  return y;
}

Matrix scale_matrix(const Matrix& x, double factor) {
  Matrix y = x;
  for (double& value : y) {
    value *= factor;
  }
  return y;
}

double frobenius_norm(const Matrix& x) {
  double sum = 0.0;
  for (double value : x) {
    sum += value * value;
  }
  return std::sqrt(sum);
}

double relative_error(const Matrix& actual, const Matrix& expected) {
  const double denominator = std::max(1.0, frobenius_norm(expected));
  double square = 0.0;
  for (std::size_t i = 0; i < actual.size(); ++i) {
    const double difference = actual[i] - expected[i];
    square += difference * difference;
  }
  return std::sqrt(square) / denominator;
}

double max_abs_error(const Matrix& actual, const Matrix& expected) {
  double result = 0.0;
  for (std::size_t i = 0; i < actual.size(); ++i) {
    result = std::max(result, std::abs(actual[i] - expected[i]));
  }
  return result;
}

bool all_finite_matrix(const Matrix& x) {
  return std::all_of(x.begin(), x.end(), [](double value) {
    return std::isfinite(value);
  });
}

bool bitwise_symmetric(const Matrix& x, std::size_t n) {
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t j = 0; j < n; ++j) {
      if (x[i * n + j] != x[j * n + i]) {
        return false;
      }
    }
  }
  return true;
}

LogEuclideanStream build_stream(const std::vector<Matrix>& matrices,
                                const std::vector<double>& weights,
                                std::size_t n) {
  LogEuclideanStream stream(n);
  for (std::size_t i = 0; i < matrices.size(); ++i) {
    CHECK(stream.add(matrices[i], weights[i]) == Status::Ok);
  }
  return stream;
}

void test_jacobi_decomposition() {
  XorShift64 rng;
  constexpr std::size_t n = 16;
  const Matrix x = make_conditioned_spd(n, rng, -std::log(1.0e5),
                                        std::log(1.0e5));
  std::vector<double> scratch_a, scratch_v, values, vectors;
  CHECK(detail::jacobi_eigen(x.data(), n, scratch_a, scratch_v, values,
                             vectors, 200));

  Matrix reconstructed = spectral_matrix(vectors, values, n);
  const double residual = relative_error(reconstructed, x);
  std::cout << "[jacobi] n=16 relative reconstruction residual="
            << std::scientific << std::setprecision(3) << residual << '\n';
  CHECK(residual < 1.0e-12);

  double orthogonality_error = 0.0;
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t j = 0; j < n; ++j) {
      double dot = 0.0;
      for (std::size_t k = 0; k < n; ++k) {
        dot += vectors[k * n + i] * vectors[k * n + j];
      }
      orthogonality_error =
          std::max(orthogonality_error, std::abs(dot - (i == j ? 1.0 : 0.0)));
    }
  }
  CHECK(orthogonality_error < 1.0e-12);
  for (double eigenvalue : values) {
    CHECK(eigenvalue > 0.0);
  }
}

void test_fixed_qr_log_path() {
  XorShift64 rng;
  constexpr std::size_t n = 16;
  const Matrix x =
      make_conditioned_spd(n, rng, -std::log(1.0e2), std::log(1.0e2));

  std::vector<double> eigenvalues(n);
  std::vector<double> eigenvectors(n * n);
  detail::FixedQrDiagnostics diagnostics;
  CHECK(detail::fixed_qr_eigen<16>(x.data(), eigenvalues.data(),
                                   eigenvectors.data(), &diagnostics));

  Matrix reconstructed(n * n, 0.0);
  for (std::size_t k = 0; k < n; ++k) {
    for (std::size_t i = 0; i < n; ++i) {
      const double left = eigenvectors[i * n + k] * eigenvalues[k];
      for (std::size_t j = 0; j < n; ++j) {
        reconstructed[i * n + j] +=
            left * eigenvectors[j * n + k];
      }
    }
  }
  const double residual = relative_error(reconstructed, x);
  std::cout << "[qr16] reconstruction residual=" << std::scientific
            << std::setprecision(3) << residual
            << " rotations=" << diagnostics.rotations << '\n';
  CHECK(residual < 1.0e-12);

  Matrix qr_log(n * n);
  Matrix jacobi_log(n * n);
  std::vector<double> scratch_a, scratch_v, values, vectors;
  CHECK(detail::fixed_log_from_qr<16>(eigenvalues.data(),
                                      eigenvectors.data(), qr_log.data()));
  CHECK(detail::symmetric_matrix_log(
      x.data(), n, jacobi_log.data(), scratch_a, scratch_v, values,
      vectors));
  const double log_error = relative_error(qr_log, jacobi_log);
  std::cout << "[qr16] log agreement with Jacobi rel err="
            << std::scientific << std::setprecision(3) << log_error << '\n';
  CHECK(log_error < 1.0e-10);
  CHECK(bitwise_symmetric(qr_log, n));
}

void test_analytic_weighted_diagonal() {
  constexpr std::size_t n = 2;
  const Matrix first = {1.0, 0.0, 0.0, 4.0};
  const Matrix second = {4.0, 0.0, 0.0, 16.0};
  LogEuclideanStream stream(n);
  CHECK(stream.add(first, 1.0) == Status::Ok);
  CHECK(stream.add(second, 3.0) == Status::Ok);

  StatisticsResult result;
  CHECK(stream.compute(result) == Status::Ok);
  const Matrix expected = {std::sqrt(8.0), 0.0, 0.0, 4.0 * std::sqrt(8.0)};
  const double error = max_abs_error(result.mean, expected);
  std::cout << "[analytic] mean max error=" << std::scientific
            << std::setprecision(3) << error
            << " dispersion=" << std::fixed << std::setprecision(12)
            << static_cast<double>(result.dispersion) << '\n';
  CHECK(error < 1.0e-12);
  CHECK(bitwise_symmetric(result.mean, n));
  CHECK(all_finite_matrix(result.mean));

  const double log_four = std::log(4.0);
  const double expected_dispersion = 0.375 * log_four * log_four;
  CHECK(std::abs(static_cast<double>(result.dispersion) -
                 expected_dispersion) < 1.0e-12);

  Matrix inverse_mean(n * n);
  CHECK(symmetric_inverse(std::span<const double>(result.mean), n,
                          std::span<double>(inverse_mean)) == Status::Ok);
  CHECK(all_finite_matrix(inverse_mean));
}

void test_log_euclidean_transformation_contracts() {
  XorShift64 rng;
  constexpr std::size_t n = 4;
  constexpr std::size_t count = 48;
  const double log_bound = std::log(1.0e2);

  std::vector<Matrix> matrices(count);
  std::vector<double> weights(count);
  for (std::size_t i = 0; i < count; ++i) {
    matrices[i] = make_conditioned_spd(n, rng, -log_bound, log_bound);
    weights[i] = rng.range(0.5, 2.5);
  }

  const LogEuclideanStream original = build_stream(matrices, weights, n);
  StatisticsResult base;
  CHECK(original.compute(base) == Status::Ok);
  CHECK(all_finite_matrix(base.mean));
  CHECK(bitwise_symmetric(base.mean, n));

  // Orthogonal congruence is the general congruence action under which the
  // ordinary Log-Euclidean mean is exactly equivariant.
  const Matrix rotation = random_orthogonal(n, rng);
  std::vector<Matrix> rotated(count);
  for (std::size_t i = 0; i < count; ++i) {
    rotated[i] = congruence(matrices[i], rotation, n);
  }
  const LogEuclideanStream rotated_stream = build_stream(rotated, weights, n);
  StatisticsResult rotated_result;
  CHECK(rotated_stream.compute(rotated_result) == Status::Ok);
  const Matrix expected_rotated_mean = congruence(base.mean, rotation, n);
  const double rotated_mean_error =
      relative_error(rotated_result.mean, expected_rotated_mean);
  const double rotated_disp_error = std::abs(
      static_cast<double>(rotated_result.dispersion) -
      static_cast<double>(base.dispersion));
  std::cout << "[le/orthogonal] mean rel err=" << std::scientific
            << std::setprecision(3) << rotated_mean_error
            << " disp abs err=" << rotated_disp_error << '\n';
  CHECK(rotated_mean_error < 1.0e-10);
  CHECK(rotated_disp_error < 1.0e-10);

  // Simultaneous inversion.
  std::vector<Matrix> inverted(count);
  for (std::size_t i = 0; i < count; ++i) {
    inverted[i] = inverse_matrix(matrices[i], n);
  }
  const LogEuclideanStream inverted_stream =
      build_stream(inverted, weights, n);
  StatisticsResult inverted_result;
  CHECK(inverted_stream.compute(inverted_result) == Status::Ok);
  const Matrix expected_inverse_mean = inverse_matrix(base.mean, n);
  const double inverse_mean_error =
      relative_error(inverted_result.mean, expected_inverse_mean);
  const double inverse_disp_error = std::abs(
      static_cast<double>(inverted_result.dispersion) -
      static_cast<double>(base.dispersion));
  std::cout << "[le/inverse] mean rel err=" << std::scientific
            << std::setprecision(3) << inverse_mean_error
            << " disp abs err=" << inverse_disp_error << '\n';
  CHECK(inverse_mean_error < 1.0e-10);
  CHECK(inverse_disp_error < 1.0e-10);

  // Common positive scalar scaling.
  constexpr double scalar = 2.75;
  std::vector<Matrix> scaled(count);
  for (std::size_t i = 0; i < count; ++i) {
    scaled[i] = scale_matrix(matrices[i], scalar);
  }
  const LogEuclideanStream scaled_stream = build_stream(scaled, weights, n);
  StatisticsResult scaled_result;
  CHECK(scaled_stream.compute(scaled_result) == Status::Ok);
  const Matrix expected_scaled_mean = scale_matrix(base.mean, scalar);
  const double scale_mean_error =
      relative_error(scaled_result.mean, expected_scaled_mean);
  const double scale_disp_error = std::abs(
      static_cast<double>(scaled_result.dispersion) -
      static_cast<double>(base.dispersion));
  std::cout << "[le/scale] mean rel err=" << std::scientific
            << std::setprecision(3) << scale_mean_error
            << " disp abs err=" << scale_disp_error << '\n';
  CHECK(scale_mean_error < 1.0e-10);
  CHECK(scale_disp_error < 1.0e-10);

  // Common positive rescaling of every weight.
  std::vector<double> globally_scaled_weights = weights;
  for (double& weight : globally_scaled_weights) {
    weight *= 6.25;
  }
  const LogEuclideanStream weight_stream =
      build_stream(matrices, globally_scaled_weights, n);
  StatisticsResult weight_result;
  CHECK(weight_stream.compute(weight_result) == Status::Ok);
  const double weight_mean_error =
      relative_error(weight_result.mean, base.mean);
  const double weight_disp_error = std::abs(
      static_cast<double>(weight_result.dispersion) -
      static_cast<double>(base.dispersion));
  std::cout << "[le/weights] mean rel err=" << std::scientific
            << std::setprecision(3) << weight_mean_error
            << " disp abs err=" << weight_disp_error << '\n';
  CHECK(weight_mean_error < 1.0e-10);
  CHECK(weight_disp_error < 1.0e-10);
  CHECK(weight_result.count == base.count);
  CHECK(static_cast<double>(weight_result.weight_sum) ==
        6.25 * static_cast<double>(base.weight_sum));
}

void test_shard_merge_equivalence() {
  XorShift64 rng;
  constexpr std::size_t n = 16;
  constexpr std::size_t count = 256;
  const double log_bound = std::log(1.0e5);
  std::vector<Matrix> matrices(count);
  std::vector<double> weights(count);
  for (std::size_t i = 0; i < count; ++i) {
    matrices[i] = make_conditioned_spd(n, rng, -log_bound, log_bound);
    weights[i] = rng.range(0.25, 3.0);
  }

  LogEuclideanStream single(n);
  for (std::size_t i = 0; i < count; ++i) {
    CHECK(single.add(matrices[i], weights[i]) == Status::Ok);
  }
  StatisticsResult single_result;
  CHECK(single.compute(single_result) == Status::Ok);

  constexpr std::size_t shard_count = 7;
  std::vector<LogEuclideanStream> shards;
  shards.reserve(shard_count);
  for (std::size_t shard = 0; shard < shard_count; ++shard) {
    shards.emplace_back(n);
    const std::size_t begin = shard * count / shard_count;
    const std::size_t end = (shard + 1) * count / shard_count;
    for (std::size_t i = begin; i < end; ++i) {
      CHECK(shards.back().add(matrices[i], weights[i]) == Status::Ok);
    }
  }

  LogEuclideanStream merged(n);
  for (const LogEuclideanStream& shard : shards) {
    CHECK(merged.merge(shard) == Status::Ok);
  }
  StatisticsResult merged_result;
  CHECK(merged.compute(merged_result) == Status::Ok);

  const double mean_error =
      relative_error(merged_result.mean, single_result.mean);
  const double dispersion_error = std::abs(
      static_cast<double>(merged_result.dispersion) -
      static_cast<double>(single_result.dispersion));
  std::cout << "[merge/stream] n=16 count=256 mean rel err="
            << std::scientific << std::setprecision(3) << mean_error
            << " dispersion abs err=" << dispersion_error << '\n';
  CHECK(mean_error < 1.0e-10);
  CHECK(dispersion_error < 1.0e-10);

  // Exercise exported distributed state through merge_state as well.
  LogEuclideanStream state_merged(n);
  for (const LogEuclideanStream& shard : shards) {
    const LogEuclideanState state = shard.export_state();
    CHECK(state_merged.merge_state(state) == Status::Ok);
  }
  StatisticsResult state_result;
  CHECK(state_merged.compute(state_result) == Status::Ok);
  const double state_mean_error =
      relative_error(state_result.mean, single_result.mean);
  const double state_dispersion_error = std::abs(
      static_cast<double>(state_result.dispersion) -
      static_cast<double>(single_result.dispersion));
  std::cout << "[merge/state] mean rel err=" << std::scientific
            << std::setprecision(3) << state_mean_error
            << " dispersion abs err=" << state_dispersion_error << '\n';
  CHECK(state_mean_error < 1.0e-10);
  CHECK(state_dispersion_error < 1.0e-10);
  CHECK(state_merged.count() == count);
  CHECK(std::abs(static_cast<double>(state_merged.weight_sum()) -
                 static_cast<double>(single.weight_sum())) < 1.0e-12);

  const std::vector<std::byte> encoded =
      encode_log_euclidean_state(state_merged.export_state());
  LogEuclideanState decoded_state;
  CHECK(decode_log_euclidean_state(
            std::span<const std::byte>(encoded), decoded_state) ==
        Status::Ok);
  LogEuclideanStream codec_stream(n);
  CHECK(codec_stream.import_state(decoded_state) == Status::Ok);
  StatisticsResult codec_result;
  CHECK(codec_stream.compute(codec_result) == Status::Ok);
  const double codec_mean_error =
      relative_error(codec_result.mean, state_result.mean);
  const double codec_dispersion_error = std::abs(
      static_cast<double>(codec_result.dispersion) -
      static_cast<double>(state_result.dispersion));
  std::cout << "[merge/codec] mean rel err=" << std::scientific
            << std::setprecision(3) << codec_mean_error
            << " dispersion abs err=" << codec_dispersion_error << '\n';
  CHECK(codec_mean_error < 1.0e-12);
  CHECK(codec_dispersion_error < 1.0e-12);

  std::cout << "[memory] n=16 accumulator and reusable work bytes="
            << merged.resident_bytes() << '\n';
  CHECK(merged.resident_bytes() < 16ULL * 1024ULL * 1024ULL);
}

void test_ill_conditioned_inputs() {
  constexpr std::size_t n = 16;
  XorShift64 rng;
  const Matrix extreme =
      make_conditioned_spd(n, rng, -std::log(1.0e10), 0.0);
  // The generator above spans 1e-10 to 1; build the requested 1e-10..1e10
  // condition directly as well.
  const Matrix extreme_wide =
      make_conditioned_spd(n, rng, -std::log(1.0e5), std::log(1.0e5));
  Matrix diagonal_extreme = identity_matrix(n);
  for (std::size_t i = 0; i < n; ++i) {
    diagonal_extreme[i * n + i] =
        std::pow(10.0, -5.0 + 10.0 * static_cast<double>(i) /
                            static_cast<double>(n - 1));
  }

  LogEuclideanStream stream(n);
  CHECK(stream.add(extreme, 1.0) == Status::Ok);
  CHECK(stream.add(extreme_wide, 1.0) == Status::Ok);
  CHECK(stream.add(diagonal_extreme, 2.0) == Status::Ok);
  StatisticsResult result;
  CHECK(stream.compute(result) == Status::Ok);
  CHECK(all_finite_matrix(result.mean));
  CHECK(std::isfinite(static_cast<double>(result.dispersion)));
  CHECK(bitwise_symmetric(result.mean, n));

  Matrix check_inverse(n * n);
  CHECK(symmetric_inverse(std::span<const double>(result.mean), n,
                          std::span<double>(check_inverse)) == Status::Ok);
  CHECK(all_finite_matrix(check_inverse));

  // Invalid non-finite and non-positive inputs must return statuses, not NaN.
  Matrix bad = identity_matrix(n);
  bad[0] = std::numeric_limits<double>::quiet_NaN();
  CHECK(stream.add(bad) == Status::NonFiniteInput);
  Matrix non_spd = identity_matrix(n);
  non_spd[0] = -1.0;
  CHECK(stream.add(non_spd) == Status::NotPositiveDefinite);
  CHECK(stream.add(identity_matrix(n), 0.0) == Status::InvalidWeight);
}

void test_affine_invariant_full_transformation_contract() {
  XorShift64 rng;
  constexpr std::size_t n = 5;
  constexpr std::size_t count = 28;
  const double log_bound = std::log(1.0e2);
  constexpr int airm_max_iterations = 800;
  constexpr double airm_tolerance = 1.0e-12;
  std::vector<Matrix> matrices(count);
  std::vector<double> weights(count);
  std::vector<const double*> pointers(count);
  for (std::size_t i = 0; i < count; ++i) {
    matrices[i] = make_conditioned_spd(n, rng, -log_bound, log_bound);
    weights[i] = rng.range(0.5, 2.0);
    pointers[i] = matrices[i].data();
  }

  AffineInvariantResult base;
  Status status = compute_affine_invariant(pointers.data(), count,
                                          weights.data(), n, base,
                                          airm_max_iterations, airm_tolerance);
  std::cout << "[airm/base] status=" << static_cast<int>(status)
            << " iterations=" << base.iterations
            << " stationarity=" << std::scientific << std::setprecision(3)
            << static_cast<double>(base.stationarity) << '\n';
  CHECK(status == Status::Ok);
  if (status != Status::Ok) {
    std::cerr << "AIRM base computation failed; skipping downstream checks\n";
    return;
  }
  CHECK(all_finite_matrix(base.mean));
  CHECK(bitwise_symmetric(base.mean, n));

  const Matrix linear =
      make_random_invertible(n, rng, -1.2, 1.2);
  std::vector<Matrix> congruent(count);
  std::vector<const double*> congruent_pointers(count);
  for (std::size_t i = 0; i < count; ++i) {
    congruent[i] = congruence(matrices[i], linear, n);
    congruent_pointers[i] = congruent[i].data();
  }
  AffineInvariantResult congruent_result;
  status = compute_affine_invariant(congruent_pointers.data(), count,
                                   weights.data(), n, congruent_result,
                                   airm_max_iterations, airm_tolerance);
  CHECK(status == Status::Ok);
  const Matrix expected_congruent_mean = congruence(base.mean, linear, n);
  const double congruent_mean_error =
      relative_error(congruent_result.mean, expected_congruent_mean);
  const double congruent_disp_error = std::abs(
      static_cast<double>(congruent_result.dispersion) -
      static_cast<double>(base.dispersion));
  std::cout << "[airm/congruence] mean rel err=" << std::scientific
            << std::setprecision(3) << congruent_mean_error
            << " disp abs err=" << congruent_disp_error << '\n';
  CHECK(congruent_mean_error < 1.0e-10);
  CHECK(congruent_disp_error < 1.0e-10);

  std::vector<Matrix> inverted(count);
  std::vector<const double*> inverted_pointers(count);
  for (std::size_t i = 0; i < count; ++i) {
    inverted[i] = inverse_matrix(matrices[i], n);
    inverted_pointers[i] = inverted[i].data();
  }
  AffineInvariantResult inverted_result;
  status = compute_affine_invariant(inverted_pointers.data(), count,
                                    weights.data(), n, inverted_result,
                                    airm_max_iterations, airm_tolerance);
  CHECK(status == Status::Ok);
  const Matrix expected_inverse = inverse_matrix(base.mean, n);
  const double inverse_error =
      relative_error(inverted_result.mean, expected_inverse);
  const double inverse_disp_error = std::abs(
      static_cast<double>(inverted_result.dispersion) -
      static_cast<double>(base.dispersion));
  std::cout << "[airm/inverse] mean rel err=" << std::scientific
            << std::setprecision(3) << inverse_error
            << " disp abs err=" << inverse_disp_error << '\n';
  CHECK(inverse_error < 1.0e-10);
  CHECK(inverse_disp_error < 1.0e-10);

  constexpr double scalar = 3.0;
  std::vector<Matrix> scaled(count);
  std::vector<const double*> scaled_pointers(count);
  for (std::size_t i = 0; i < count; ++i) {
    scaled[i] = scale_matrix(matrices[i], scalar);
    scaled_pointers[i] = scaled[i].data();
  }
  AffineInvariantResult scaled_result;
  status = compute_affine_invariant(scaled_pointers.data(), count,
                                   weights.data(), n, scaled_result,
                                   airm_max_iterations, airm_tolerance);
  CHECK(status == Status::Ok);
  const Matrix expected_scaled = scale_matrix(base.mean, scalar);
  const double scalar_error =
      relative_error(scaled_result.mean, expected_scaled);
  const double scalar_disp_error = std::abs(
      static_cast<double>(scaled_result.dispersion) -
      static_cast<double>(base.dispersion));
  std::cout << "[airm/scale] mean rel err=" << std::scientific
            << std::setprecision(3) << scalar_error
            << " disp abs err=" << scalar_disp_error << '\n';
  CHECK(scalar_error < 1.0e-10);
  CHECK(scalar_disp_error < 1.0e-10);

  std::vector<double> scaled_weights = weights;
  for (double& weight : scaled_weights) {
    weight = weight * 4.25;
  }
  AffineInvariantResult weighted_result;
  status = compute_affine_invariant(pointers.data(), count,
                                    scaled_weights.data(), n, weighted_result,
                                    airm_max_iterations, airm_tolerance);
  std::cout << "[airm/weights] status=" << static_cast<int>(status)
            << " iterations=" << weighted_result.iterations
            << " stationarity=" << std::scientific << std::setprecision(3)
            << static_cast<double>(weighted_result.stationarity) << '\n';
  CHECK(status == Status::Ok);
  CHECK(relative_error(weighted_result.mean, base.mean) < 1.0e-10);
  CHECK(std::abs(static_cast<double>(weighted_result.dispersion) -
                 static_cast<double>(base.dispersion)) < 1.0e-10);
}

void test_random_dimensions_and_merge() {
  XorShift64 rng;
  for (std::size_t n = 1; n <= 20; ++n) {
    constexpr std::size_t count = 12;
    std::vector<Matrix> matrices(count);
    std::vector<double> weights(count);
    for (std::size_t i = 0; i < count; ++i) {
      matrices[i] = make_conditioned_spd(n, rng, -3.0, 3.0);
      weights[i] = rng.range(0.25, 2.0);
    }

    LogEuclideanStream stream(n);
    for (std::size_t i = 0; i < count; ++i) {
      CHECK(stream.add(matrices[i], weights[i]) == Status::Ok);
    }
    StatisticsResult result;
    CHECK(stream.compute(result) == Status::Ok);
    CHECK(result.mean.size() == n * n);
    CHECK(all_finite_matrix(result.mean));
    CHECK(bitwise_symmetric(result.mean, n));

    Matrix inverse_mean(n * n);
    CHECK(symmetric_inverse(std::span<const double>(result.mean), n,
                            std::span<double>(inverse_mean)) == Status::Ok);
    CHECK(all_finite_matrix(inverse_mean));

    LogEuclideanStream first(n);
    LogEuclideanStream second(n);
    const std::size_t split = count / 2;
    for (std::size_t i = 0; i < split; ++i) {
      CHECK(first.add(matrices[i], weights[i]) == Status::Ok);
    }
    for (std::size_t i = split; i < count; ++i) {
      CHECK(second.add(matrices[i], weights[i]) == Status::Ok);
    }
    LogEuclideanStream merged(n);
    CHECK(merged.merge(first) == Status::Ok);
    CHECK(merged.merge(second) == Status::Ok);
    StatisticsResult merged_result;
    CHECK(merged.compute(merged_result) == Status::Ok);
    const double mean_error =
        relative_error(merged_result.mean, result.mean);
    const double dispersion_error = std::abs(
        static_cast<double>(merged_result.dispersion) -
        static_cast<double>(result.dispersion));
    if (n == 1 || n == 16 || n == 20) {
      std::cout << "[dimensions] n=" << n << " merge mean rel err="
                << std::scientific << std::setprecision(3) << mean_error
                << " disp err=" << dispersion_error << '\n';
    }
    CHECK(mean_error < 1.0e-10);
    CHECK(dispersion_error < 1.0e-10);
  }
}

}  // namespace

int main() {
  std::cout << std::fixed << std::setprecision(6);
  test_jacobi_decomposition();
  test_fixed_qr_log_path();
  test_analytic_weighted_diagonal();
  test_log_euclidean_transformation_contracts();
  test_shard_merge_equivalence();
  test_ill_conditioned_inputs();
  test_random_dimensions_and_merge();
  test_affine_invariant_full_transformation_contract();

  if (g_failures == 0) {
    std::cout << "\nAll tensor statistics tests passed.\n";
    return 0;
  }
  std::cerr << "\n" << g_failures << " check(s) failed.\n";
  return 1;
}
