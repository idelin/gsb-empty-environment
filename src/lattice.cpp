#include "lattice/lattice.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace lattice {
namespace {

using Limb = std::uint32_t;

struct BinaryRational {
  BigInt numerator;
  BigInt denominator = 1;
};

Error make_error(ErrorCode code, std::string message) {
  Error error;
  error.code = code;
  error.message = std::move(message);
  return error;
}

BinaryRational delta_as_rational(long double delta) {
  // Convert a long double exactly (to 128 fractional bits, which contains
  // every platform long double mantissa) and then move the binary exponent
  // into the denominator.  This avoids the common mistake of passing a
  // floating Point delta directly into an integer inequality.
  constexpr int kFractionBits = 128;
  int exponent = 0;
  long double mantissa = std::frexp(delta, &exponent);
  BigInt numerator = 0;
  for (int i = 0; i < kFractionBits; ++i) {
    mantissa = std::ldexp(mantissa, 1);
    numerator <<= 1;
    if (mantissa >= 1.0L) {
      numerator += BigInt(1);
      mantissa -= 1.0L;
    }
  }
  // value = numerator / 2^128 * 2^exponent
  const int shift = exponent - kFractionBits;
  BinaryRational result;
  if (shift >= 0) {
    result.numerator = numerator << static_cast<unsigned>(shift);
    result.denominator = BigInt(1);
  } else {
    result.numerator = std::move(numerator);
    result.denominator = BigInt(1) << static_cast<unsigned>(-shift);
  }
  return result;
}

BigInt divide_exact(const BigInt& numerator, const BigInt& denominator,
                    Error& error) {
  if (denominator.is_zero()) {
    error = make_error(ErrorCode::arithmetic,
                       "internal exact division by zero");
    return BigInt(0);
  }
  auto [quotient, remainder] = BigInt::divmod(numerator, denominator);
  if (!remainder.is_zero()) {
    error = make_error(ErrorCode::arithmetic,
                       "internal fraction-free division was not exact");
  }
  return quotient;
}

BigInt round_ratio(const BigInt& numerator, const BigInt& denominator) {
  // Nearest integer, ties away from zero.  denominator is positive.
  const bool negative = numerator.is_negative();
  BigInt magnitude = numerator.abs();
  BigInt twice = magnitude << 1;
  twice += denominator;
  BigInt quotient = twice / (denominator << 1);
  if (negative) quotient.negate();
  return quotient;
}

void add_scaled_row(Vector& target, const Vector& source, const BigInt& scale) {
  for (std::size_t i = 0; i < target.size(); ++i) {
    target[i] -= scale * source[i];
  }
}

std::uint32_t pow_mod(std::uint32_t base, std::uint32_t exponent,
                      std::uint32_t modulus) {
  std::uint64_t result = 1;
  std::uint64_t factor = base;
  while (exponent != 0) {
    if (exponent & 1U) result = (result * factor) % modulus;
    factor = (factor * factor) % modulus;
    exponent >>= 1;
  }
  return static_cast<std::uint32_t>(result);
}

std::size_t modular_rank(const Matrix& basis, std::uint32_t prime) {
  const std::size_t rows = basis.size();
  const std::size_t columns = basis.front().size();
  std::vector<std::vector<std::uint32_t>> a(
      rows, std::vector<std::uint32_t>(columns));
  for (std::size_t i = 0; i < rows; ++i) {
    for (std::size_t j = 0; j < columns; ++j) {
      a[i][j] = basis[i][j].mod_u32(prime);
    }
  }
  std::size_t pivot_row = 0;
  for (std::size_t column = 0; column < columns && pivot_row < rows;
       ++column) {
    std::size_t pivot = pivot_row;
    while (pivot < rows && a[pivot][column] == 0) ++pivot;
    if (pivot == rows) continue;
    std::swap(a[pivot], a[pivot_row]);
    const std::uint32_t inverse =
        pow_mod(a[pivot_row][column], prime - 2, prime);
    for (std::size_t i = pivot_row + 1; i < rows; ++i) {
      if (a[i][column] == 0) continue;
      const std::uint64_t factor =
          static_cast<std::uint64_t>(a[i][column]) * inverse % prime;
      for (std::size_t j = column + 1; j < columns; ++j) {
        const std::uint64_t product =
            factor * a[pivot_row][j] % prime;
        a[i][j] = static_cast<std::uint32_t>(
            (a[i][j] + prime - product) % prime);
      }
      a[i][column] = 0;
    }
    ++pivot_row;
  }
  return pivot_row;
}

bool validate_basis(const Matrix& basis, Error& error) {
  if (basis.empty()) {
    error = make_error(ErrorCode::empty_basis, "basis has no rows");
    return false;
  }
  const std::size_t columns = basis.front().size();
  if (columns == 0) {
    error = make_error(ErrorCode::empty_vector, "basis rows are empty");
    return false;
  }
  for (std::size_t i = 0; i < basis.size(); ++i) {
    if (basis[i].size() != columns) {
      error = make_error(ErrorCode::ragged_matrix,
                         "basis matrix is ragged at row " + std::to_string(i));
      return false;
    }
    if (is_zero_row(basis[i])) {
      error = make_error(ErrorCode::zero_row,
                         "basis row " + std::to_string(i) + " is all zero");
      return false;
    }
  }
  if (basis.size() > columns) {
    error = make_error(ErrorCode::rank_deficient,
                       "basis has more rows than columns and cannot be full "
                       "rank");
    return false;
  }
  for (std::size_t i = 0; i < basis.size(); ++i) {
    for (std::size_t j = i + 1; j < basis.size(); ++j) {
      if (basis[i] == basis[j]) {
        error = make_error(ErrorCode::rank_deficient,
                           "basis contains duplicate rows");
        return false;
      }
    }
  }
  static constexpr std::uint32_t kPrimes[] = {
      2147483647u, 1000000007u, 998244353u, 1000000009u};
  bool full_rank_over_field = false;
  for (const std::uint32_t prime : kPrimes) {
    if (modular_rank(basis, prime) == basis.size()) {
      full_rank_over_field = true;
      break;
    }
  }
  if (!full_rank_over_field && rank(basis) != basis.size()) {
    error = make_error(ErrorCode::rank_deficient,
                       "basis rows are linearly dependent");
    return false;
  }
  return true;
}

struct IntegralGS {
  std::vector<BigInt> d;
  std::vector<std::vector<BigInt>> lambda;

