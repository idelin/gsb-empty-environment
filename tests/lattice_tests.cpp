#include "lattice/lattice.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace {

using lattice::BigInt;
using lattice::Matrix;
using lattice::Vector;

BigInt random_big(std::mt19937_64& rng, unsigned limbs) {
  BigInt value = 0;
  for (unsigned i = 0; i < limbs; ++i) {
    value <<= 32;
    value += BigInt(static_cast<unsigned long long>(rng()));
  }
  if (rng() & 1) value.negate();
  return value;
}

void check_certificate(const Matrix& original, const Matrix& reduced,
                       const Matrix& transform, long double delta) {
  const auto certificate =
      lattice::certify_lll(original, reduced, transform, delta);
  if (!certificate.valid) {
    std::cerr << "certificate failed: " << certificate.error.message
              << " transform=" << certificate.transform_matches
              << " unimodular=" << certificate.unimodular
              << " size=" << certificate.size_reduced
              << " lovasz=" << certificate.lovasz_condition << "\n";
    std::abort();
  }
}

void test_bigint() {
  std::mt19937_64 rng(1234567);
  for (int trial = 0; trial < 1000; ++trial) {
    const long long a = static_cast<long long>(rng() >> 2) -
                        static_cast<long long>(rng() >> 2);
    const long long b = static_cast<long long>(rng() >> 3) + 1;
    const BigInt ba(a);
    const BigInt bb(b);
    assert((ba + bb).to_integral<long long>() == a + b);
    assert((ba - bb).to_integral<long long>() == a - b);
    if (b != 0) {
      const auto [q, r] = BigInt::divmod(ba, bb);
      assert(q.to_integral<long long>() == a / b);
      assert(r.to_integral<long long>() == a % b);
    }
  }
  BigInt huge("12345678901234567890123456789012345678901234567890");
  assert(BigInt(huge.to_string()) == huge);
  assert((huge - huge).is_zero());

  for (int trial = 0; trial < 200; ++trial) {
    const BigInt a = random_big(rng, 9);
    BigInt b = random_big(rng, 7);
    if (b.is_zero()) b = 1;
    const BigInt product = a * b;
    assert(product / b == a);
    assert(product % b == 0);
    const auto [q, r] = BigInt::divmod(a, b);
    assert(q * b + r == a);
    assert(r.abs() < b.abs());
    const BigInt shifted = a >> 37;
    assert((shifted << 37) <= a);
    assert(a < ((shifted + 1) << 37));
  }
}

void test_small_lll() {
  Matrix basis = {
      {1, 0, 0},
      {0, 1, 0},
      {0, 0, 1},
  };
  auto result = lattice::lll_reduce(basis, 0.99L);
  assert(result.success);
  check_certificate(basis, result.basis, result.transform, 0.99L);
  assert(result.transform_determinant == BigInt(1) ||
         result.transform_determinant == BigInt(-1));

  Matrix skewed = {
      {201, 37, -11},
      {99, 18, 5},
      {43, 8, 2},
  };
  auto reduced = lattice::lll_reduce(skewed, 0.75L);
  assert(reduced.success);
  check_certificate(skewed, reduced.basis, reduced.transform, 0.75L);

  lattice::ReductionOptions exact_options;
  exact_options.delta = 0.75L;
  exact_options.force_exact_arithmetic = true;
  auto exact = lattice::lll_reduce(skewed, exact_options);
  assert(exact.success);
  check_certificate(skewed, exact.basis, exact.transform, 0.75L);
}

void test_random_lll() {
  std::mt19937_64 rng(42);
  for (std::size_t n = 1; n <= 9; ++n) {
    for (int trial = 0; trial < 25; ++trial) {
      Matrix basis(n, Vector(n));
      for (auto& row : basis) {
        for (auto& value : row) value = random_big(rng, 2);
      }
      if (lattice::determinant(basis).is_zero()) continue;
      const long double delta = trial % 2 ? 0.75L : 0.99L;
      auto result = lattice::lll_reduce(basis, delta);
      assert(result.success);
      check_certificate(basis, result.basis, result.transform, delta);
    }
  }
}

void test_wide_and_extreme() {
  const BigInt scale = BigInt(1) << 220;
  Matrix basis = {
      {scale, 1, 0, 0},
      {0, scale, 1, 0},
      {0, 0, scale, 1},
      {1, -2, 3, scale},
  };
  auto result = lattice::lll_reduce(basis, 0.99L);
  assert(result.success);
  check_certificate(basis, result.basis, result.transform, 0.99L);

  Matrix rectangular = {
      {scale, 1, 0, 0, 0},
      {0, scale, 1, 0, 0},
      {0, 0, scale, 1, 0},
      {1, -2, 3, scale, 7},
  };
  auto rect_result = lattice::lll_reduce(rectangular, 0.99L);
  assert(rect_result.success);
  check_certificate(rectangular, rect_result.basis, rect_result.transform,
                    0.99L);
}

