#include "dense_linalg.hpp"
#include "sparse_lu.hpp"

#include "gseigs/gseigs.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <new>
#include <numeric>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace gseigs {
namespace {

template <typename T>
struct Arithmetic;

template <>
struct Arithmetic<double> {
  using type = double;
};

template <>
struct Arithmetic<Complex> {
  using type = Complex;
};

template <typename T>
T conjugate_value(const T& value) {
  return value;
}

template <>
Complex conjugate_value<Complex>(const Complex& value) {
  return std::conj(value);
}

template <typename T>
double squared_magnitude(const T& value) {
  return value * value;
}

template <>
double squared_magnitude<Complex>(const Complex& value) {
  return std::norm(value);
}

template <typename T>
Complex as_complex(const T& value) {
  return Complex(value, 0.0);
}

template <>
Complex as_complex<Complex>(const Complex& value) {
  return value;
}

template <typename T>
T inner_product(const T* lhs, const T* rhs, std::size_t n) {
  T sum{};
  for (std::size_t i = 0; i < n; ++i) {
    sum += conjugate_value(lhs[i]) * rhs[i];
  }
  return sum;
}

template <typename T>
double vector_norm(const T* vector, std::size_t n) {
  double sum = 0.0;
  for (std::size_t i = 0; i < n; ++i) {
    sum += squared_magnitude(vector[i]);
  }
  return std::sqrt(sum);
}

template <typename T>
double vector_norm(const std::vector<T>& vector) {
  return vector_norm(vector.data(), vector.size());
}

class SplitMix64 {
 public:
  explicit SplitMix64(std::uint64_t seed) : state_(seed) {}

  std::uint64_t next() {
    std::uint64_t z = (state_ += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
  }

  double uniform_signed() {
    const double value = static_cast<double>(next() >> 11) *
                         (1.0 / 9007199254740992.0);
    return 2.0 * value - 1.0;
  }

 private:
  std::uint64_t state_;
};

template <typename T>
void fill_random(std::vector<T>& vector, SplitMix64& rng);

template <>
void fill_random<double>(std::vector<double>& vector, SplitMix64& rng) {
  for (double& value : vector) {
    value = rng.uniform_signed();
  }
}

template <>
void fill_random<Complex>(std::vector<Complex>& vector, SplitMix64& rng) {
  for (Complex& value : vector) {
    value = Complex(rng.uniform_signed(), rng.uniform_signed());
  }
}

template <typename T>
bool orthogonalize(std::vector<T>& basis, std::size_t n, std::size_t count,
                   std::vector<T>& work) {
  const double original_norm = vector_norm(work);
  if (!(original_norm > 0.0)) {
    return false;
  }
  for (int pass = 0; pass < 2; ++pass) {
    for (std::size_t i = 0; i < count; ++i) {
      const T coefficient =
          inner_product(basis.data() + i * n, work.data(), n);
      for (std::size_t row = 0; row < n; ++row) {
        work[row] -= coefficient * basis[i * n + row];
      }
    }
    if (pass == 0 && vector_norm(work) > 0.7 * original_norm) {
      break;
    }
  }
  return vector_norm(work) > 1.0e-13 * std::max(1.0, original_norm);
}

template <typename T>
bool append_random_direction(std::vector<T>& basis, std::size_t n,
                             std::size_t& count, std::size_t capacity,
                             SplitMix64& rng) {
  if (count >= capacity) {
    return false;
  }
  std::vector<T> work(n);
  for (int attempt = 0; attempt < 8; ++attempt) {
    fill_random(work, rng);
    if (!orthogonalize(basis, n, count, work)) {
      continue;
    }
    const double norm = vector_norm(work);
    if (!(norm > 1.0e-12)) {
      continue;
    }
    for (std::size_t row = 0; row < n; ++row) {
      basis[count * n + row] = work[row] / norm;
    }
    ++count;
    return true;
  }
  return false;
}

double matrix_inf_norm(const SparseMatrix& matrix) {
  double result = 0.0;
  for (std::int64_t row = 0; row < matrix.rows; ++row) {
    double sum = 0.0;
    for (std::int64_t p = matrix.row_ptr[static_cast<std::size_t>(row)];
         p < matrix.row_ptr[static_cast<std::size_t>(row) + 1]; ++p) {
      sum += std::abs(matrix.values[static_cast<std::size_t>(p)]);
    }
    result = std::max(result, sum);
  }
  return result;
}

struct Candidate {
  Complex mu{};
  Complex lambda{};
  std::size_t projection_index = 0;
  double right_residual = std::numeric_limits<double>::infinity();
  double left_residual = std::numeric_limits<double>::infinity();
  std::vector<Complex> right;
  std::vector<Complex> left;
};

template <typename Scalar>
class GeneralizedSolver {
 public:
  enum class Transform {
    shifted_inverse,
    inverse_b_times_a
  };