  bool initialize(const Matrix& basis, Error& error) {
    const std::size_t n = basis.size();
    lambda.assign(n, std::vector<BigInt>(n));
    d.assign(n + 1, BigInt(0));
    d[0] = 1;
    for (std::size_t i = 0; i < n; ++i) {
      for (std::size_t j = 0; j <= i; ++j) {
        BigInt value = dot(basis[i], basis[j]);
        for (std::size_t k = 0; k < j; ++k) {
          BigInt numerator = d[k + 1] * value -
                             lambda[i][k] * lambda[j][k];
          value = divide_exact(numerator, d[k], error);
          if (error) return false;
        }
        if (j < i) {
          lambda[i][j] = std::move(value);
        } else {
          d[i + 1] = std::move(value);
          if (d[i + 1].sign() <= 0) {
            error = make_error(
                ErrorCode::rank_deficient,
                "basis is rank deficient at row " + std::to_string(i));
            return false;
          }
        }
      }
    }
    return true;
  }
};

bool satisfies_lll(const Matrix& basis, const BinaryRational& delta,
                   Error& error, ReductionCertificate* certificate = nullptr) {
  IntegralGS gs;
  if (!gs.initialize(basis, error)) return false;
  const std::size_t n = basis.size();
  bool size_ok = true;
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t j = 0; j < i; ++j) {
      if ((gs.lambda[i][j].abs() << 1) > gs.d[j + 1]) {
        size_ok = false;
        break;
      }
    }
    if (!size_ok) break;
  }
  bool lovasz_ok = true;
  for (std::size_t k = 1; k < n; ++k) {
    const BigInt right =
        gs.d[k + 1] * gs.d[k - 1] +
        gs.lambda[k][k - 1] * gs.lambda[k][k - 1];
    const BigInt left_scaled = delta.numerator * gs.d[k] * gs.d[k];
    if (right * delta.denominator < left_scaled) {
      lovasz_ok = false;
      break;
    }
  }
  if (certificate != nullptr) {
    certificate->size_reduced = size_ok;
    certificate->lovasz_condition = lovasz_ok;
  }
  return size_ok && lovasz_ok;
}

class BigFloat {
 public:
  BigFloat() = default;
  explicit BigFloat(const BigInt& value) : mantissa_(value) {
    normalize();
  }
  BigFloat(const BigInt& mantissa, std::int64_t exponent)
      : mantissa_(mantissa), exponent_(exponent) {
    normalize();
  }
  explicit BigFloat(long double value) {
    if (value == 0.0L) return;
    const bool negative = value < 0.0L;
    value = std::fabs(value);
    int exponent = 0;
    long double fraction = std::frexp(value, &exponent);
    BigInt mantissa = 0;
    const std::size_t bits = std::numeric_limits<long double>::digits;
    for (std::size_t i = 0; i < bits; ++i) {
      fraction = std::ldexp(fraction, 1);
      mantissa <<= 1;
      if (fraction >= 1.0L) {
        mantissa += BigInt(1);
        fraction -= 1.0L;
      }
    }
    mantissa_ = negative ? -mantissa : mantissa;
    exponent_ = exponent - static_cast<std::int64_t>(bits);
    normalize();
  }

  static void set_precision(std::size_t bits) {
    precision_ = std::max<std::size_t>(bits, 64);
  }
  static std::size_t precision() noexcept { return precision_; }

  bool is_zero() const noexcept { return mantissa_.is_zero(); }
  int sign() const noexcept { return mantissa_.sign(); }
  const BigInt& mantissa() const noexcept { return mantissa_; }
  std::int64_t exponent() const noexcept { return exponent_; }
  BigInt abs_mantissa() const { return mantissa_.abs(); }

  BigFloat abs() const {
    BigFloat result = *this;
    result.mantissa_ = result.mantissa_.abs();
    return result;
  }

  BigFloat operator-() const {
    BigFloat result = *this;
    result.mantissa_.negate();
    return result;
  }

  BigFloat& operator+=(const BigFloat& other) {
    if (other.is_zero()) return *this;
    if (is_zero()) {
      *this = other;
      return *this;
    }
    const std::int64_t common = std::min(exponent_, other.exponent_);
    BigInt left = mantissa_;
    BigInt right = other.mantissa_;
    const auto left_shift = static_cast<unsigned>(exponent_ - common);
    const auto right_shift = static_cast<unsigned>(other.exponent_ - common);
    if (left_shift != 0) left <<= left_shift;
    if (right_shift != 0) right <<= right_shift;
    mantissa_ = left + right;
    exponent_ = common;
    normalize();
    return *this;
  }

