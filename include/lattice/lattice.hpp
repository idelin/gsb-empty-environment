#pragma once

#include "lattice/bigint.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace lattice {

using Integer = BigInt;
using Vector = std::vector<BigInt>;
using Matrix = std::vector<Vector>;

enum class ErrorCode {
  none = 0,
  empty_basis,
  empty_vector,
  ragged_matrix,
  zero_row,
  rank_deficient,
  dimension_mismatch,
  invalid_reduction_parameter,
  singular_basis,
  non_unimodular_transform,
  arithmetic,
};

struct Error {
  ErrorCode code = ErrorCode::none;
  std::string message;

  bool ok() const noexcept { return code == ErrorCode::none; }
  explicit operator bool() const noexcept { return !ok(); }
};

struct ReductionOptions {
  // LLL Lovasz parameter.  The engine uses a conservative exact binary
  // rational representation of this value, so the output satisfies the
  // requested inequalities without floating-point slack.
  long double delta = 0.99L;
  bool size_reduce = true;
  bool compute_transform = true;
  // Bypass the high-precision fast path and use the integer d/lambda engine.
  // This is mainly useful for auditing and for adversarial certificates.
  bool force_exact_arithmetic = false;
  // A hard safety limit.  Exceeding it produces an explicit error rather
  // than silently returning a partially reduced basis.
  std::uint64_t max_iterations = 100000000ULL;
};

struct ReductionResult {
  bool success = false;
  Error error;

  Matrix basis;
  Matrix transform;
  // Exact sign of det(transform).  It is always +1 or -1 on success.
  BigInt transform_determinant;
  long double delta = 0.99L;
  std::size_t size_reduction_steps = 0;
  std::size_t swap_steps = 0;

  explicit operator bool() const noexcept { return success; }
};

struct ReductionCertificate {
  bool valid = false;
  bool transform_matches = false;
  bool unimodular = false;
  bool size_reduced = false;
  bool lovasz_condition = false;
  Error error;
};

struct NearestOptions {
  // The plane walk uses arbitrary-precision binary floating arithmetic.
  // More precision is useful for unusually large targets.  The default is
  // chosen to cover a 256-bit input basis and a 256-bit target comfortably.
  std::size_t precision_bits = 768;
  bool compute_point = true;
  bool compute_original_coefficients = true;
};

struct NearestResult {
  bool success = false;
  Error error;

  // Coordinates in the (reduced) basis passed to nearest_plane().
  Vector coefficients;
  // Coordinates in the original basis (requires the transform).
  Vector original_coefficients;
  Vector point;
  Vector residual;
  BigInt distance_squared;
  bool residual_is_zero = false;

  explicit operator bool() const noexcept { return success; }
};

ReductionResult lll_reduce(const Matrix& basis,
                           const ReductionOptions& options = {});
ReductionResult lll_reduce(const Matrix& basis, long double delta);
ReductionResult lll_reduce(const Matrix& basis, double delta);

// Common aliases.
inline ReductionResult reduce(const Matrix& basis,
                              const ReductionOptions& options = {}) {
  return lll_reduce(basis, options);
}
inline ReductionResult reduce(const Matrix& basis, long double delta) {
  return lll_reduce(basis, delta);
}
inline ReductionResult lll(const Matrix& basis,
                           const ReductionOptions& options = {}) {
  return lll_reduce(basis, options);
}
inline ReductionResult lll(const Matrix& basis, long double delta) {
  return lll_reduce(basis, delta);
}
inline ReductionResult reduce_basis(const Matrix& basis,
                                    const ReductionOptions& options = {}) {
  return lll_reduce(basis, options);
}
inline ReductionResult reduce_basis(const Matrix& basis, long double delta) {
  return lll_reduce(basis, delta);
}

// Throwing convenience wrapper.  The exception message is the same explicit
// error text returned by lll_reduce().
ReductionResult lll_reduce_or_throw(const Matrix& basis,
                                    const ReductionOptions& options = {});

// Exact postcondition check for an LLL reduction:
//   U * original == reduced,
//   |det(U)| == 1,
//   2*|lambda[i][j]| <= d[j+1] for i > j,
//   delta*d[k]^2 <= d[k+1]*d[k-1] + lambda[k][k-1]^2.
ReductionCertificate certify_lll(const Matrix& original,
                                 const Matrix& reduced,
                                 const Matrix& transform,
                                 long double delta = 0.99L);
inline ReductionCertificate verify_reduction(
    const Matrix& original, const Matrix& reduced, const Matrix& transform,
    long double delta = 0.99L) {
  return certify_lll(original, reduced, transform, delta);
}
inline bool is_lll_reduced(const Matrix& original, const Matrix& reduced,
                           const Matrix& transform,
                           long double delta = 0.99L) {
  return certify_lll(original, reduced, transform, delta).valid;
}

NearestResult nearest_plane(const Matrix& reduced_basis, const Vector& target,
                            const NearestOptions& options = {});
NearestResult nearest_plane(const Matrix& reduced_basis, const Vector& target,
                            const Matrix& transform,
                            const NearestOptions& options = {});
std::vector<NearestResult> nearest_plane_batch(
    const Matrix& reduced_basis, const std::vector<Vector>& targets,
    const NearestOptions& options = {});
std::vector<NearestResult> nearest_plane_batch(
    const Matrix& reduced_basis, const std::vector<Vector>& targets,
    const Matrix& transform, const NearestOptions& options = {});

inline NearestResult nearest_lattice_point(
    const Matrix& reduced_basis, const Vector& target,
    const NearestOptions& options = {}) {
  return nearest_plane(reduced_basis, target, options);
}
inline NearestResult babai_nearest_plane(
    const Matrix& reduced_basis, const Vector& target,
    const NearestOptions& options = {}) {
  return nearest_plane(reduced_basis, target, options);
}
inline NearestResult nearest(const Matrix& reduced_basis, const Vector& target,
                             const NearestOptions& options = {}) {
  return nearest_plane(reduced_basis, target, options);
}
inline std::vector<NearestResult> babai_nearest_plane_batch(
    const Matrix& reduced_basis, const std::vector<Vector>& targets,
    const NearestOptions& options = {}) {
  return nearest_plane_batch(reduced_basis, targets, options);
}

// Basic exact matrix utilities that are useful to callers and tests.
bool is_zero_row(const Vector& row) noexcept;
std::size_t rank(const Matrix& matrix);
BigInt determinant(const Matrix& matrix);
BigInt squared_norm(const Vector& vector);
BigInt dot(const Vector& lhs, const Vector& rhs);
Matrix multiply(const Matrix& lhs, const Matrix& rhs);
Matrix identity_matrix(std::size_t n);

}  // namespace lattice
