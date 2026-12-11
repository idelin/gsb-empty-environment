#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace gsb::tensor_stats::detail {

struct FixedQrDiagnostics {
  int householder_steps = 0;
  int ql_sweeps = 0;
  int rotations = 0;
};

inline double qr_pythagoras(double first, double second) {
  const double abs_first = std::abs(first);
  const double abs_second = std::abs(second);
  if (abs_first > abs_second) {
    const double ratio = abs_second / abs_first;
    return abs_first * std::sqrt(1.0 + ratio * ratio);
  }
  if (abs_second == 0.0) {
    return 0.0;
  }
  const double ratio = abs_first / abs_second;
  return abs_second * std::sqrt(1.0 + ratio * ratio);
}

/// Fast symmetric matrix logarithm for a compile-time fixed dimension.
/// Uses Householder tridiagonalization followed by implicit-shift QL.
template <std::size_t N>
bool fixed_qr_eigen(const double* input, double* diagonal,
                    double* eigenvectors,
                    FixedQrDiagnostics* diagnostics = nullptr) {
  double matrix[N * N];
  double offdiagonal[N] = {};

  for (std::size_t i = 0; i < N * N; ++i) matrix[i] = input[i];
  for (std::size_t i = 0; i < N * N; ++i) eigenvectors[i] = 0.0;
  for (std::size_t i = 0; i < N; ++i) {
    eigenvectors[i * N + i] = 1.0;
  }

  for (std::size_t k = 0; k + 1 < N; ++k) {
    if (diagnostics != nullptr) ++diagnostics->householder_steps;
    const std::size_t start = k + 1;
    const std::size_t size = N - start;

    double column_square = 0.0;
    for (std::size_t i = 0; i < size; ++i) {
      const double value = matrix[(start + i) * N + k];
      column_square += value * value;
    }
    const double norm = std::sqrt(column_square);
    if (norm < 1.0e-300) {
      offdiagonal[k] = matrix[k * N + start];
      continue;
    }

    const double first = matrix[start * N + k];
    const double alpha = first >= 0.0 ? -norm : norm;
    double householder[N] = {};
    householder[0] = first - alpha;
    for (std::size_t i = 1; i < size; ++i) {
      householder[i] = matrix[(start + i) * N + k];
    }

    double householder_square = 0.0;
    for (std::size_t i = 0; i < size; ++i) {
      householder_square += householder[i] * householder[i];
    }
    const double householder_norm = std::sqrt(householder_square);
    for (std::size_t i = 0; i < size; ++i) {
      householder[i] /= householder_norm;
    }

    offdiagonal[k] = alpha;

    double work[N] = {};
    for (std::size_t i = 0; i < size; ++i) {
      double sum = 0.0;
      for (std::size_t j = 0; j < size; ++j) {
        sum += matrix[(start + i) * N + (start + j)] * householder[j];
      }
      work[i] = sum;
    }

    double beta = 0.0;
    for (std::size_t i = 0; i < size; ++i) {
      beta += householder[i] * work[i];
    }

    for (std::size_t i = 0; i < size; ++i) {
      for (std::size_t j = 0; j < size; ++j) {
        const double correction =
            2.0 * (work[i] * householder[j] +
                   householder[i] * work[j] -
                   2.0 * beta * householder[i] * householder[j]);
        matrix[(start + i) * N + (start + j)] -= correction;
      }
    }

    matrix[start * N + k] = alpha;
    matrix[k * N + start] = alpha;
    for (std::size_t i = 1; i < size; ++i) {
      matrix[(start + i) * N + k] = 0.0;
      matrix[k * N + (start + i)] = 0.0;
    }

    double q_work[N] = {};
    for (std::size_t row = 0; row < N; ++row) {
      double sum = 0.0;
      for (std::size_t j = 0; j < size; ++j) {
        sum += eigenvectors[row * N + (start + j)] * householder[j];
      }
      q_work[row] = sum;
    }
    for (std::size_t row = 0; row < N; ++row) {
      for (std::size_t j = 0; j < size; ++j) {
        eigenvectors[row * N + (start + j)] -=
            2.0 * q_work[row] * householder[j];
      }
    }
  }

  for (std::size_t i = 0; i < N; ++i) {
    diagonal[i] = matrix[i * N + i];
  }
  offdiagonal[N - 1] = 0.0;

  double tqli_vectors[N * N];
  for (std::size_t row = 0; row < N; ++row) {
    for (std::size_t column = 0; column < N; ++column) {
      tqli_vectors[column * N + row] =
          eigenvectors[row * N + column];
    }
  }

  for (int left = 0; left < static_cast<int>(N); ++left) {
    int iteration = 0;
    for (;;) {
      int split = static_cast<int>(N) - 1;
      for (int candidate = left; candidate < static_cast<int>(N) - 1;
           ++candidate) {
        const double diagonal_sum =
            std::abs(diagonal[candidate]) +
            std::abs(diagonal[candidate + 1]);
        if (std::abs(offdiagonal[candidate]) + diagonal_sum ==
            diagonal_sum) {
          split = candidate;
          break;
        }
      }

      if (split == left) {
        break;
      }
      if (++iteration > 40) {
        return false;
      }
      if (diagnostics != nullptr) ++diagnostics->ql_sweeps;

      double shift =
          (diagonal[left + 1] - diagonal[left]) /
          (2.0 * offdiagonal[left]);
      double radius = qr_pythagoras(shift, 1.0);
      if (shift >= 0.0) {
        shift = diagonal[split] - diagonal[left] +
                offdiagonal[left] / (shift + radius);
      } else {
        shift = diagonal[split] - diagonal[left] +
                offdiagonal[left] / (shift - radius);
      }

      double cosine = 1.0;
      double sine = 1.0;
      double previous_p = 0.0;
      for (int i = split - 1; i >= left; --i) {
        const double f = sine * offdiagonal[i];
        const double b = cosine * offdiagonal[i];
        radius = qr_pythagoras(f, shift);
        offdiagonal[i + 1] = radius;
        if (radius == 0.0) {
          diagonal[i + 1] -= previous_p;
          offdiagonal[split] = 0.0;
          break;
        }
        sine = f / radius;
        cosine = shift / radius;
        shift = diagonal[i + 1] - previous_p;
        radius = (diagonal[i] - shift) * sine + 2.0 * b * cosine;
        previous_p = sine * radius;
        diagonal[i + 1] = shift + previous_p;
        shift = cosine * radius - b;

        const std::size_t column = static_cast<std::size_t>(i);
        const std::size_t next_column = column + 1;
        double* current_column = tqli_vectors + column * N;
        double* next_column_storage = tqli_vectors + next_column * N;
        for (std::size_t row = 0; row < N; ++row) {
          const double old_current = current_column[row];
          const double old_next = next_column_storage[row];
          current_column[row] =
              cosine * old_current - sine * old_next;
          next_column_storage[row] =
              sine * old_current + cosine * old_next;
        }
        if (diagnostics != nullptr) ++diagnostics->rotations;
      }
      diagonal[left] -= previous_p;
      offdiagonal[left] = shift;
      offdiagonal[split] = 0.0;
    }
  }

  for (std::size_t row = 0; row < N; ++row) {
    for (std::size_t column = 0; column < N; ++column) {
      eigenvectors[row * N + column] =
          tqli_vectors[column * N + row];
    }
  }

  for (std::size_t k = 0; k < N; ++k) {
    if (!(diagonal[k] > 0.0) || !std::isfinite(diagonal[k])) {
      return false;
    }
  }
  return true;
}