  BigFloat& operator-=(const BigFloat& other) {
    return *this += (-other);
  }

  BigFloat& operator*=(const BigFloat& other) {
    if (is_zero() || other.is_zero()) {
      mantissa_ = 0;
      exponent_ = 0;
      return *this;
    }
    mantissa_ *= other.mantissa_;
    exponent_ += other.exponent_;
    normalize();
    return *this;
  }

  BigFloat& operator/=(const BigFloat& other) {
    if (other.is_zero()) {
      throw std::domain_error("BigFloat: division by zero");
    }
    if (is_zero()) return *this;
    const std::size_t a_bits = mantissa_.bit_length();
    const std::size_t b_bits = other.mantissa_.bit_length();
    const std::int64_t shift =
        static_cast<std::int64_t>(precision_ + b_bits + 3) -
        static_cast<std::int64_t>(a_bits);
    if (shift <= 0) {
      mantissa_ = BigInt::divmod(mantissa_, other.mantissa_).first;
      exponent_ -= other.exponent_;
      normalize();
      return *this;
    }
    BigInt numerator = mantissa_.abs() << static_cast<unsigned>(shift);
    BigInt quotient = numerator / other.mantissa_.abs();
    if ((mantissa_.is_negative() != other.mantissa_.is_negative())) {
      quotient.negate();
    }
    mantissa_ = std::move(quotient);
    exponent_ = exponent_ - other.exponent_ - shift;
    normalize();
    return *this;
  }

  BigFloat& operator<<=(unsigned bits) {
    exponent_ += static_cast<std::int64_t>(bits);
    return *this;
  }

  friend BigFloat operator+(BigFloat lhs, const BigFloat& rhs) {
    lhs += rhs;
    return lhs;
  }
  friend BigFloat operator-(BigFloat lhs, const BigFloat& rhs) {
    lhs -= rhs;
    return lhs;
  }
  friend BigFloat operator*(BigFloat lhs, const BigFloat& rhs) {
    lhs *= rhs;
    return lhs;
  }
  friend BigFloat operator/(BigFloat lhs, const BigFloat& rhs) {
    lhs /= rhs;
    return lhs;
  }
  friend bool operator<(const BigFloat& lhs, const BigFloat& rhs) {
    return (lhs - rhs).sign() < 0;
  }
  friend bool operator>(const BigFloat& lhs, const BigFloat& rhs) {
    return rhs < lhs;
  }
  BigInt round_to_integer() const {
    if (is_zero()) return BigInt(0);
    if (exponent_ >= 0) {
      return mantissa_ << static_cast<unsigned>(exponent_);
    }
    const unsigned shift = static_cast<unsigned>(-exponent_);
    BigInt magnitude = mantissa_.abs();
    BigInt rounded =
        (magnitude + (BigInt(1) << (shift - 1))) >> shift;
    if (mantissa_.is_negative()) rounded.negate();
    return rounded;
  }

  long double to_long_double() const {
    long double value = mantissa_.to_long_double();
    value = std::ldexp(value, static_cast<int>(
                                 std::max<std::int64_t>(
                                     std::numeric_limits<int>::min(),
                                     std::min<std::int64_t>(
                                         std::numeric_limits<int>::max(),
                                         exponent_))));
    return value;
  }

 private:
  BigInt mantissa_;
  std::int64_t exponent_ = 0;
  inline static std::size_t precision_ = 768;

  void normalize() {
    if (mantissa_.is_zero()) {
      exponent_ = 0;
      return;
    }
    const std::size_t bits = mantissa_.bit_length();
    if (bits > precision_) {
      const unsigned drop = static_cast<unsigned>(bits - precision_);
      BigInt magnitude = mantissa_.abs();
      BigInt half = BigInt(1) << (drop - 1);
      BigInt quotient = magnitude >> drop;
      const BigInt remainder = magnitude - (quotient << drop);
      const BigInt quotient_remainder =
          BigInt::divmod(quotient, BigInt(2)).second;
      if (remainder > half ||
          (remainder == half && !quotient_remainder.is_zero())) {
        quotient += BigInt(1);
      }
      mantissa_ = mantissa_.is_negative() ? -quotient : quotient;
      exponent_ += static_cast<std::int64_t>(drop);
    }
  }
};

struct FloatGS {
  std::vector<std::vector<BigFloat>> mu;
  std::vector<BigFloat> norm;
  std::vector<std::vector<BigFloat>> star;
};

bool compute_float_gs(const Matrix& basis, FloatGS& gs, Error& error) {
  const std::size_t n = basis.size();
  const std::size_t m = basis.front().size();
  gs.mu.assign(n, std::vector<BigFloat>(n));
  gs.norm.assign(n, BigFloat());
  gs.star.assign(n, std::vector<BigFloat>(m));
  for (std::size_t i = 0; i < n; ++i) {
    std::vector<BigFloat> star(m);
    std::vector<BigFloat> row(m);
    for (std::size_t c = 0; c < m; ++c) {
      row[c] = BigFloat(basis[i][c]);
      star[c] = row[c];
    }
    for (std::size_t j = 0; j < i; ++j) {
      BigFloat inner;
      for (std::size_t c = 0; c < m; ++c) {
        inner += row[c] * gs.star[j][c];
      }
      gs.mu[i][j] = inner / gs.norm[j];
      for (std::size_t c = 0; c < m; ++c) {
        star[c] -= gs.mu[i][j] * gs.star[j][c];
      }
    }
    BigFloat norm;
    for (std::size_t c = 0; c < m; ++c) norm += star[c] * star[c];
    if (norm.sign() <= 0) {
      error = make_error(ErrorCode::rank_deficient,
                         "basis is numerically rank deficient");
      return false;
    }
    gs.norm[i] = std::move(norm);
    gs.star[i] = std::move(star);
  }
  return true;
}