  GeneralizedSolver(const SparseMatrix& A, const SparseMatrix& B,
                    const Options& options)
      : A_(A), B_(B), options_(options) {}

  EigenResult run() {
    EigenResult result;
    const std::size_t n = static_cast<std::size_t>(A_.rows);
    const std::size_t requested = options_.num_eigenvalues;

    if (!prepare_factorization(result)) {
      return result;
    }

    std::size_t basis_target = options_.basis_size;
    if (basis_target == 0) {
      basis_target = requested + std::max<std::size_t>(64, requested);
    }
    constexpr std::size_t memory_budget = std::size_t{320} << 20;
    const std::size_t output_bytes =
        requested * n * sizeof(Complex) *
        (options_.compute_left ? std::size_t{2} : std::size_t{1});
    if (output_bytes < memory_budget) {
      const std::size_t vector_bytes = std::max<std::size_t>(1, sizeof(Scalar) * n);
      const std::size_t maximum_basis =
          std::max<std::size_t>(requested + 1,
                                (memory_budget - output_bytes) / vector_bytes);
      basis_target = std::min(basis_target, maximum_basis);
    }
    basis_target = std::max(basis_target, requested + 1);
    basis_target = std::min(basis_target, n);
    info_.basis_dimension = basis_target;

    std::size_t block = std::min(options_.block_size, basis_target);
    block = std::max<std::size_t>(1, block);
    const std::size_t retain = std::min(basis_target, requested);
    const std::size_t work_count =
        options_.target == Target::largest_magnitude &&
                transform_ == Transform::shifted_inverse
            ? basis_target
            : retain;

    std::vector<Scalar> basis(n * basis_target, Scalar{});
    std::size_t basis_count = 0;
    SplitMix64 rng(0x6a09e667f3bcc909ULL);
    for (std::size_t i = 0; i < block; ++i) {
      if (!append_random_direction(basis, n, basis_count, basis_target, rng)) {
        break;
      }
    }
    if (basis_count == 0) {
      result.status = Status::numerical_failure;
      result.message = "failed to create an initial Krylov block";
      return result;
    }

    std::vector<Candidate> candidates;
    double best_residual = std::numeric_limits<double>::infinity();
    bool converged = false;
    std::size_t frontier_start = 0;

    for (std::size_t restart = 0; restart < options_.max_restarts; ++restart) {
      info_.restarts = restart + 1;
      std::vector<Complex> projected;
      if (!build_projection(basis, n, basis_count, basis_target, frontier_start,
                            projected, rng, result)) {
        return result;
      }
      if (basis_count < requested) {
        result.status = Status::not_converged;
        result.message = "Krylov space is too small to contain the requested modes";
        return result;
      }

      std::vector<Complex> eigenvalues;
      if (!detail::dense_eigenvalues(projected, basis_count, eigenvalues)) {
        result.status = Status::numerical_failure;
        result.message = "projected eigenvalue iteration failed";
        return result;
      }

      std::vector<std::size_t> order(eigenvalues.size());
      std::iota(order.begin(), order.end(), 0);
      std::sort(order.begin(), order.end(), [&](std::size_t lhs, std::size_t rhs) {
        return std::abs(eigenvalues[lhs]) > std::abs(eigenvalues[rhs]);
      });

      double mu_scale = 0.0;
      for (const Complex value : eigenvalues) {
        mu_scale = std::max(mu_scale, std::abs(value));
      }
      if (!(mu_scale > 0.0) || !std::isfinite(mu_scale)) {
        result.status = Status::numerical_failure;
        result.message = "shift-invert operator has no usable spectral scale";
        return result;
      }

      candidates.clear();
      candidates.reserve(work_count);
      std::size_t inspected = 0;
      for (std::size_t position = 0;
           position < order.size() && candidates.size() < work_count;
           ++position) {
        const std::size_t index = order[position];
        const Complex mu = eigenvalues[index];
        if (std::abs(mu) <= 1.0e-13 * mu_scale) {
          continue;
        }
        if (++inspected > order.size() * 2) {
          break;
        }

        std::vector<Complex> projected_right;
        if (!detail::dense_right_eigenvector(projected, basis_count, mu, index,
                                             projected_right)) {
          continue;
        }
        std::vector<Complex> right(n, 0.0);
        for (std::size_t column = 0; column < basis_count; ++column) {
          const Complex coefficient = projected_right[column];
          if (coefficient == Complex{}) {
            continue;
          }
          for (std::size_t row = 0; row < n; ++row) {
            right[row] +=
                as_complex(basis[column * n + row]) * coefficient;
          }
        }
        detail::normalize_phase(right);

        Candidate candidate;
        candidate.mu = mu;
        candidate.lambda = transform_ == Transform::inverse_b_times_a
                               ? mu
                               : effective_shift_ + 1.0 / mu;
        candidate.projection_index = index;
        candidate.right = std::move(right);
        candidate.right_residual =
            right_relative_residual(candidate.right, candidate.lambda);
        candidates.push_back(std::move(candidate));
      }

      auto selection_less = [&](const Candidate& lhs, const Candidate& rhs) {
        if (options_.target == Target::largest_magnitude) {
          return std::abs(lhs.lambda) > std::abs(rhs.lambda);
        }
        return std::abs(lhs.lambda - options_.shift) <
               std::abs(rhs.lambda - options_.shift);
      };
      std::sort(candidates.begin(), candidates.end(), selection_less);

      const std::size_t left_count =
          std::min(candidates.size(), requested + std::min<std::size_t>(4, work_count - requested));
      if (options_.compute_left) {
        for (std::size_t i = 0; i < left_count; ++i) {
          Candidate& candidate = candidates[i];
          std::vector<Complex> projected_left;
          if (!detail::dense_left_eigenvector(projected, basis_count,
                                              candidate.mu,
                                              candidate.projection_index + 7919,
                                              projected_left)) {
            continue;
          }
          std::vector<Complex> ritz_left(n, 0.0);
          for (std::size_t column = 0; column < basis_count; ++column) {
            const Complex coefficient = projected_left[column];
            if (coefficient == Complex{}) {
              continue;
            }
            for (std::size_t row = 0; row < n; ++row) {
              ritz_left[row] +=
                  as_complex(basis[column * n + row]) * coefficient;
            }
          }
          std::vector<Complex> left(n);
          lu_.template solve_adjoint_as<Complex>(ritz_left.data(), left.data());
          ++info_.linear_solves;
          detail::normalize_phase(left);

          const Complex numerator = bilinear(A_, candidate.right, left);
          const Complex denominator = bilinear(B_, candidate.right, left);
          const Complex mapped_lambda = candidate.lambda;
          const double mapped_right = candidate.right_residual;
          const double mapped_left =
              left_relative_residual(left, mapped_lambda);
          if (std::abs(denominator) >
              1.0e-13 * std::max(1.0, std::abs(numerator))) {
            const Complex quotient = numerator / denominator;
            if (std::isfinite(quotient.real()) &&
                std::isfinite(quotient.imag())) {
              const double quotient_right =
                  right_relative_residual(candidate.right, quotient);
              const double quotient_left =
                  left_relative_residual(left, quotient);
              if (std::max(quotient_right, quotient_left) <=
                  std::max(mapped_right, mapped_left)) {
                candidate.lambda = quotient;
              }
            }
          }
          candidate.left = std::move(left);
          candidate.left_residual = left_relative_residual(
              candidate.left, candidate.lambda);
          candidate.right_residual = right_relative_residual(
              candidate.right, candidate.lambda);
        }
      }

      std::sort(candidates.begin(), candidates.end(), selection_less);
      double current_max = 0.0;
      const std::size_t check_count =
          std::min(requested, candidates.size());
      for (std::size_t i = 0; i < check_count; ++i) {
        current_max = std::max(current_max, candidates[i].right_residual);
        if (options_.compute_left && !candidates[i].left.empty()) {
          current_max = std::max(current_max, candidates[i].left_residual);
        }
      }
      if (candidates.size() >= requested && current_max < best_residual) {
        best_residual = current_max;
      }
      const double effective_tolerance =
          options_.tolerance;
      if (candidates.size() >= requested && current_max <= effective_tolerance) {
        converged = true;
        break;
      }
      if (restart + 1 == options_.max_restarts) {
        break;
      }

      const std::size_t keep = std::min(retain, candidates.size());
      std::vector<Scalar> next_basis(n * basis_target, Scalar{});
      std::size_t next_count = 0;
      auto append_vector = [&](std::vector<Scalar>& vector,
                               std::size_t limit) {
        if (next_count >= limit) {
          return;
        }
        if (!orthogonalize(next_basis, n, next_count, vector)) {
          return;
        }
        const double norm = vector_norm(vector);
        if (!(norm > 1.0e-13)) {
          return;
        }
        for (std::size_t row = 0; row < n; ++row) {
          next_basis[next_count * n + row] = vector[row] / norm;
        }
        ++next_count;
      };
      for (std::size_t i = 0; i < keep && next_count < retain; ++i) {
        if constexpr (std::is_same_v<Scalar, double>) {
          std::vector<Scalar> real_part(n);
          std::vector<Scalar> imaginary_part(n);
          double imaginary_norm = 0.0;
          for (std::size_t row = 0; row < n; ++row) {
            real_part[row] = candidates[i].right[row].real();
            imaginary_part[row] = candidates[i].right[row].imag();
            imaginary_norm += imaginary_part[row] * imaginary_part[row];
          }
          append_vector(real_part, retain);
          if (std::sqrt(imaginary_norm) > 1.0e-10 &&
              next_count < retain) {
            append_vector(imaginary_part, retain);
          }
        } else {
          std::vector<Scalar> vector(n);
          for (std::size_t row = 0; row < n; ++row) {
            vector[row] = candidates[i].right[row];
          }
          append_vector(vector, retain);
        }
      }
      while (next_count < retain &&
             append_random_direction(next_basis, n, next_count, retain, rng)) {
      }

      const std::size_t retained_count = next_count;
      std::vector<Complex> operator_image(n);
      for (std::size_t i = 0; i < keep && next_count < basis_target; ++i) {
        apply_operator_complex(candidates[i].right.data(),
                               operator_image.data());
        std::vector<Complex> residual(n);
        for (std::size_t row = 0; row < n; ++row) {
          residual[row] =
              operator_image[row] - candidates[i].mu * candidates[i].right[row];
        }
        if constexpr (std::is_same_v<Scalar, double>) {
          std::vector<Scalar> real_part(n);
          std::vector<Scalar> imaginary_part(n);
          double imaginary_norm = 0.0;
          for (std::size_t row = 0; row < n; ++row) {
            real_part[row] = residual[row].real();
            imaginary_part[row] = residual[row].imag();
            imaginary_norm += imaginary_part[row] * imaginary_part[row];
          }
          append_vector(real_part, basis_target);
          if (std::sqrt(imaginary_norm) > 1.0e-10 &&
              next_count < basis_target) {
            append_vector(imaginary_part, basis_target);
          }
        } else {
          std::vector<Scalar> vector(n);
          for (std::size_t row = 0; row < n; ++row) {
            vector[row] = residual[row];
          }
          append_vector(vector, basis_target);
        }
      }
      basis.swap(next_basis);
      basis_count = next_count;
      frontier_start = next_count > retained_count ? retained_count : 0;
    }

    if (candidates.size() < requested) {
      result.status = Status::not_converged;
      result.message =
          "not enough finite eigenpairs were found; B may have a large null space";
      return result;
    }

    std::sort(candidates.begin(), candidates.end(),
              [&](const Candidate& lhs, const Candidate& rhs) {
                if (options_.target == Target::largest_magnitude) {
                  return std::abs(lhs.lambda) > std::abs(rhs.lambda);
                }
                return std::abs(lhs.lambda - options_.shift) <
                       std::abs(rhs.lambda - options_.shift);
              });
    double maximum_right = 0.0;
    double maximum_left = 0.0;
    result.eigenvalues.reserve(requested);
    result.right_eigenvectors.reserve(requested);
    if (options_.compute_left) {
      result.left_eigenvectors.reserve(requested);
    }
    for (std::size_t i = 0; i < requested; ++i) {
      Candidate& candidate = candidates[i];
      result.eigenvalues.push_back(candidate.lambda);
      result.right_eigenvectors.push_back(std::move(candidate.right));
      maximum_right = std::max(maximum_right, candidate.right_residual);
      if (options_.compute_left) {
        result.left_eigenvectors.push_back(std::move(candidate.left));
        maximum_left = std::max(maximum_left, candidate.left_residual);
      }
    }

    info_.max_relative_residual = maximum_right;
    info_.max_relative_left_residual =
        options_.compute_left ? maximum_left
                              : std::numeric_limits<double>::infinity();
    result.info = info_;
    const double limit = options_.tolerance;
    if (!converged || maximum_right > limit ||
        (options_.compute_left && maximum_left > limit)) {
      result.status = Status::not_converged;
      result.message = "requested residual tolerance was not reached";
      return result;
    }
    result.status = Status::ok;
    result.message = "ok";
    return result;
  }