template <std::size_t N>
bool fixed_log_from_qr(const double* diagonal, const double* eigenvectors,
                       double* output) {
  for (std::size_t k = 0; k < N; ++k) {
    if (!(diagonal[k] > 0.0) || !std::isfinite(diagonal[k])) {
      return false;
    }
  }

  for (std::size_t i = 0; i < N * N; ++i) {
    output[i] = 0.0;
  }
  for (std::size_t k = 0; k < N; ++k) {
    const double log_eigenvalue = std::log(diagonal[k]);
    for (std::size_t i = 0; i < N; ++i) {
      const double left_value =
          eigenvectors[i * N + k] * log_eigenvalue;
      for (std::size_t j = 0; j < N; ++j) {
        output[i * N + j] +=
            left_value * eigenvectors[j * N + k];
      }
    }
  }

  for (std::size_t i = 0; i < N; ++i) {
    for (std::size_t j = i + 1; j < N; ++j) {
      const double symmetric =
          0.5 * (output[i * N + j] + output[j * N + i]);
      output[i * N + j] = symmetric;
      output[j * N + i] = symmetric;
    }
  }

  for (std::size_t i = 0; i < N * N; ++i) {
    if (!std::isfinite(output[i])) {
      return false;
    }
  }
  return true;
}

template <std::size_t N>
bool fixed_symmetric_log_qr(const double* input, double* output,
                            FixedQrDiagnostics* diagnostics = nullptr) {
  double diagonal[N];
  double eigenvectors[N * N];
  if (!fixed_qr_eigen<N>(input, diagonal, eigenvectors, diagnostics)) {
    return false;
  }
  return fixed_log_from_qr<N>(diagonal, eigenvectors, output);
}

}  // namespace gsb::tensor_stats::detail
