#include "gsb/tensor_stats/tensor_stats.hpp"
#include "matrix_math.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace gsb::tensor_stats {

namespace {

void multiply_matrices(
    const double* left,
    const double* right,
    std::size_t n,
    std::vector<double>& product) {
  product.assign(n * n, 0.0);
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t k = 0; k < n; ++k) {
      const double left_value = left[i * n + k];
      for (std::size_t j = 0; j < n; ++j) {
        product[i * n + j] += left_value * right[k * n + j];
      }
    }
  }
}

bool spectral_sqrt_factors(
    const double* matrix,
    std::size_t n,
    std::vector<double>& scratch_matrix,
    std::vector<double>& scratch_vectors,
    std::vector<double>& values,
    std::vector<double>& vectors,
    std::vector<double>& inverse_sqrt,
    std::vector<double>& sqrt_matrix) {
  if (!detail::jacobi_eigen(matrix, n, scratch_matrix, scratch_vectors, values,
                            vectors)) {
    return false;
  }
  inverse_sqrt.assign(n * n, 0.0);
  sqrt_matrix.assign(n * n, 0.0);
  for (double eigenvalue : values) {
    if (!(eigenvalue > 0.0) || !std::isfinite(eigenvalue)) {
      return false;
    }
  }
  for (std::size_t k = 0; k < n; ++k) {
    const double inverse_factor = 1.0 / std::sqrt(values[k]);
    const double sqrt_factor = std::sqrt(values[k]);
    for (std::size_t i = 0; i < n; ++i) {
      const double vector_value = vectors[i * n + k];
      for (std::size_t j = 0; j < n; ++j) {
        const double right_vector = vectors[j * n + k];
        inverse_sqrt[i * n + j] +=
            vector_value * inverse_factor * right_vector;
        sqrt_matrix[i * n + j] +=
            vector_value * sqrt_factor * right_vector;
      }
    }
  }
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t j = i + 1; j < n; ++j) {
      const double inverse_sym =
          0.5 * (inverse_sqrt[i * n + j] + inverse_sqrt[j * n + i]);
      inverse_sqrt[i * n + j] = inverse_sym;
      inverse_sqrt[j * n + i] = inverse_sym;
      const double sqrt_sym =
          0.5 * (sqrt_matrix[i * n + j] + sqrt_matrix[j * n + i]);
      sqrt_matrix[i * n + j] = sqrt_sym;
      sqrt_matrix[j * n + i] = sqrt_sym;
    }
  }
  return detail::all_finite(inverse_sqrt.data(), n * n) &&
         detail::all_finite(sqrt_matrix.data(), n * n);
}

struct AirmWorkspace {
  std::vector<double> scratch_matrix;
  std::vector<double> scratch_vectors;
  std::vector<double> eigen_values;
  std::vector<double> eigen_vectors;
  std::vector<double> inverse_sqrt;
  std::vector<double> sqrt_mean;
  std::vector<double> normalized;
  std::vector<double> normalized_symmetric;
  std::vector<double> log_normalized;
  std::vector<double> log_values;
  std::vector<double> log_vectors;
  std::vector<double> scaled_log;
  std::vector<double> exp_log;
  std::vector<double> product;
  std::vector<double> candidate;
  std::vector<double> candidate_center;
  std::vector<double> current_sqrt;
};

Status airm_gradient_and_objective(
    const double* center,
    const double* const* matrices,
    std::size_t matrix_count,
    const double* weights,
    std::size_t n,
    long double weight_sum,
    AirmWorkspace& workspace,
    std::vector<long double>& accumulated_log,
    long double& objective) {
  if (!spectral_sqrt_factors(
          center, n, workspace.scratch_matrix, workspace.scratch_vectors,
          workspace.eigen_values, workspace.eigen_vectors,
          workspace.inverse_sqrt, workspace.sqrt_mean)) {
    return Status::NotPositiveDefinite;
  }

  std::fill(accumulated_log.begin(), accumulated_log.end(), 0.0L);
  objective = 0.0L;
  for (std::size_t i = 0; i < matrix_count; ++i) {
    const double weight = weights == nullptr ? 1.0 : weights[i];
    detail::congruence_multiply(
        matrices[i], workspace.inverse_sqrt.data(), n,
        workspace.normalized.data(), workspace.scratch_matrix);
    detail::symmetrize_copy(workspace.normalized.data(),
                            workspace.normalized_symmetric.data(), n);
    if (!detail::symmetric_matrix_log(
            workspace.normalized_symmetric.data(), n,
            workspace.log_normalized.data(), workspace.scratch_matrix,
            workspace.scratch_vectors, workspace.log_values,
            workspace.log_vectors)) {
      return Status::NotPositiveDefinite;
    }

    const long double sample_weight = static_cast<long double>(weight);
    for (std::size_t index = 0; index < n * n; ++index) {
      const long double log_value =
          static_cast<long double>(workspace.log_normalized[index]);
      accumulated_log[index] += sample_weight * log_value;
      objective += sample_weight * log_value * log_value;
    }
  }

  if (weight_sum <= 0.0L) {
    return Status::InvalidWeight;
  }
  return Status::Ok;
}