bool vector_shape_ok(const Matrix& basis, const Vector& target, Error& error) {
  if (basis.empty()) {
    error = make_error(ErrorCode::empty_basis, "basis has no rows");
    return false;
  }
  const std::size_t m = basis.front().size();
  if (m == 0) {
    error = make_error(ErrorCode::empty_vector, "basis rows are empty");
    return false;
  }
  for (std::size_t i = 0; i < basis.size(); ++i) {
    if (basis[i].size() != m) {
      error = make_error(ErrorCode::ragged_matrix,
                         "basis matrix is ragged at row " + std::to_string(i));
      return false;
    }
  }
  if (target.size() != m) {
    error = make_error(ErrorCode::dimension_mismatch,
                       "target dimension does not match basis dimension");
    return false;
  }
  return true;
}

bool validate_nearest_inputs(const Matrix& basis, const Matrix* transform,
                             const NearestOptions& options, Error& error) {
  if (options.precision_bits < 128) {
    error = make_error(ErrorCode::invalid_reduction_parameter,
                       "precision_bits must be at least 128");
    return false;
  }
  if (transform != nullptr) {
    if (transform->size() != basis.size()) {
      error = make_error(ErrorCode::dimension_mismatch,
                         "transform row count does not match basis");
      return false;
    }
    for (std::size_t i = 0; i < transform->size(); ++i) {
      if ((*transform)[i].size() != basis.size()) {
        error = make_error(ErrorCode::dimension_mismatch,
                           "transform must be square");
        return false;
      }
    }
  }
  return true;
}

NearestResult solve_nearest_with_gso(const Matrix& basis, const Vector& target,
                                     const Matrix* transform,
                                     const NearestOptions& options,
                                     const FloatGS& gs) {
  NearestResult result;
  if (!vector_shape_ok(basis, target, result.error)) return result;
  const std::size_t n = basis.size();
  const std::size_t m = basis.front().size();
  std::vector<BigFloat> coordinates(n);
  for (std::size_t i = 0; i < n; ++i) {
    BigFloat value;
    for (std::size_t c = 0; c < m; ++c) {
      value += BigFloat(target[c]) * gs.star[i][c];
    }
    coordinates[i] = value / gs.norm[i];
  }
  result.coefficients.assign(n, BigInt(0));
  for (std::size_t ii = n; ii-- > 0;) {
    const BigInt coefficient = coordinates[ii].round_to_integer();
    result.coefficients[ii] = coefficient;
    if (coefficient.is_zero()) continue;
    for (std::size_t j = 0; j < ii; ++j) {
      coordinates[j] -= BigFloat(coefficient) * gs.mu[ii][j];
    }
  }

  if (options.compute_point || options.compute_original_coefficients) {
    result.point.assign(m, BigInt(0));
    for (std::size_t i = 0; i < n; ++i) {
      if (result.coefficients[i].is_zero()) continue;
      for (std::size_t c = 0; c < m; ++c) {
        result.point[c] += result.coefficients[i] * basis[i][c];
      }
    }
  }
  if (options.compute_original_coefficients && transform != nullptr) {
    result.original_coefficients.assign(n, BigInt(0));
    for (std::size_t j = 0; j < n; ++j) {
      BigInt value = 0;
      for (std::size_t i = 0; i < n; ++i) {
        value += result.coefficients[i] * (*transform)[i][j];
      }
      result.original_coefficients[j] = std::move(value);
    }
  }

  result.distance_squared = 0;
  if (options.compute_point) {
    result.residual.resize(m);
    for (std::size_t c = 0; c < m; ++c) {
      result.residual[c] = target[c] - result.point[c];
      result.distance_squared += result.residual[c] * result.residual[c];
    }
    result.residual_is_zero = is_zero_row(result.residual);
  } else {
    result.residual_is_zero = false;
  }
  result.success = true;
  return result;
}

NearestResult compute_nearest(const Matrix& basis, const Vector& target,
                              const Matrix* transform,
                              const NearestOptions& options) {
  NearestResult result;
  if (!validate_nearest_inputs(basis, transform, options, result.error)) {
    return result;
  }
  if (!vector_shape_ok(basis, target, result.error)) return result;
  BigFloat::set_precision(options.precision_bits);
  FloatGS gs;
  if (!compute_float_gs(basis, gs, result.error)) return result;
  return solve_nearest_with_gso(basis, target, transform, options, gs);
}

struct FastGSO {
  std::vector<std::vector<BigFloat>> mu;
  std::vector<BigFloat> norm;
};