 private:
  bool prepare_factorization(EigenResult& result) {
    const Complex requested_shift =
        options_.target == Target::largest_magnitude ? Complex(0.0, 0.0)
                                                     : options_.shift;
    const double scale =
        std::max(1.0, matrix_inf_norm(A_) +
                          std::abs(requested_shift) * matrix_inf_norm(B_));
    double perturbation =
        std::max(options_.shift_perturbation, 1.0e-12) * scale;

    if (options_.target == Target::largest_magnitude) {
      Status factor_status = Status::ok;
      std::string factor_message;
      if (lu_.factor(B_, B_, Complex(0.0, 0.0), perturbation,
                     factor_status, &factor_message)) {
        transform_ = Transform::inverse_b_times_a;
        effective_shift_ = Complex(0.0, 0.0);
        info_.effective_shift = effective_shift_;
        info_.factor_nonzeros = lu_.factor_nonzeros();
        return true;
      }
      transform_ = Transform::shifted_inverse;
    }

    Complex sigma = requested_shift;
    Status last_status = Status::factorization_failed;
    std::string last_message;
    for (int attempt = 0; attempt < 6; ++attempt) {
      Status factor_status = Status::ok;
      std::string factor_message;
      if (lu_.factor(A_, B_, sigma, perturbation, factor_status,
                     &factor_message)) {
        effective_shift_ = sigma;
        transform_ = Transform::shifted_inverse;
        info_.effective_shift = sigma;
        info_.factor_nonzeros = lu_.factor_nonzeros();
        return true;
      }
      last_status = factor_status;
      last_message = factor_message;
      if constexpr (std::is_same_v<Scalar, double>) {
        sigma = requested_shift + Complex(perturbation, 0.0);
      } else {
        sigma = requested_shift +
                perturbation * Complex(1.0, 0.3713906763541037);
      }
      perturbation *= 10.0;
    }
    result.status = last_status == Status::ok ? Status::factorization_failed
                                              : last_status;
    result.message = last_message.empty()
                         ? "unable to factor A-shift*B with a stable pivot set"
                         : last_message;
    return false;
  }