void test_adversarial_bases() {
  std::mt19937_64 rng(20261109);
  const std::size_t n = 12;
  const std::size_t m = 13;
  Vector common(m);
  for (auto& value : common) value = random_big(rng, 8);
  Matrix near_dependent(n, Vector(m));
  near_dependent[0] = common;
  for (std::size_t i = 1; i < n; ++i) {
    near_dependent[i] = common;
    const BigInt perturbation = BigInt(1) << static_cast<unsigned>(8 + i * 15);
    near_dependent[i][i] += perturbation;
    if (i & 1U) near_dependent[i][i].negate();
  }
  auto near_result = lattice::lll_reduce(near_dependent, 0.99L);
  assert(near_result.success);
  check_certificate(near_dependent, near_result.basis, near_result.transform,
                    0.99L);

  Matrix aspect(n, Vector(n));
  for (std::size_t i = 0; i < n; ++i) {
    aspect[i][i] = BigInt(1) << static_cast<unsigned>(4 + i * 20);
    for (std::size_t j = 0; j < i; ++j) {
      aspect[i][j] = random_big(rng, 1);
    }
  }
  auto aspect_result = lattice::lll_reduce(aspect, 0.75L);
  assert(aspect_result.success);
  check_certificate(aspect, aspect_result.basis, aspect_result.transform,
                    0.75L);

  Matrix dependent(n, Vector(n));
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t j = 0; j < n; ++j) dependent[i][j] = random_big(rng, 3);
  }
  dependent.back() = dependent.front();
  for (std::size_t j = 0; j < n; ++j) {
    dependent.back()[j] += dependent[1][j];
  }
  auto dependent_result = lattice::lll_reduce(dependent, 0.99L);
  assert(!dependent_result.success);
  assert(dependent_result.error.code == lattice::ErrorCode::rank_deficient);
}

void test_errors() {
  Matrix zero_row = {
      {1, 2, 3},
      {0, 0, 0},
  };
  auto zero = lattice::lll_reduce(zero_row);
  assert(!zero.success);
  assert(zero.error.code == lattice::ErrorCode::zero_row);

  Matrix dependent = {
      {1, 2, 3},
      {2, 4, 6},
  };
  auto dep = lattice::lll_reduce(dependent);
  assert(!dep.success);
  assert(dep.error.code == lattice::ErrorCode::rank_deficient);

  Matrix ragged = {{1, 2}, {3}};
  auto bad = lattice::lll_reduce(ragged);
  assert(!bad.success);
  assert(bad.error.code == lattice::ErrorCode::ragged_matrix);

  Matrix rank_one = {{1, 2, 3}, {2, 4, 6}};
  assert(lattice::rank(rank_one) == 1);
  Matrix rank_two = {{1, 2, 3}, {0, 1, 4}};
  assert(lattice::rank(rank_two) == 2);
}

void test_nearest() {
  Matrix basis = {
      {4, 1, 0},
      {1, 3, 0},
      {0, 0, 5},
  };
  auto reduced = lattice::lll_reduce(basis, 0.99L);
  assert(reduced.success);
  Vector coefficients = {3, -2, 7};
  Vector target(3, BigInt(0));
  for (std::size_t i = 0; i < coefficients.size(); ++i) {
    for (std::size_t j = 0; j < target.size(); ++j) {
      target[j] += coefficients[i] * reduced.basis[i][j];
    }
  }
  auto nearest =
      lattice::nearest_plane(reduced.basis, target, reduced.transform);
  assert(nearest.success);
  assert(nearest.residual_is_zero);
  assert(nearest.point == target);
  Vector expected_original(3, BigInt(0));
  for (std::size_t j = 0; j < 3; ++j) {
    for (std::size_t i = 0; i < 3; ++i) {
      expected_original[j] += coefficients[i] * reduced.transform[i][j];
    }
  }
  assert(nearest.original_coefficients == expected_original);

  std::vector<Vector> targets;
  for (int t = -3; t <= 3; ++t) {
    Vector target_t(3, BigInt(0));
    const Vector coefficients_t = {BigInt(t + 5), BigInt(2 * t - 1),
                                   BigInt(t * t)};
    for (std::size_t i = 0; i < coefficients_t.size(); ++i) {
      for (std::size_t j = 0; j < target_t.size(); ++j) {
        target_t[j] += coefficients_t[i] * reduced.basis[i][j];
      }
    }
    targets.push_back(std::move(target_t));
  }
  const auto batch = lattice::nearest_plane_batch(
      reduced.basis, targets, reduced.transform);
  assert(batch.size() == targets.size());
  for (std::size_t i = 0; i < batch.size(); ++i) {
    assert(batch[i].success);
    assert(batch[i].residual_is_zero);
    assert(batch[i].point == targets[i]);
  }

  const BigInt huge = BigInt(1) << 240;
  Vector huge_target = {huge + 1, -huge + 3, huge - 7};
  auto huge_nearest =
      lattice::nearest_plane(reduced.basis, huge_target, reduced.transform);
  assert(huge_nearest.success);
  assert(huge_nearest.distance_squared >= 0);
}

}  // namespace

int main() {
  test_bigint();
  test_small_lll();
  test_random_lll();
  test_wide_and_extreme();
  test_adversarial_bases();
  test_errors();
  test_nearest();
  std::cout << "lattice tests passed\n";
  return 0;
}