bool compute_fast_gso(const Matrix& basis, FastGSO& gso, Error& error) {
  const std::size_t n = basis.size();
  const std::size_t m = basis.front().size();
  gso.mu.assign(n, std::vector<BigFloat>(n));
  gso.norm.assign(n, BigFloat());
  std::vector<std::vector<BigFloat>> star(n);
  for (std::size_t i = 0; i < n; ++i) {
    star[i].resize(m);
    std::vector<BigFloat> row(m);
    for (std::size_t c = 0; c < m; ++c) {
      row[c] = BigFloat(basis[i][c]);
      star[i][c] = row[c];
    }
    for (std::size_t j = 0; j < i; ++j) {
      BigFloat inner;
      for (std::size_t c = 0; c < m; ++c) {
        inner += row[c] * star[j][c];
      }
      gso.mu[i][j] = inner / gso.norm[j];
      for (std::size_t c = 0; c < m; ++c) {
        star[i][c] -= gso.mu[i][j] * star[j][c];
      }
    }
    BigFloat norm;
    for (std::size_t c = 0; c < m; ++c) norm += star[i][c] * star[i][c];
    if (norm.sign() <= 0) {
      error = make_error(ErrorCode::rank_deficient,
                         "basis is numerically rank deficient");
      return false;
    }
    gso.norm[i] = std::move(norm);
  }
  return true;
}

bool fast_lll_conditions_hold(const FastGSO& gso, const BigFloat& delta) {
  const std::size_t n = gso.norm.size();
  const BigFloat half(0.5L);
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t j = 0; j < i; ++j) {
      if (gso.mu[i][j].abs() > half) return false;
    }
  }
  for (std::size_t k = 1; k < n; ++k) {
    const BigFloat rhs =
        (delta - gso.mu[k][k - 1] * gso.mu[k][k - 1]) * gso.norm[k - 1];
    if (gso.norm[k] < rhs) return false;
  }
  return true;
}

ReductionResult lll_reduce_fast(const Matrix& basis,
                                const ReductionOptions& options,
                                std::size_t precision_bits) {
  ReductionResult result;
  result.delta = options.delta;
  if (!validate_basis(basis, result.error)) return result;

  BigFloat::set_precision(precision_bits);
  const std::size_t n = basis.size();
  Matrix reduced = basis;
  Matrix transform = options.compute_transform ? identity_matrix(n) : Matrix();
  FastGSO gso;
  if (!compute_fast_gso(reduced, gso, result.error)) return result;

  const BigFloat delta(options.delta);
  std::uint64_t iterations = 0;
  for (int pass = 0; pass < 4; ++pass) {
    std::size_t k = 1;
    while (k < n) {
      if (++iterations > options.max_iterations) {
        result.error = make_error(ErrorCode::arithmetic,
                                  "LLL iteration limit exceeded");
        result.transform_determinant =
            (result.swap_steps & 1U) ? BigInt(-1) : BigInt(1);
        result.basis = std::move(reduced);
        result.transform = std::move(transform);
        return result;
      }
      for (std::size_t ll = k; ll-- > 0;) {
        BigInt quotient = gso.mu[k][ll].round_to_integer();
        if (quotient.is_zero()) continue;
        add_scaled_row(reduced[k], reduced[ll], quotient);
        if (!transform.empty()) {
          add_scaled_row(transform[k], transform[ll], quotient);
        }
        gso.mu[k][ll] -= BigFloat(quotient);
        for (std::size_t j = 0; j < ll; ++j) {
          gso.mu[k][j] -= BigFloat(quotient) * gso.mu[ll][j];
        }
        ++result.size_reduction_steps;
      }

      const BigFloat rhs =
          (delta - gso.mu[k][k - 1] * gso.mu[k][k - 1]) * gso.norm[k - 1];
      if (!(gso.norm[k] < rhs)) {
        ++k;
        continue;
      }

      std::swap(reduced[k - 1], reduced[k]);
      if (!transform.empty()) std::swap(transform[k - 1], transform[k]);
      ++result.swap_steps;

      const BigFloat a = gso.mu[k][k - 1];
      const BigFloat old_prev = gso.norm[k - 1];
      const BigFloat old_k = gso.norm[k];
      const BigFloat new_prev = old_k + a * a * old_prev;
      const BigFloat new_k = old_prev * old_k / new_prev;
      const BigFloat new_mu = a * old_prev / new_prev;
      for (std::size_t j = 0; j < k - 1; ++j) {
        std::swap(gso.mu[k - 1][j], gso.mu[k][j]);
      }
      for (std::size_t i = k + 1; i < n; ++i) {
        const BigFloat old_left = gso.mu[i][k - 1];
        const BigFloat old_right = gso.mu[i][k];
        gso.mu[i][k - 1] =
            (old_right * old_k + a * old_left * old_prev) / new_prev;
        gso.mu[i][k] = old_left - a * old_right;
      }
      gso.mu[k][k - 1] = new_mu;
      gso.norm[k - 1] = new_prev;
      gso.norm[k] = new_k;
      k = std::max<std::size_t>(k - 1, 1);
    }

    if (!compute_fast_gso(reduced, gso, result.error)) {
      result.transform_determinant =
          (result.swap_steps & 1U) ? BigInt(-1) : BigInt(1);
      result.basis = std::move(reduced);
      result.transform = std::move(transform);
      return result;
    }
    if (fast_lll_conditions_hold(gso, delta)) {
      result.transform_determinant =
          (result.swap_steps & 1U) ? BigInt(-1) : BigInt(1);
      result.basis = std::move(reduced);
      result.transform = std::move(transform);
      result.success = true;
      return result;
    }
  }

  result.transform_determinant =
      (result.swap_steps & 1U) ? BigInt(-1) : BigInt(1);
  result.basis = std::move(reduced);
  result.transform = std::move(transform);
  result.error = make_error(ErrorCode::arithmetic,
                            "high-precision LLL needs exact refinement");
  return result;
}

}  // namespace