  bool build_projection(std::vector<Scalar>& basis, std::size_t n,
                        std::size_t& count, std::size_t capacity,
                        std::size_t initial_frontier,
                        std::vector<Complex>& projected, SplitMix64& rng,
                        EigenResult& result) {
    projected.assign(capacity * capacity, Complex{});
    std::size_t frontier_begin = initial_frontier;
    std::size_t frontier_end = count;
    std::vector<Scalar> work(n);
    std::vector<Scalar> rhs(n);
    while (frontier_begin < frontier_end) {
      const std::size_t old_count = count;
      for (std::size_t column = frontier_begin; column < frontier_end;
           ++column) {
        if (transform_ == Transform::inverse_b_times_a) {
          detail::csr_matvec<Scalar>(A_, basis.data() + column * n,
                                     rhs.data(), false);
        } else {
          detail::csr_matvec<Scalar>(B_, basis.data() + column * n,
                                     rhs.data(), false);
        }
        lu_.template solve_as<Scalar>(rhs.data(), work.data());
        ++info_.linear_solves;

        const double initial_norm = vector_norm(work);
        if (!(initial_norm > 0.0)) {
          if (count < capacity) {
            for (std::size_t row = 0; row < n; ++row) {
              basis[count * n + row] = Scalar{};
            }
            append_random_direction(basis, n, count, capacity, rng);
          }
          continue;
        }

        for (std::size_t i = 0; i < count; ++i) {
          const Scalar coefficient =
              inner_product(basis.data() + i * n, work.data(), n);
          projected[i * capacity + column] += as_complex(coefficient);
          for (std::size_t row = 0; row < n; ++row) {
            work[row] -= coefficient * basis[i * n + row];
          }
        }
        if (vector_norm(work) < 0.7 * initial_norm) {
          for (std::size_t i = 0; i < count; ++i) {
            const Scalar coefficient =
                inner_product(basis.data() + i * n, work.data(), n);
            projected[i * capacity + column] += as_complex(coefficient);
            for (std::size_t row = 0; row < n; ++row) {
              work[row] -= coefficient * basis[i * n + row];
            }
          }
        }

        const double norm = vector_norm(work);
        if (norm > 1.0e-13 && count < capacity) {
          projected[count * capacity + column] = Complex(norm, 0.0);
          for (std::size_t row = 0; row < n; ++row) {
            basis[count * n + row] = work[row] / norm;
          }
          ++count;
        } else if (count < capacity) {
          append_random_direction(basis, n, count, capacity, rng);
        }
      }
      frontier_begin = old_count;
      frontier_end = count;
    }

    if (count < capacity) {
      // A lucky breakdown means the generated subspace is already invariant.
      // Finish the projection matrix without inventing directions.
      for (std::size_t i = count; i < capacity; ++i) {
        if (!append_random_direction(basis, n, count, capacity, rng)) {
          break;
        }
      }
    }
    if (count < capacity) {
      result.status = Status::numerical_failure;
      result.message = "failed to complete the Krylov basis";
      return false;
    }

    // Form V^H T V directly.  The incremental coefficients accumulated above
    // are useful for detecting breakdowns, but a separate projection pass is
    // required for a block starting set: future block vectors are not
    // necessarily orthogonal to every earlier T*v.
    std::fill(projected.begin(), projected.end(), Complex{});
    for (std::size_t column = 0; column < count; ++column) {
      if (transform_ == Transform::inverse_b_times_a) {
        detail::csr_matvec<Scalar>(A_, basis.data() + column * n,
                                   rhs.data(), false);
      } else {
        detail::csr_matvec<Scalar>(B_, basis.data() + column * n,
                                   rhs.data(), false);
      }
      lu_.template solve_as<Scalar>(rhs.data(), work.data());
      ++info_.linear_solves;
      for (std::size_t row = 0; row < count; ++row) {
        projected[row * capacity + column] = as_complex(
            inner_product(basis.data() + row * n, work.data(), n));
      }
    }
    return true;
  }