Status airm_objective_at(
    const double* center,
    const double* const* matrices,
    std::size_t matrix_count,
    const double* weights,
    std::size_t n,
    AirmWorkspace& workspace,
    long double& objective) {
  std::vector<long double> unused_log(n * n, 0.0L);
  return airm_gradient_and_objective(
      center, matrices, matrix_count, weights, n, 1.0L, workspace,
      unused_log, objective);
}

}  // namespace

Status congruence_transform(
    std::span<const double> x,
    std::span<const double> transform,
    std::size_t dimension,
    std::span<double> y) {
  if (dimension == 0 || x.size() != dimension * dimension ||
      transform.size() != dimension * dimension ||
      y.size() != dimension * dimension) {
    return Status::InvalidDimension;
  }
  if (!detail::all_finite(x.data(), x.size()) ||
      !detail::all_finite(transform.data(), transform.size())) {
    return Status::NonFiniteInput;
  }
  std::vector<double> scratch;
  detail::congruence_multiply(x.data(), transform.data(), dimension, y.data(),
                              scratch);
  return detail::all_finite(y.data(), y.size()) ? Status::Ok
                                                : Status::NumericalFailure;
}

Status symmetric_inverse(
    std::span<const double> x,
    std::size_t dimension,
    std::span<double> y) {
  if (dimension == 0 || x.size() != dimension * dimension ||
      y.size() != dimension * dimension) {
    return Status::InvalidDimension;
  }
  if (!detail::all_finite(x.data(), x.size())) {
    return Status::NonFiniteInput;
  }
  std::vector<double> scratch_matrix;
  std::vector<double> scratch_vectors;
  std::vector<double> values;
  std::vector<double> vectors;
  const bool ok = detail::symmetric_matrix_inverse(
      x.data(), dimension, y.data(), scratch_matrix, scratch_vectors, values,
      vectors);
  if (!ok) {
    for (double value : values) {
      if (!(value > 0.0)) {
        return Status::NotPositiveDefinite;
      }
    }
    return Status::NumericalFailure;
  }
  return Status::Ok;
}