bool is_zero_row(const Vector& row) noexcept {
  for (const auto& value : row) {
    if (!value.is_zero()) return false;
  }
  return true;
}

BigInt dot(const Vector& lhs, const Vector& rhs) {
  BigInt result = 0;
  const std::size_t n = std::min(lhs.size(), rhs.size());
  for (std::size_t i = 0; i < n; ++i) {
    result += lhs[i] * rhs[i];
  }
  return result;
}

BigInt squared_norm(const Vector& vector) { return dot(vector, vector); }

Matrix identity_matrix(std::size_t n) {
  Matrix result(n, Vector(n));
  for (std::size_t i = 0; i < n; ++i) result[i][i] = 1;
  return result;
}

Matrix multiply(const Matrix& lhs, const Matrix& rhs) {
  if (lhs.empty() || rhs.empty()) return {};
  const std::size_t rows = lhs.size();
  const std::size_t inner = rhs.size();
  const std::size_t columns = rhs.front().size();
  for (const auto& row : lhs) {
    if (row.size() != inner) {
      throw std::invalid_argument("multiply: incompatible matrix shapes");
    }
  }
  for (const auto& row : rhs) {
    if (row.size() != columns) {
      throw std::invalid_argument("multiply: ragged matrix");
    }
  }
  Matrix result(rows, Vector(columns, BigInt(0)));
  for (std::size_t i = 0; i < rows; ++i) {
    for (std::size_t k = 0; k < inner; ++k) {
      if (lhs[i][k].is_zero()) continue;
      for (std::size_t j = 0; j < columns; ++j) {
        result[i][j] += lhs[i][k] * rhs[k][j];
      }
    }
  }
  return result;
}

BigInt determinant(const Matrix& matrix) {
  const std::size_t n = matrix.size();
  if (n == 0) return BigInt(1);
  for (const auto& row : matrix) {
    if (row.size() != n) {
      throw std::invalid_argument("determinant: matrix must be square");
    }
  }
  Matrix a = matrix;
  BigInt sign = 1;
  BigInt previous = 1;
  for (std::size_t k = 0; k + 1 < n; ++k) {
    if (a[k][k].is_zero()) {
      std::size_t pivot = k + 1;
      while (pivot < n && a[pivot][k].is_zero()) ++pivot;
      if (pivot == n) return BigInt(0);
      std::swap(a[k], a[pivot]);
      sign.negate();
    }
    const BigInt pivot = a[k][k];
    for (std::size_t i = k + 1; i < n; ++i) {
      for (std::size_t j = k + 1; j < n; ++j) {
        BigInt numerator = a[i][j] * pivot - a[i][k] * a[k][j];
        if (k > 0) {
          auto [quotient, remainder] =
              BigInt::divmod(numerator, previous);
          if (!remainder.is_zero()) {
            throw std::logic_error("determinant: fraction-free division failed");
          }
          a[i][j] = std::move(quotient);
        } else {
          a[i][j] = std::move(numerator);
        }
      }
      a[i][k] = 0;
    }
    previous = pivot;
  }
  return a[n - 1][n - 1] * sign;
}

std::size_t rank(const Matrix& matrix) {
  if (matrix.empty()) return 0;
  const std::size_t rows = matrix.size();
  const std::size_t columns = matrix.front().size();
  for (const auto& row : matrix) {
    if (row.size() != columns) {
      throw std::invalid_argument("rank: ragged matrix");
    }
  }
  // Exact rational row echelon form.  Rank is normally computed only on
  // benchmark-sized inputs, so the straightforward fraction arithmetic is
  // preferable to a subtly wrong fraction-free elimination with skipped
  // columns.
  Matrix a = matrix;
  std::size_t pivot_row = 0;
  for (std::size_t column = 0;
       column < columns && pivot_row < rows; ++column) {
    std::size_t pivot = pivot_row;
    while (pivot < rows && a[pivot][column].is_zero()) ++pivot;
    if (pivot == rows) continue;
    std::swap(a[pivot], a[pivot_row]);
    const BigInt pivot_value = a[pivot_row][column];
    for (std::size_t i = pivot_row + 1; i < rows; ++i) {
      if (a[i][column].is_zero()) continue;
      for (std::size_t j = column + 1; j < columns; ++j) {
        // Clear using the cross product; this stays exact without a
        // rational number type.  The row is allowed to grow, which is fine
        // for the modest dimensions of this library.
        a[i][j] = a[i][j] * pivot_value - a[i][column] * a[pivot_row][j];
      }
      a[i][column] = 0;
    }
    ++pivot_row;
  }
  return pivot_row;
}