  void apply_operator_complex(const Complex* input, Complex* output) {
    const std::size_t n = static_cast<std::size_t>(A_.rows);
    std::vector<Complex> rhs(n);
    if (transform_ == Transform::inverse_b_times_a) {
      detail::csr_matvec<Complex>(A_, input, rhs.data(), false);
    } else {
      detail::csr_matvec<Complex>(B_, input, rhs.data(), false);
    }
    lu_.template solve_as<Complex>(rhs.data(), output);
    ++info_.linear_solves;
  }

  double right_relative_residual(const std::vector<Complex>& right,
                                  Complex lambda) const {
    const std::size_t n = right.size();
    std::vector<Complex> ax(n);
    std::vector<Complex> bx(n);
    detail::csr_matvec<Complex>(A_, right.data(), ax.data(), false);
    detail::csr_matvec<Complex>(B_, right.data(), bx.data(), false);
    std::vector<Complex> residual(n);
    for (std::size_t i = 0; i < n; ++i) {
      residual[i] = ax[i] - lambda * bx[i];
    }
    const double numerator = vector_norm(residual);
    const double denominator =
        vector_norm(ax) + std::abs(lambda) * vector_norm(bx);
    if (denominator == 0.0) {
      return std::numeric_limits<double>::infinity();
    }
    return numerator / denominator;
  }

