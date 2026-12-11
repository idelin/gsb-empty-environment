#include "dense_linalg.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <utility>

namespace gseigs::detail {
namespace {

struct Rotation {
  double cosine = 1.0;
  Complex sine = 0.0;
  Complex result = 0.0;
};

Rotation make_givens(Complex a, Complex b) {
  Rotation rotation;
  const double a_abs = std::abs(a);
  const double b_abs = std::abs(b);
  if (b_abs == 0.0) {
    rotation.cosine = 1.0;
    rotation.sine = 0.0;
    rotation.result = a;
    return rotation;
  }
  if (a_abs == 0.0) {
    rotation.cosine = 0.0;
    rotation.sine = std::conj(b) / b_abs;
    rotation.result = Complex(b_abs, 0.0);
    return rotation;
  }
  const double norm = std::hypot(a_abs, b_abs);
  const Complex phase = a / a_abs;
  rotation.cosine = a_abs / norm;
  rotation.sine = phase * std::conj(b) / norm;
  rotation.result = phase * norm;
  return rotation;
}

void explicit_qr_step(std::vector<Complex>& matrix, std::size_t n,
                      std::size_t lo, std::size_t hi, Complex shift) {
  const std::size_t m = hi - lo + 1;
  std::vector<Complex> block(m * m);
  for (std::size_t row = 0; row < m; ++row) {
    for (std::size_t column = 0; column < m; ++column) {
      block[row * m + column] = matrix[(lo + row) * n + lo + column];
    }
    block[row * m + row] -= shift;
  }

  struct AppliedRotation {
    std::size_t column = 0;
    Rotation rotation;
  };
  std::vector<AppliedRotation> rotations;
  rotations.reserve(m);

  for (std::size_t column = 0; column + 1 < m; ++column) {
    const Complex top = block[column * m + column];
    const Complex bottom = block[(column + 1) * m + column];
    if (top == Complex{} && bottom == Complex{}) {
      continue;
    }
    const Rotation rotation = make_givens(top, bottom);
    for (std::size_t j = column; j < m; ++j) {
      const Complex first = block[column * m + j];
      const Complex second = block[(column + 1) * m + j];
      block[column * m + j] =
          rotation.cosine * first + rotation.sine * second;
      block[(column + 1) * m + j] =
          -std::conj(rotation.sine) * first + rotation.cosine * second;
    }
    rotations.push_back({column, rotation});
  }

  for (const AppliedRotation& applied : rotations) {
    const std::size_t column = applied.column;
    const Rotation& rotation = applied.rotation;
    for (std::size_t row = 0; row < m; ++row) {
      const Complex first = block[row * m + column];
      const Complex second = block[row * m + column + 1];
      block[row * m + column] =
          rotation.cosine * first + std::conj(rotation.sine) * second;
      block[row * m + column + 1] =
          -rotation.sine * first + rotation.cosine * second;
    }
  }

  for (std::size_t row = 0; row < m; ++row) {
    for (std::size_t column = 0; column < m; ++column) {
      Complex value = block[row * m + column];
      if (row == column) {
        value += shift;
      }
      if (row > column + 1) {
        value = 0.0;
      }
      matrix[(lo + row) * n + lo + column] = value;
    }
  }
}

bool hessenberg_reduce(std::vector<Complex>& matrix, std::size_t n) {
  if (n < 3) {
    return true;
  }
  std::vector<Complex> v(n);
  for (std::size_t k = 0; k + 2 < n; ++k) {
    double norm = 0.0;
    for (std::size_t row = k + 1; row < n; ++row) {
      norm = std::hypot(norm, std::abs(matrix[row * n + k]));
    }
    if (norm == 0.0) {
      continue;
    }
    const Complex first = matrix[(k + 1) * n + k];
    const Complex phase = std::abs(first) > 0.0 ? first / std::abs(first)
                                                : Complex(1.0, 0.0);
    const Complex alpha = -phase * norm;
    for (std::size_t row = k + 1; row < n; ++row) {
      v[row] = matrix[row * n + k];
    }
    v[k + 1] -= alpha;
    double v_norm_squared = 0.0;
    for (std::size_t row = k + 1; row < n; ++row) {
      v_norm_squared += std::norm(v[row]);
    }
    if (v_norm_squared == 0.0) {
      continue;
    }
    const double tau = 2.0 / v_norm_squared;

    for (std::size_t column = k; column < n; ++column) {
      Complex dot = 0.0;
      for (std::size_t row = k + 1; row < n; ++row) {
        dot += std::conj(v[row]) * matrix[row * n + column];
      }
      dot *= tau;
      for (std::size_t row = k + 1; row < n; ++row) {
        matrix[row * n + column] -= v[row] * dot;
      }
    }
    for (std::size_t row = 0; row < n; ++row) {
      Complex dot = 0.0;
      for (std::size_t column = k + 1; column < n; ++column) {
        dot += matrix[row * n + column] * v[column];
      }
      dot *= tau;
      for (std::size_t column = k + 1; column < n; ++column) {
        matrix[row * n + column] -= dot * std::conj(v[column]);
      }
    }
  }
  return true;
}

std::pair<Complex, Complex> eigenvalues_2x2(Complex a, Complex b, Complex c,
                                            Complex d) {
  const Complex middle = (a + d) * 0.5;
  const Complex delta = std::sqrt(middle * middle - a * d + b * c);
  return {middle + delta, middle - delta};
}

bool quadratic_shift(const std::vector<Complex>& matrix, std::size_t n,
                     std::size_t hi, Complex& shift) {
  const Complex a = matrix[(hi - 1) * n + hi - 1];
  const Complex b = matrix[(hi - 1) * n + hi];
  const Complex c = matrix[hi * n + hi - 1];
  const Complex d = matrix[hi * n + hi];
  const auto roots = eigenvalues_2x2(a, b, c, d);
  const double distance_first = std::abs(roots.first - d);
  const double distance_second = std::abs(roots.second - d);
  shift = distance_first <= distance_second ? roots.first : roots.second;
  return std::isfinite(shift.real()) && std::isfinite(shift.imag());
}

}  // namespace

bool dense_eigenvalues(std::vector<Complex> matrix, std::size_t n,
                       std::vector<Complex>& eigenvalues) {
  eigenvalues.clear();
  eigenvalues.reserve(n);
  if (n == 0) {
    return true;
  }
  if (matrix.size() != n * n) {
    return false;
  }
  if (!hessenberg_reduce(matrix, n)) {
    return false;
  }

  const double eps = std::numeric_limits<double>::epsilon();
  std::ptrdiff_t hi = static_cast<std::ptrdiff_t>(n) - 1;
  std::size_t iterations = 0;
  const std::size_t iteration_limit = 200 * n + 2000;

  while (hi >= 0) {
    if (hi == 0) {
      eigenvalues.push_back(matrix[0]);
      break;
    }
    std::ptrdiff_t lo = hi;
    while (lo > 0) {
      const double diagonal =
          std::abs(matrix[static_cast<std::size_t>(lo - 1) * n +
                         static_cast<std::size_t>(lo - 1)]) +
          std::abs(matrix[static_cast<std::size_t>(lo) * n +
                         static_cast<std::size_t>(lo)]);
      const double subdiagonal =
          std::abs(matrix[static_cast<std::size_t>(lo) * n +
                         static_cast<std::size_t>(lo - 1)]);
      if (subdiagonal <= 32.0 * eps * std::max(diagonal, 1.0)) {
        matrix[static_cast<std::size_t>(lo) * n +
               static_cast<std::size_t>(lo - 1)] = 0.0;
        break;
      }
      --lo;
    }

    if (lo == hi) {
      eigenvalues.push_back(matrix[static_cast<std::size_t>(hi) * n +
                                   static_cast<std::size_t>(hi)]);
      --hi;
      continue;
    }
    if (lo + 1 == hi) {
      const auto roots = eigenvalues_2x2(
          matrix[static_cast<std::size_t>(lo) * n + static_cast<std::size_t>(lo)],
          matrix[static_cast<std::size_t>(lo) * n +
                 static_cast<std::size_t>(hi)],
          matrix[static_cast<std::size_t>(hi) * n +
                 static_cast<std::size_t>(lo)],
          matrix[static_cast<std::size_t>(hi) * n +
                 static_cast<std::size_t>(hi)]);
      eigenvalues.push_back(roots.first);
      eigenvalues.push_back(roots.second);
      hi -= 2;
      continue;
    }

    if (++iterations > iteration_limit) {
      return false;
    }
    Complex shift{};
    if (!quadratic_shift(matrix, n, static_cast<std::size_t>(hi), shift) ||
        !std::isfinite(shift.real()) || !std::isfinite(shift.imag())) {
      shift = matrix[static_cast<std::size_t>(hi) * n +
                     static_cast<std::size_t>(hi)];
    }
    if ((iterations % 37) == 0) {
      const Complex subdiagonal =
          matrix[static_cast<std::size_t>(hi) * n +
                 static_cast<std::size_t>(hi - 1)];
      shift += (0.75 + 0.25 * Complex(0.0, 1.0)) *
               std::abs(subdiagonal);
    }

    explicit_qr_step(matrix, n, static_cast<std::size_t>(lo),
                     static_cast<std::size_t>(hi), shift);
  }
  return true;
}

namespace {

bool dense_lu_factor(std::vector<Complex>& matrix, std::size_t n,
                     std::vector<std::size_t>& pivots) {
  pivots.resize(n);
  for (std::size_t column = 0; column < n; ++column) {
    std::size_t pivot = column;
    double best = std::abs(matrix[column * n + column]);
    for (std::size_t row = column + 1; row < n; ++row) {
      const double candidate = std::abs(matrix[row * n + column]);
      if (candidate > best) {
        best = candidate;
        pivot = row;
      }
    }
    if (!(best > std::numeric_limits<double>::min())) {
      return false;
    }
    pivots[column] = pivot;
    if (pivot != column) {
      for (std::size_t j = 0; j < n; ++j) {
        std::swap(matrix[column * n + j], matrix[pivot * n + j]);
      }
    }
    const Complex diagonal = matrix[column * n + column];
    for (std::size_t row = column + 1; row < n; ++row) {
      const Complex multiplier = matrix[row * n + column] / diagonal;
      matrix[row * n + column] = multiplier;
      if (multiplier == Complex{}) {
        continue;
      }
      for (std::size_t j = column + 1; j < n; ++j) {
        matrix[row * n + j] -= multiplier * matrix[column * n + j];
      }
    }
  }
  return true;
}

void dense_lu_solve(const std::vector<Complex>& lu, std::size_t n,
                    const std::vector<std::size_t>& pivots,
                    std::vector<Complex>& x) {
  for (std::size_t column = 0; column < n; ++column) {
    if (pivots[column] != column) {
      std::swap(x[column], x[pivots[column]]);
    }
    for (std::size_t row = column + 1; row < n; ++row) {
      x[row] -= lu[row * n + column] * x[column];
    }
  }
  for (std::size_t reverse = n; reverse-- > 0;) {
    for (std::size_t column = reverse + 1; column < n; ++column) {
      x[reverse] -= lu[reverse * n + column] * x[column];
    }
    x[reverse] /= lu[reverse * n + reverse];
  }
}

double frobenius_norm(const std::vector<Complex>& matrix) {
  double sum = 0.0;
  for (const Complex value : matrix) {
    sum += std::norm(value);
  }
  return std::sqrt(sum);
}

bool inverse_iteration(const std::vector<Complex>& matrix, std::size_t n,
                       Complex eigenvalue, std::size_t seed,
                       std::vector<Complex>& vector_out) {
  const double norm = frobenius_norm(matrix);
  double delta = std::max(1.0e-14 * norm, 64.0 * std::numeric_limits<double>::epsilon());
  if (!(delta > 0.0) || !std::isfinite(delta)) {
    delta = 1.0e-14;
  }

  std::vector<Complex> shifted(matrix);
  for (std::size_t i = 0; i < n; ++i) {
    shifted[i * n + i] -= eigenvalue + Complex(delta, 0.0);
  }
  std::vector<std::size_t> pivots;
  if (!dense_lu_factor(shifted, n, pivots)) {
    delta *= 100.0;
    shifted = matrix;
    for (std::size_t i = 0; i < n; ++i) {
      shifted[i * n + i] -= eigenvalue + Complex(delta, 0.0);
    }
    if (!dense_lu_factor(shifted, n, pivots)) {
      return false;
    }
  }

  std::vector<Complex> vector(n);
  const double phase = 0.6180339887498948482 * static_cast<double>(seed + 1);
  for (std::size_t i = 0; i < n; ++i) {
    const double angle = phase + static_cast<double>(i) * 1.324717957244746;
    vector[i] = Complex(std::cos(angle), std::sin(angle));
  }

  const int iterations = 6;
  for (int iteration = 0; iteration < iterations; ++iteration) {
    dense_lu_solve(shifted, n, pivots, vector);
    double vector_norm = 0.0;
    for (const Complex value : vector) {
      vector_norm += std::norm(value);
    }
    vector_norm = std::sqrt(vector_norm);
    if (!(vector_norm > std::numeric_limits<double>::min()) ||
        !std::isfinite(vector_norm)) {
      return false;
    }
    for (Complex& value : vector) {
      value /= vector_norm;
    }
  }
  vector_out = std::move(vector);
  normalize_phase(vector_out);
  return true;
}

}  // namespace

bool dense_right_eigenvector(const std::vector<Complex>& matrix, std::size_t n,
                             Complex eigenvalue, std::size_t seed,
                             std::vector<Complex>& vector) {
  return inverse_iteration(matrix, n, eigenvalue, seed, vector);
}

bool dense_left_eigenvector(const std::vector<Complex>& matrix, std::size_t n,
                            Complex eigenvalue, std::size_t seed,
                            std::vector<Complex>& vector) {
  std::vector<Complex> adjoint(n * n);
  for (std::size_t row = 0; row < n; ++row) {
    for (std::size_t column = 0; column < n; ++column) {
      adjoint[column * n + row] =
          std::conj(matrix[row * n + column]);
    }
  }
  return inverse_iteration(adjoint, n, std::conj(eigenvalue), seed, vector);
}

void normalize_phase(std::vector<Complex>& vector) {
  double norm = 0.0;
  std::size_t largest = 0;
  double largest_magnitude = 0.0;
  for (std::size_t i = 0; i < vector.size(); ++i) {
    norm += std::norm(vector[i]);
    if (std::abs(vector[i]) > largest_magnitude) {
      largest_magnitude = std::abs(vector[i]);
      largest = i;
    }
  }
  norm = std::sqrt(norm);
  if (!(norm > 0.0) || !std::isfinite(norm)) {
    return;
  }
  for (Complex& value : vector) {
    value /= norm;
  }
  if (largest_magnitude > 0.0 && std::abs(vector[largest]) > 0.0) {
    const Complex phase = vector[largest] / std::abs(vector[largest]);
    const Complex conjugate_phase = std::conj(phase);
    for (Complex& value : vector) {
      value *= conjugate_phase;
    }
  }
}

}  // namespace gseigs::detail
