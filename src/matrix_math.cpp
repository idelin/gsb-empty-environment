#include "matrix_math.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numeric>

namespace gsb::tensor_stats::detail {

bool all_finite(const double* values, std::size_t count) noexcept {
  for (std::size_t i = 0; i < count; ++i) {
    if (!std::isfinite(values[i])) {
      return false;
    }
  }
  return true;
}

void symmetrize_copy(const double* input, double* output, std::size_t n) noexcept {
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t j = 0; j < n; ++j) {
      const double left = input[i * n + j];
      const double right = input[j * n + i];
      output[i * n + j] = 0.5 * (left + right);
    }
  }
}

bool jacobi_eigen(
    const double* matrix,
    std::size_t n,
    std::vector<double>& scratch_matrix,
    std::vector<double>& scratch_vectors,
    std::vector<double>& values,
    std::vector<double>& eigenvectors,
    int max_sweeps,
    int* sweeps_used) {
  if (n == 0 || matrix == nullptr || max_sweeps <= 0) {
    return false;
  }
  if (!all_finite(matrix, n * n)) {
    return false;
  }

  scratch_matrix.assign(matrix, matrix + n * n);
  scratch_vectors.assign(n * n, 0.0);
  for (std::size_t i = 0; i < n; ++i) {
    scratch_vectors[i * n + i] = 1.0;
  }

  auto& a = scratch_matrix;
  auto& v = scratch_vectors;
  if (sweeps_used != nullptr) {
    *sweeps_used = max_sweeps;
  }

  for (int sweep = 0; sweep < max_sweeps; ++sweep) {
    long double off_square = 0.0L;
    long double diagonal_square = 0.0L;
    for (std::size_t i = 0; i < n; ++i) {
      const long double diagonal = static_cast<long double>(a[i * n + i]);
      diagonal_square += diagonal * diagonal;
      for (std::size_t j = i + 1; j < n; ++j) {
        const long double off = static_cast<long double>(a[i * n + j]);
        off_square += off * off;
      }
    }

    const long double scale_square =
        std::max(1.0L, diagonal_square + 2.0L * off_square);
    if (off_square <= 1.0e-28L * scale_square) {
      if (sweeps_used != nullptr) {
        *sweeps_used = sweep + 1;
      }
      break;
    }

    bool rotated = false;
    for (std::size_t p = 0; p < n; ++p) {
      for (std::size_t q = p + 1; q < n; ++q) {
        const double apq = a[p * n + q];
        if (apq == 0.0) {
          continue;
        }

        const double app = a[p * n + p];
        const double aqq = a[q * n + q];
        const double tau = (aqq - app) / (2.0 * apq);
        double tangent;
        if (tau == 0.0) {
          tangent = 1.0;
        } else {
          const double abs_tau = std::abs(tau);
          tangent = std::copysign(
              1.0 / (abs_tau + std::sqrt(1.0 + tau * tau)), tau);
        }

        const double cosine = 1.0 / std::sqrt(1.0 + tangent * tangent);
        const double sine = tangent * cosine;
        const double c2 = cosine * cosine;
        const double s2 = sine * sine;
        const double cs = cosine * sine;

        const double new_app = app * c2 + aqq * s2 - 2.0 * apq * cs;
        const double new_aqq = app * s2 + aqq * c2 + 2.0 * apq * cs;

        for (std::size_t k = 0; k < n; ++k) {
          if (k == p || k == q) {
            continue;
          }
          const double akp = a[k * n + p];
          const double akq = a[k * n + q];
          const double new_kp = cosine * akp - sine * akq;
          const double new_kq = sine * akp + cosine * akq;
          a[k * n + p] = new_kp;
          a[p * n + k] = new_kp;
          a[k * n + q] = new_kq;
          a[q * n + k] = new_kq;
        }

        a[p * n + p] = new_app;
        a[q * n + q] = new_aqq;
        a[p * n + q] = 0.0;
        a[q * n + p] = 0.0;

        for (std::size_t k = 0; k < n; ++k) {
          const double vkp = v[k * n + p];
          const double vkq = v[k * n + q];
          v[k * n + p] = cosine * vkp - sine * vkq;
          v[k * n + q] = sine * vkp + cosine * vkq;
        }
        rotated = true;
      }
    }
    if (!rotated) {
      if (sweeps_used != nullptr) {
        *sweeps_used = sweep + 1;
      }
      break;
    }
  }

  std::vector<std::size_t> order(n);
  std::iota(order.begin(), order.end(), std::size_t{0});
  std::sort(order.begin(), order.end(), [&](std::size_t lhs, std::size_t rhs) {
    return a[lhs * n + lhs] < a[rhs * n + rhs];
  });

  values.resize(n);
  eigenvectors.resize(n * n);
  for (std::size_t k = 0; k < n; ++k) {
    const std::size_t source = order[k];
    values[k] = a[source * n + source];
    for (std::size_t row = 0; row < n; ++row) {
      eigenvectors[row * n + k] = v[row * n + source];
    }
  }

  return all_finite(values.data(), n) &&
         all_finite(eigenvectors.data(), n * n);
}