  double left_relative_residual(const std::vector<Complex>& left,
                                Complex lambda) const {
    const std::size_t n = left.size();
    std::vector<Complex> ah(n);
    std::vector<Complex> bh(n);
    detail::csr_matvec<Complex>(A_, left.data(), ah.data(), true);
    detail::csr_matvec<Complex>(B_, left.data(), bh.data(), true);
    std::vector<Complex> residual(n);
    for (std::size_t i = 0; i < n; ++i) {
      residual[i] = ah[i] - std::conj(lambda) * bh[i];
    }
    const double numerator = vector_norm(residual);
    const double denominator =
        vector_norm(ah) + std::abs(lambda) * vector_norm(bh);
    if (denominator == 0.0) {
      return std::numeric_limits<double>::infinity();
    }
    return numerator / denominator;
  }

  static Complex bilinear(const SparseMatrix& matrix,
                          const std::vector<Complex>& right,
                          const std::vector<Complex>& left) {
    std::vector<Complex> product(right.size());
    detail::csr_matvec<Complex>(matrix, right.data(), product.data(), false);
    Complex sum = 0.0;
    for (std::size_t i = 0; i < product.size(); ++i) {
      sum += std::conj(left[i]) * product[i];
    }
    return sum;
  }

  const SparseMatrix& A_;
  const SparseMatrix& B_;
  const Options& options_;
  detail::SparseLU<Scalar> lu_;
  Transform transform_ = Transform::shifted_inverse;
  Complex effective_shift_{0.0, 0.0};
  SolverInfo info_;
};

Status validate_options(const SparseMatrix& A, const SparseMatrix& B,
                        const Options& options, std::string& message) {
  Status status = validate_matrix(A, &message);
  if (status != Status::ok) {
    return status;
  }
  status = validate_matrix(B, &message);
  if (status != Status::ok) {
    return status;
  }
  if (A.rows != B.rows || A.cols != B.cols) {
    message = "A and B must have identical dimensions";
    return Status::invalid_dimensions;
  }
  if (options.num_eigenvalues == 0 ||
      options.num_eigenvalues > static_cast<std::size_t>(A.rows)) {
    message = "num_eigenvalues must lie in [1, matrix order]";
    return Status::invalid_target_count;
  }
  if (!std::isfinite(options.shift.real()) ||
      !std::isfinite(options.shift.imag())) {
    message = "the target shift must be finite";
    return Status::non_finite_input;
  }
  if (!std::isfinite(options.tolerance) || options.tolerance <= 0.0) {
    message = "the residual tolerance must be finite and positive";
    return Status::non_finite_input;
  }
  if (options.max_restarts == 0 || options.block_size == 0) {
    message = "max_restarts and block_size must be positive";
    return Status::invalid_target_count;
  }
  if (!std::isfinite(options.shift_perturbation) ||
      options.shift_perturbation < 0.0) {
    message = "shift_perturbation must be finite and nonnegative";
    return Status::non_finite_input;
  }
  return Status::ok;
}

bool is_diagonal(const SparseMatrix& matrix) {
  for (std::int64_t row = 0; row < matrix.rows; ++row) {
    for (std::int64_t p = matrix.row_ptr[static_cast<std::size_t>(row)];
         p < matrix.row_ptr[static_cast<std::size_t>(row) + 1]; ++p) {
      if (matrix.col_ind[static_cast<std::size_t>(p)] != row) {
        return false;
      }
    }
  }
  return true;
}

void diagonal_values(const SparseMatrix& matrix, std::vector<double>& values) {
  const std::size_t n = static_cast<std::size_t>(matrix.rows);
  values.assign(n, 0.0);
  for (std::size_t row = 0; row < n; ++row) {
    for (std::int64_t p = matrix.row_ptr[row]; p < matrix.row_ptr[row + 1];
         ++p) {
      if (matrix.col_ind[static_cast<std::size_t>(p)] ==
          static_cast<std::int64_t>(row)) {
        values[row] = matrix.values[static_cast<std::size_t>(p)];
      }
    }
  }
}

bool solve_diagonal_pencil(const SparseMatrix& A, const SparseMatrix& B,
                           const Options& options, EigenResult& result) {
  if (!is_diagonal(A) || !is_diagonal(B)) {
    return false;
  }
  const std::size_t n = static_cast<std::size_t>(A.rows);
  std::vector<double> a_values;
  std::vector<double> b_values;
  diagonal_values(A, a_values);
  diagonal_values(B, b_values);

  std::vector<std::pair<Complex, std::size_t>> finite;
  finite.reserve(n);
  for (std::size_t i = 0; i < n; ++i) {
    if (b_values[i] == 0.0) {
      continue;
    }
    const double lambda = a_values[i] / b_values[i];
    if (std::isfinite(lambda)) {
      finite.push_back({Complex(lambda, 0.0), i});
    }
  }
  std::sort(finite.begin(), finite.end(), [&](const auto& lhs, const auto& rhs) {
    if (options.target == Target::largest_magnitude) {
      return std::abs(lhs.first) > std::abs(rhs.first);
    }
    return std::abs(lhs.first - options.shift) <
           std::abs(rhs.first - options.shift);
  });
  if (finite.size() < options.num_eigenvalues) {
    result.status = Status::not_converged;
    result.message =
        "the diagonal pencil has fewer finite eigenvalues than requested";
    return true;
  }
  result.eigenvalues.reserve(options.num_eigenvalues);
  result.right_eigenvectors.reserve(options.num_eigenvalues);
  if (options.compute_left) {
    result.left_eigenvectors.reserve(options.num_eigenvalues);
  }
  for (std::size_t k = 0; k < options.num_eigenvalues; ++k) {
    result.eigenvalues.push_back(finite[k].first);
    std::vector<Complex> right(n, 0.0);
    right[finite[k].second] = Complex(1.0, 0.0);
    result.right_eigenvectors.push_back(right);
    if (options.compute_left) {
      result.left_eigenvectors.push_back(std::move(right));
    }
  }
  result.info.max_relative_residual = 0.0;
  result.info.max_relative_left_residual =
      options.compute_left ? 0.0 : std::numeric_limits<double>::infinity();
  result.status = Status::ok;
  result.message = "ok";
  return true;
}

}  // namespace

EigenResult solve(const SparseMatrix& A, const SparseMatrix& B,
                  const Options& options) noexcept {
  try {
    std::string message;
    const Status status = validate_options(A, B, options, message);
    if (status != Status::ok) {
      EigenResult result;
      result.status = status;
      result.message = std::move(message);
      return result;
    }
    EigenResult diagonal_result;
    if (solve_diagonal_pencil(A, B, options, diagonal_result)) {
      return diagonal_result;
    }
    if (options.shift.imag() == 0.0) {
      return GeneralizedSolver<double>(A, B, options).run();
    }
    return GeneralizedSolver<Complex>(A, B, options).run();
  } catch (const std::bad_alloc&) {
    EigenResult result;
    result.status = Status::out_of_memory;
    result.message = "working memory allocation failed";
    return result;
  } catch (const std::exception& exception) {
    EigenResult result;
    result.status = Status::numerical_failure;
    result.message = exception.what();
    return result;
  } catch (...) {
    EigenResult result;
    result.status = Status::numerical_failure;
    result.message = "unexpected numerical failure";
    return result;
  }
}

EigenResult solve(const SparseMatrix& A, const SparseMatrix& B, Complex shift,
                  std::size_t num_eigenvalues, Target target) noexcept {
  Options options;
  options.shift = shift;
  options.num_eigenvalues = num_eigenvalues;
  options.target = target;
  return solve(A, B, options);
}

}  // namespace gseigs