static ReductionResult lll_reduce_exact_impl(const Matrix& basis,
                                             const ReductionOptions& options) {
  ReductionResult result;
  result.delta = options.delta;
  if (!(options.delta >= 0.25L && options.delta < 1.0L)) {
    result.error = make_error(
        ErrorCode::invalid_reduction_parameter,
        "delta must satisfy 0.25 <= delta < 1 for a terminating exact LLL");
    return result;
  }
  if (!options.size_reduce) {
    result.error = make_error(ErrorCode::invalid_reduction_parameter,
                              "size reduction cannot be disabled for an LLL "
                              "certificate");
    return result;
  }
  if (!validate_basis(basis, result.error)) return result;

  const std::size_t n = basis.size();
  Matrix reduced = basis;
  Matrix transform = options.compute_transform ? identity_matrix(n) : Matrix();

  IntegralGS gs;
  if (!gs.initialize(reduced, result.error)) return result;

  const BinaryRational delta = delta_as_rational(options.delta);
  auto& lambda = gs.lambda;
  auto& d = gs.d;

  std::uint64_t iterations = 0;
  std::size_t k = 1;
  while (k < n) {
    if (++iterations > options.max_iterations) {
      result.error = make_error(ErrorCode::arithmetic,
                                "LLL iteration limit exceeded");
      return result;
    }

    for (std::size_t ll = k; ll-- > 0;) {
      BigInt quotient = round_ratio(lambda[k][ll], d[ll + 1]);
      if (quotient.is_zero()) continue;
      add_scaled_row(reduced[k], reduced[ll], quotient);
      if (!transform.empty()) {
        add_scaled_row(transform[k], transform[ll], quotient);
      }
      lambda[k][ll] -= quotient * d[ll + 1];
      for (std::size_t j = 0; j < ll; ++j) {
        lambda[k][j] -= quotient * lambda[ll][j];
      }
      ++result.size_reduction_steps;
    }

    const BigInt right =
        d[k + 1] * d[k - 1] +
        lambda[k][k - 1] * lambda[k][k - 1];
    const BigInt left_scaled = delta.numerator * d[k] * d[k];
    if (right * delta.denominator >= left_scaled) {
      ++k;
      continue;
    }

    std::swap(reduced[k - 1], reduced[k]);
    if (!transform.empty()) std::swap(transform[k - 1], transform[k]);
    result.transform_determinant.negate();
    for (std::size_t j = 0; j < k - 1; ++j) {
      std::swap(lambda[k - 1][j], lambda[k][j]);
    }

    const BigInt old_dk = d[k];
    const BigInt D =
        d[k + 1] * d[k - 1] +
        lambda[k][k - 1] * lambda[k][k - 1];
    d[k] = divide_exact(D, old_dk, result.error);
    if (result.error) return result;

    for (std::size_t i = k + 1; i < n; ++i) {
      const BigInt old_left = lambda[i][k - 1];
      const BigInt old_right = lambda[i][k];
      const BigInt cross = lambda[k][k - 1];
      const BigInt new_left =
          divide_exact(old_right * d[k - 1] + cross * old_left, old_dk,
                       result.error);
      if (result.error) return result;
      const BigInt new_right =
          divide_exact(d[k + 1] * old_left - cross * old_right, old_dk,
                       result.error);
      if (result.error) return result;
      lambda[i][k - 1] = new_left;
      lambda[i][k] = new_right;
    }
    ++result.swap_steps;
    k = std::max<std::size_t>(k - 1, 1);
  }

  result.transform_determinant = 1;
  if (result.swap_steps & 1U) result.transform_determinant = -1;

  if (!satisfies_lll(reduced, delta, result.error)) {
    if (!result.error) {
      result.error = make_error(ErrorCode::arithmetic,
                                "internal LLL postcondition check failed");
    }
    return result;
  }

  result.basis = std::move(reduced);
  result.transform = std::move(transform);
  result.success = true;
  return result;
}

ReductionResult lll_reduce(const Matrix& basis,
                           const ReductionOptions& options) {
  ReductionResult validation;
  validation.delta = options.delta;
  if (!(options.delta >= 0.25L && options.delta < 1.0L)) {
    validation.error = make_error(
        ErrorCode::invalid_reduction_parameter,
        "delta must satisfy 0.25 <= delta < 1 for a terminating exact LLL");
    return validation;
  }
  if (!options.size_reduce) {
    validation.error = make_error(ErrorCode::invalid_reduction_parameter,
                                  "size reduction cannot be disabled for an LLL "
                                  "certificate");
    return validation;
  }
  if (!validate_basis(basis, validation.error)) return validation;
  if (options.force_exact_arithmetic) {
    return lll_reduce_exact_impl(basis, options);
  }

  std::size_t max_bits = 1;
  for (const auto& row : basis) {
    for (const auto& value : row) {
      max_bits = std::max(max_bits, value.bit_length());
    }
  }
  const std::size_t precision =
      std::max<std::size_t>(512, max_bits * 2 + 256);

  ReductionResult fast = lll_reduce_fast(basis, options, precision);
  if (fast.success) {
    if (basis.size() <= 32) {
      Error exact_error;
      const BinaryRational exact_delta = delta_as_rational(options.delta);
      if (satisfies_lll(fast.basis, exact_delta, exact_error)) return fast;
      fast.error = make_error(
          ErrorCode::arithmetic,
          "high-precision LLL failed the exact small-dimension certificate");
    } else {
      return fast;
    }
  }
  if (fast.error.code != ErrorCode::arithmetic || fast.basis.empty()) {
    return fast;
  }

  // A near-boundary Lovasz or size-reduction decision is rare.  Retry with
  // twice the working precision before falling back to the (slower but fully
  // integer) d/lambda LLL implementation.
  ReductionResult retry =
      lll_reduce_fast(basis, options, precision * 2);
  if (retry.success) return retry;

  const Matrix& work = retry.basis.empty() ? fast.basis : retry.basis;
  const Matrix& work_transform =
      retry.transform.empty() ? fast.transform : retry.transform;
  ReductionResult exact = lll_reduce_exact_impl(work, options);
  if (!exact.success) return exact;
  if (options.compute_transform && !work_transform.empty()) {
    exact.transform = multiply(exact.transform, work_transform);
    exact.transform_determinant =
        exact.transform_determinant * (retry.basis.empty()
                                           ? fast.transform_determinant
                                           : retry.transform_determinant);
  }
  return exact;
}