namespace {

void reconstruct_symmetric_spectral(
    const double* values,
    const double* vectors,
    std::size_t n,
    double* output,
    bool logarithm,
    bool exponential) {
  std::fill(output, output + n * n, 0.0);
  for (std::size_t k = 0; k < n; ++k) {
    double spectral_value = values[k];
    if (logarithm) {
      spectral_value = std::log(spectral_value);
    } else if (exponential) {
      spectral_value = std::exp(spectral_value);
    } else {
      spectral_value = 1.0 / spectral_value;
    }

    for (std::size_t i = 0; i < n; ++i) {
      const double left = vectors[i * n + k] * spectral_value;
      for (std::size_t j = 0; j < n; ++j) {
        output[i * n + j] += left * vectors[j * n + k];
      }
    }
  }

  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t j = i + 1; j < n; ++j) {
      const double symmetric =
          0.5 * (output[i * n + j] + output[j * n + i]);
      output[i * n + j] = symmetric;
      output[j * n + i] = symmetric;
    }
  }
}

}  // namespace

bool symmetric_matrix_log(
    const double* matrix,
    std::size_t n,
    double* output,
    std::vector<double>& scratch_matrix,
    std::vector<double>& scratch_vectors,
    std::vector<double>& values,
    std::vector<double>& eigenvectors) {
  if (output == nullptr ||
      !jacobi_eigen(matrix, n, scratch_matrix, scratch_vectors, values,
                    eigenvectors)) {
    return false;
  }
  for (double eigenvalue : values) {
    if (!(eigenvalue > 0.0) || !std::isfinite(eigenvalue)) {
      return false;
    }
  }
  reconstruct_symmetric_spectral(values.data(), eigenvectors.data(), n, output,
                                 true, false);
  return all_finite(output, n * n);
}

bool symmetric_matrix_exp(
    const double* logarithm,
    std::size_t n,
    double* output,
    std::vector<double>& scratch_matrix,
    std::vector<double>& scratch_vectors,
    std::vector<double>& values,
    std::vector<double>& eigenvectors) {
  if (output == nullptr ||
      !jacobi_eigen(logarithm, n, scratch_matrix, scratch_vectors, values,
                    eigenvectors)) {
    return false;
  }
  for (double logarithm_value : values) {
    if (!std::isfinite(logarithm_value) || logarithm_value > 709.7822265512317) {
      return false;
    }
  }
  reconstruct_symmetric_spectral(values.data(), eigenvectors.data(), n, output,
                                 false, true);
  return all_finite(output, n * n);
}

bool symmetric_matrix_inverse(
    const double* matrix,
    std::size_t n,
    double* output,
    std::vector<double>& scratch_matrix,
    std::vector<double>& scratch_vectors,
    std::vector<double>& values,
    std::vector<double>& eigenvectors) {
  if (output == nullptr ||
      !jacobi_eigen(matrix, n, scratch_matrix, scratch_vectors, values,
                    eigenvectors)) {
    return false;
  }
  for (double eigenvalue : values) {
    if (!(eigenvalue > 0.0) || !std::isfinite(eigenvalue)) {
      return false;
    }
  }
  reconstruct_symmetric_spectral(values.data(), eigenvectors.data(), n, output,
                                 false, false);
  return all_finite(output, n * n);
}

void congruence_multiply(
    const double* x,
    const double* a,
    std::size_t n,
    double* y,
    std::vector<double>& scratch) {
  scratch.assign(n * n, 0.0);
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t k = 0; k < n; ++k) {
      const double xik = x[i * n + k];
      for (std::size_t j = 0; j < n; ++j) {
        scratch[i * n + j] += xik * a[k * n + j];
      }
    }
  }
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t j = 0; j < n; ++j) {
      double value = 0.0;
      for (std::size_t k = 0; k < n; ++k) {
        value += a[k * n + i] * scratch[k * n + j];
      }
      y[i * n + j] = value;
    }
  }
}

}  // namespace gsb::tensor_stats::detail