Status compute_affine_invariant(
    const double* const* matrices,
    std::size_t matrix_count,
    const double* weights,
    std::size_t dimension,
    AffineInvariantResult& result,
    int max_iterations,
    double tolerance) {
  if (matrices == nullptr || matrix_count == 0 || dimension == 0 ||
      max_iterations <= 0 || !std::isfinite(tolerance) || tolerance <= 0.0) {
    return Status::InvalidArgument;
  }

  long double weight_sum = 0.0L;
  for (std::size_t i = 0; i < matrix_count; ++i) {
    if (matrices[i] == nullptr) {
      return Status::InvalidArgument;
    }
    const double weight = weights == nullptr ? 1.0 : weights[i];
    if (!std::isfinite(weight) || weight <= 0.0) {
      return Status::InvalidWeight;
    }
    if (!detail::all_finite(matrices[i], dimension * dimension)) {
      return Status::NonFiniteInput;
    }
    weight_sum += static_cast<long double>(weight);
  }

  AirmWorkspace workspace;
  workspace.normalized.resize(dimension * dimension);
  workspace.normalized_symmetric.resize(dimension * dimension);
  workspace.log_normalized.resize(dimension * dimension);
  workspace.scaled_log.resize(dimension * dimension);
  workspace.exp_log.resize(dimension * dimension);
  workspace.product.resize(dimension * dimension);
  workspace.candidate.resize(dimension * dimension);
  workspace.candidate_center.resize(dimension * dimension);
  workspace.current_sqrt.resize(dimension * dimension);

  std::vector<double> mean(dimension * dimension, 0.0);
  for (std::size_t i = 0; i < dimension; ++i) {
    mean[i * dimension + i] = 1.0;
  }
  std::vector<long double> accumulated_log(dimension * dimension);
  std::vector<double> best_candidate(dimension * dimension);

  int iterations = 0;
  long double stationarity =
      std::numeric_limits<long double>::infinity();
  bool converged = false;

  for (int iteration = 0; iteration < max_iterations; ++iteration) {
    iterations = iteration + 1;
    long double objective = 0.0L;
    Status status = airm_gradient_and_objective(
        mean.data(), matrices, matrix_count, weights, dimension, weight_sum,
        workspace, accumulated_log, objective);
    if (status != Status::Ok) {
      return status;
    }

    long double gradient_square = 0.0L;
    for (std::size_t index = 0; index < dimension * dimension; ++index) {
      const long double gradient = accumulated_log[index] / weight_sum;
      gradient_square += gradient * gradient;
      workspace.scaled_log[index] = static_cast<double>(gradient);
    }
    stationarity = std::sqrt(gradient_square);
    if (stationarity <= static_cast<long double>(tolerance)) {
      converged = true;
      break;
    }
    workspace.current_sqrt = workspace.sqrt_mean;

    double step = 1.0;
    bool accepted = false;
    long double candidate_objective = 0.0L;
    long double best_candidate_objective =
        std::numeric_limits<long double>::infinity();
    for (int trial = 0; trial < 16; ++trial) {
      for (std::size_t index = 0; index < dimension * dimension; ++index) {
        workspace.scaled_log[index] = static_cast<double>(
            (accumulated_log[index] / weight_sum) *
            static_cast<long double>(step));
      }
      if (!detail::symmetric_matrix_exp(
              workspace.scaled_log.data(), dimension,
              workspace.exp_log.data(), workspace.scratch_matrix,
              workspace.scratch_vectors, workspace.eigen_values,
              workspace.eigen_vectors)) {
        return Status::NumericalFailure;
      }
      multiply_matrices(workspace.current_sqrt.data(),
                        workspace.exp_log.data(), dimension,
                        workspace.product);
      multiply_matrices(workspace.product.data(),
                        workspace.current_sqrt.data(), dimension,
                        workspace.candidate);
      detail::symmetrize_copy(workspace.candidate.data(),
                              workspace.candidate_center.data(),
                              dimension);

      Status objective_status = airm_objective_at(
          workspace.candidate_center.data(), matrices, matrix_count, weights,
          dimension, workspace, candidate_objective);
      if (objective_status != Status::Ok) {
        return objective_status;
      }
      if (candidate_objective < best_candidate_objective) {
        best_candidate_objective = candidate_objective;
        best_candidate = workspace.candidate_center;
      }

      const long double armijo_slope =
          -2.0L * weight_sum * gradient_square;
      const long double armijo_threshold =
          objective + 1.0e-4L * static_cast<long double>(step) *
                         armijo_slope;
      const long double numerical_floor =
          1.0e-18L * std::max(1.0L, objective);
      if (candidate_objective <= armijo_threshold + numerical_floor) {
        accepted = true;
        mean = workspace.candidate_center;
        break;
      }
      step *= 0.5;
    }

    if (!accepted) {
      mean = best_candidate;
    }

    if (!detail::all_finite(mean.data(), dimension * dimension)) {
      return Status::NumericalFailure;
    }
  }

  if (!converged) {
    result.iterations = iterations;
    result.stationarity = stationarity;
    return Status::NumericalFailure;
  }

  long double dispersion_sum = 0.0L;
  Status dispersion_status = airm_objective_at(
      mean.data(), matrices, matrix_count, weights, dimension, workspace,
      dispersion_sum);
  if (dispersion_status != Status::Ok) {
    return dispersion_status;
  }

  std::vector<double> logged_mean(dimension * dimension);
  std::vector<double> regularized_mean(dimension * dimension);
  if (!detail::symmetric_matrix_log(
          mean.data(), dimension, logged_mean.data(),
          workspace.scratch_matrix, workspace.scratch_vectors,
          workspace.eigen_values, workspace.eigen_vectors) ||
      !detail::symmetric_matrix_exp(
          logged_mean.data(), dimension, regularized_mean.data(),
          workspace.scratch_matrix, workspace.scratch_vectors,
          workspace.eigen_values, workspace.eigen_vectors)) {
    return Status::NumericalFailure;
  }

  result.dimension = dimension;
  result.count = matrix_count;
  result.weight_sum = weight_sum;
  result.mean = std::move(regularized_mean);
  result.dispersion_sum = dispersion_sum;
  result.dispersion = dispersion_sum / weight_sum;
  result.iterations = iterations;
  result.stationarity = stationarity;
  return Status::Ok;
}

}  // namespace gsb::tensor_stats