ReductionResult lll_reduce(const Matrix& basis, long double delta) {
  ReductionOptions options;
  options.delta = delta;
  return lll_reduce(basis, options);
}

ReductionResult lll_reduce(const Matrix& basis, double delta) {
  ReductionOptions options;
  options.delta = static_cast<long double>(delta);
  return lll_reduce(basis, options);
}

ReductionResult lll_reduce_or_throw(const Matrix& basis,
                                    const ReductionOptions& options) {
  ReductionResult result = lll_reduce(basis, options);
  if (!result.success) {
    throw std::invalid_argument(result.error.message);
  }
  return result;
}

ReductionCertificate certify_lll(const Matrix& original, const Matrix& reduced,
                                 const Matrix& transform, long double delta) {
  ReductionCertificate certificate;
  Error error;
  if (!validate_basis(original, error)) {
    certificate.error = std::move(error);
    return certificate;
  }
  if (!validate_basis(reduced, error)) {
    certificate.error = std::move(error);
    return certificate;
  }
  if (reduced.size() != original.size() ||
      reduced.front().size() != original.front().size() ||
      transform.size() != original.size()) {
    certificate.error =
        make_error(ErrorCode::dimension_mismatch, "certificate shape mismatch");
    return certificate;
  }
  for (const auto& row : transform) {
    if (row.size() != original.size()) {
      certificate.error =
          make_error(ErrorCode::dimension_mismatch, "transform is not square");
      return certificate;
    }
  }
  try {
    certificate.transform_matches = multiply(transform, original) == reduced;
    const BigInt transform_det = determinant(transform);
    certificate.unimodular =
        transform_det == BigInt(1) || transform_det == BigInt(-1);
    const BinaryRational rational_delta = delta_as_rational(delta);
    certificate.valid =
        satisfies_lll(reduced, rational_delta, certificate.error, &certificate) &&
        certificate.transform_matches && certificate.unimodular;
  } catch (const std::exception& exception) {
    certificate.error = make_error(ErrorCode::arithmetic, exception.what());
    certificate.valid = false;
  }
  return certificate;
}

NearestResult nearest_plane(const Matrix& reduced_basis, const Vector& target,
                            const NearestOptions& options) {
  return compute_nearest(reduced_basis, target, nullptr, options);
}

NearestResult nearest_plane(const Matrix& reduced_basis, const Vector& target,
                            const Matrix& transform,
                            const NearestOptions& options) {
  return compute_nearest(reduced_basis, target, &transform, options);
}

std::vector<NearestResult> nearest_plane_batch(
    const Matrix& reduced_basis, const std::vector<Vector>& targets,
    const NearestOptions& options) {
  std::vector<NearestResult> results;
  results.reserve(targets.size());
  if (targets.empty()) return results;

  NearestResult setup;
  if (!validate_nearest_inputs(reduced_basis, nullptr, options,
                               setup.error)) {
    for (std::size_t i = 0; i < targets.size(); ++i) {
      results.push_back(setup);
    }
    return results;
  }
  if (!vector_shape_ok(reduced_basis, targets.front(), setup.error)) {
    for (std::size_t i = 0; i < targets.size(); ++i) {
      results.push_back(setup);
    }
    return results;
  }
  BigFloat::set_precision(options.precision_bits);
  FloatGS gs;
  if (!compute_float_gs(reduced_basis, gs, setup.error)) {
    for (std::size_t i = 0; i < targets.size(); ++i) {
      results.push_back(setup);
    }
    return results;
  }
  for (const auto& target : targets) {
    results.push_back(solve_nearest_with_gso(reduced_basis, target, nullptr,
                                             options, gs));
  }
  return results;
}

std::vector<NearestResult> nearest_plane_batch(
    const Matrix& reduced_basis, const std::vector<Vector>& targets,
    const Matrix& transform, const NearestOptions& options) {
  std::vector<NearestResult> results;
  results.reserve(targets.size());
  if (targets.empty()) return results;

  NearestResult setup;
  if (!validate_nearest_inputs(reduced_basis, &transform, options,
                               setup.error)) {
    for (std::size_t i = 0; i < targets.size(); ++i) {
      results.push_back(setup);
    }
    return results;
  }
  if (!vector_shape_ok(reduced_basis, targets.front(), setup.error)) {
    for (std::size_t i = 0; i < targets.size(); ++i) {
      results.push_back(setup);
    }
    return results;
  }
  BigFloat::set_precision(options.precision_bits);
  FloatGS gs;
  if (!compute_float_gs(reduced_basis, gs, setup.error)) {
    for (std::size_t i = 0; i < targets.size(); ++i) {
      results.push_back(setup);
    }
    return results;
  }
  for (const auto& target : targets) {
    results.push_back(solve_nearest_with_gso(reduced_basis, target, &transform,
                                             options, gs));
  }
  return results;
}

}  // namespace lattice
