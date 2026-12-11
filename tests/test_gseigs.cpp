#include "gseigs/gseigs.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <numeric>
#include <string>
#include <vector>

namespace {

gseigs::SparseMatrix diagonal(const std::vector<double>& diagonal_values) {
  const std::int64_t n = static_cast<std::int64_t>(diagonal_values.size());
  std::vector<gseigs::Triplet> triplets;
  triplets.reserve(static_cast<std::size_t>(n));
  for (std::int64_t i = 0; i < n; ++i) {
    triplets.push_back({i, i, diagonal_values[static_cast<std::size_t>(i)]});
  }
  gseigs::SparseMatrix matrix;
  const gseigs::Status status =
      gseigs::make_sparse_matrix(n, n, std::move(triplets), matrix);
  if (status != gseigs::Status::ok) {
    std::abort();
  }
  return matrix;
}

gseigs::SparseMatrix tridiagonal(std::int64_t n, double diagonal_value,
                                 double off_diagonal) {
  std::vector<gseigs::Triplet> triplets;
  triplets.reserve(static_cast<std::size_t>(3 * n));
  for (std::int64_t i = 0; i < n; ++i) {
    triplets.push_back({i, i, diagonal_value});
    if (i + 1 < n) {
      triplets.push_back({i, i + 1, off_diagonal});
      triplets.push_back({i + 1, i, off_diagonal});
    }
  }
  gseigs::SparseMatrix matrix;
  const gseigs::Status status =
      gseigs::make_sparse_matrix(n, n, std::move(triplets), matrix);
  if (status != gseigs::Status::ok) {
    std::abort();
  }
  return matrix;
}

double residual(const gseigs::SparseMatrix& A, const gseigs::SparseMatrix& B,
                const std::vector<std::complex<double>>& x,
                std::complex<double> lambda, bool left) {
  const std::size_t n = x.size();
  std::vector<std::complex<double>> ax(n);
  std::vector<std::complex<double>> bx(n);
  auto multiply = [&](const gseigs::SparseMatrix& matrix,
                      std::vector<std::complex<double>>& out) {
    std::fill(out.begin(), out.end(), 0.0);
    for (std::size_t row = 0; row < n; ++row) {
      for (std::int64_t p = matrix.row_ptr[row]; p < matrix.row_ptr[row + 1];
           ++p) {
        const std::size_t column =
            static_cast<std::size_t>(matrix.col_ind[static_cast<std::size_t>(p)]);
        const double value = matrix.values[static_cast<std::size_t>(p)];
        if (!left) {
          out[row] += value * x[column];
        } else {
          out[column] += value * x[row];
        }
      }
    }
  };
  multiply(A, ax);
  multiply(B, bx);
  double numerator = 0.0;
  double denominator = 0.0;
  for (std::size_t i = 0; i < n; ++i) {
    const std::complex<double> target =
        left ? std::conj(lambda) : lambda;
    numerator += std::norm(ax[i] - target * bx[i]);
    denominator += std::norm(ax[i]);
  }
  double bx_norm = 0.0;
  for (const auto value : bx) {
    bx_norm += std::norm(value);
  }
  denominator += std::norm(lambda) * bx_norm;
  return std::sqrt(numerator / denominator);
}

int failures = 0;

void check(bool condition, const std::string& message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

void test_validation() {
  gseigs::SparseMatrix A = diagonal({1.0, 2.0});
  gseigs::SparseMatrix B = diagonal({1.0, 1.0});
  gseigs::Options options;
  options.num_eigenvalues = 3;
  check(gseigs::solve(A, B, options).status ==
            gseigs::Status::invalid_target_count,
        "target count validation");
  options.num_eigenvalues = 1;
  A.values[0] = std::numeric_limits<double>::quiet_NaN();
  check(gseigs::solve(A, B, options).status ==
            gseigs::Status::non_finite_input,
        "non-finite validation");

  A.values[0] = 1.0;
  options.num_eigenvalues = 0;
  check(gseigs::solve(A, B, options).status ==
            gseigs::Status::invalid_target_count,
        "zero target count validation");

  options.num_eigenvalues = 1;
  options.shift = {0.0, std::numeric_limits<double>::infinity()};
  options.target = gseigs::Target::nearest_shift;
  check(gseigs::solve(A, B, options).status ==
            gseigs::Status::non_finite_input,
        "non-finite shift validation");

  gseigs::SparseMatrix bad = A;
  bad.row_ptr[1] = 100;
  check(gseigs::solve(bad, B, options).status ==
            gseigs::Status::invalid_sparsity,
        "bad CSR validation");

  gseigs::SparseMatrix rectangular(3, 2, {0, 1, 1, 1},
                                   std::vector<int>{0}, {1.0});
  options.shift = 0.0;
  options.target = gseigs::Target::largest_magnitude;
  check(gseigs::solve(rectangular, B, options).status ==
            gseigs::Status::invalid_dimensions,
        "rectangular matrix validation");
}

void test_diagonal_generalized() {
  const std::vector<double> numerator = {1.0, 2.0, 3.0, 4.0, 5.0,
                                         6.0, 7.0, 8.0, 9.0, 10.0};
  const std::vector<double> denominator = {2.0, 2.0, 2.0, 2.0, 1.0,
                                           1.0, 1.0, 1.0, 1.0, 1.0};
  const gseigs::SparseMatrix A = diagonal(numerator);
  const gseigs::SparseMatrix B = diagonal(denominator);
  gseigs::Options options;
  options.num_eigenvalues = 4;
  options.target = gseigs::Target::largest_magnitude;
  options.tolerance = 1.0e-12;
  const gseigs::EigenResult result = gseigs::solve(A, B, options);
  if (!result.ok()) {
    std::cerr << "diagonal status " << static_cast<int>(result.status) << " "
              << result.message << " nfound " << result.eigenvalues.size()
              << " maxr " << result.info.max_relative_residual << " maxl "
              << result.info.max_relative_left_residual << '\n';
  }
  check(result.status == gseigs::Status::ok, "diagonal solve status");
  check(result.eigenvalues.size() == 4, "diagonal pair count");
  if (result.eigenvalues.size() == 4) {
    check(std::abs(result.eigenvalues[0] - 10.0) < 1.0e-10,
          "largest diagonal eigenvalue");
    check(std::abs(result.eigenvalues[1] - 9.0) < 1.0e-10,
          "second diagonal eigenvalue");
    for (std::size_t i = 0; i < 4; ++i) {
      check(residual(A, B, result.right_eigenvectors[i],
                     result.eigenvalues[i], false) < 1.0e-11,
            "diagonal right residual");
      check(residual(A, B, result.left_eigenvectors[i],
                     result.eigenvalues[i], true) < 1.0e-11,
            "diagonal left residual");
    }
  }
}

void test_singular_mass() {
  const gseigs::SparseMatrix A =
      diagonal({8.0, 6.0, 4.0, 2.0, 1.0, 3.0, 5.0, 7.0});
  const gseigs::SparseMatrix B =
      diagonal({1.0, 1.0, 1.0, 1.0, 0.0, 0.0, 0.0, 0.0});
  gseigs::Options options;
  options.num_eigenvalues = 3;
  const gseigs::EigenResult result = gseigs::solve(A, B, options);
  if (!result.ok()) {
    std::cerr << "singular status " << static_cast<int>(result.status) << " "
              << result.message << " nfound " << result.eigenvalues.size()
              << " maxr " << result.info.max_relative_residual << '\n';
  }
  check(result.status == gseigs::Status::ok, "singular mass status");
  check(result.eigenvalues.size() == 3, "singular mass count");
  if (result.eigenvalues.size() == 3) {
    check(std::abs(result.eigenvalues[0] - 8.0) < 1.0e-9,
          "singular mass largest finite mode");
    check(std::abs(result.eigenvalues[2] - 4.0) < 1.0e-9,
          "singular mass finite filtering");
  }
}

void test_large_diagonal_singular_mass() {
  const std::int64_t n = 300;
  std::vector<double> a_values(static_cast<std::size_t>(n));
  std::vector<double> b_values(static_cast<std::size_t>(n), 1.0);
  for (std::int64_t i = 0; i < n; ++i) {
    a_values[static_cast<std::size_t>(i)] = static_cast<double>(i + 1);
    if (i % 4 == 0) {
      b_values[static_cast<std::size_t>(i)] = 0.0;
    }
  }
  const gseigs::SparseMatrix A = diagonal(a_values);
  const gseigs::SparseMatrix B = diagonal(b_values);
  gseigs::Options options;
  options.num_eigenvalues = 8;
  const gseigs::EigenResult result = gseigs::solve(A, B, options);
  check(result.status == gseigs::Status::ok,
        "large singular diagonal status");
  if (result.eigenvalues.size() == 8) {
    check(std::abs(result.eigenvalues[0] - 300.0) < 1.0e-12,
          "large singular diagonal top mode");
  }
}

void test_conjugate_pair() {
  std::vector<gseigs::Triplet> triplets = {
      {0, 0, 0.0}, {0, 1, -1.0}, {1, 0, 1.0}, {1, 1, 0.0}};
  gseigs::SparseMatrix A;
  gseigs::make_sparse_matrix(2, 2, std::move(triplets), A);
  const gseigs::SparseMatrix B = diagonal({1.0, 1.0});
  gseigs::Options options;
  options.num_eigenvalues = 2;
  const gseigs::EigenResult result = gseigs::solve(A, B, options);
  if (!result.ok()) {
    std::cerr << "nearest status " << static_cast<int>(result.status) << " "
              << result.message << " nfound " << result.eigenvalues.size()
              << " maxr " << result.info.max_relative_residual << '\n';
  }
  check(result.status == gseigs::Status::ok, "conjugate pair status");
  if (result.eigenvalues.size() == 2) {
    const double magnitude = std::abs(result.eigenvalues[0]);
    check(std::abs(magnitude - 1.0) < 1.0e-10, "conjugate pair magnitude");
    check(residual(A, B, result.right_eigenvectors[0],
                   result.eigenvalues[0], false) < 1.0e-11,
          "conjugate pair residual");
  }
}

void test_nearest_shift() {
  const std::vector<double> values = {0.0, 1.0, 2.0, 3.0, 4.0,
                                      5.0, 6.0, 7.0, 8.0, 9.0};
  const gseigs::SparseMatrix A = diagonal(values);
  const gseigs::SparseMatrix B = diagonal(std::vector<double>(10, 1.0));
  gseigs::Options options;
  options.target = gseigs::Target::nearest_shift;
  options.shift = {4.2, 0.4};
  options.num_eigenvalues = 3;
  const gseigs::EigenResult result = gseigs::solve(A, B, options);
  if (!result.ok()) {
    std::cerr << "repeated status " << static_cast<int>(result.status) << " "
              << result.message << " nfound " << result.eigenvalues.size()
              << " maxr " << result.info.max_relative_residual << " maxl "
              << result.info.max_relative_left_residual << '\n';
  }
  check(result.status == gseigs::Status::ok, "nearest shift status");
  if (result.eigenvalues.size() == 3) {
    check(std::abs(result.eigenvalues[0] - 4.0) < 1.0e-9,
          "nearest shift first");
    check(std::abs(result.eigenvalues[1] - 5.0) < 1.0e-9,
          "nearest shift second");
  }
}

void test_repeated_eigenvalues() {
  const gseigs::SparseMatrix A =
      diagonal({9.0, 9.0, 9.0, 9.0, 5.0, 5.0, 5.0, 5.0,
                2.0, 2.0, 2.0, 2.0, 1.0, 1.0, 1.0, 1.0});
  const gseigs::SparseMatrix B = diagonal(std::vector<double>(16, 1.0));
  gseigs::Options options;
  options.num_eigenvalues = 8;
  options.tolerance = 1.0e-12;
  const gseigs::EigenResult result = gseigs::solve(A, B, options);
  if (!result.ok()) {
    std::cerr << "nonsymmetric status " << static_cast<int>(result.status)
              << " " << result.message << " nfound "
              << result.eigenvalues.size() << " maxr "
              << result.info.max_relative_residual << " maxl "
              << result.info.max_relative_left_residual << '\n';
  }
  check(result.status == gseigs::Status::ok, "repeated eigenvalue status");
  if (result.eigenvalues.size() == 8) {
    int count_nine = 0;
    int count_five = 0;
    for (const auto value : result.eigenvalues) {
      if (std::abs(value - 9.0) < 1.0e-8) {
        ++count_nine;
      }
      if (std::abs(value - 5.0) < 1.0e-8) {
        ++count_five;
      }
    }
    check(count_nine == 4, "repeated multiplicity 4");
    check(count_five == 4, "next repeated multiplicity 4");
  }
}

void test_nonsymmetric() {
  const std::int64_t n = 40;
  const gseigs::SparseMatrix A = tridiagonal(n, 2.0, -1.0);
  const gseigs::SparseMatrix B = diagonal(std::vector<double>(n, 1.0));
  gseigs::Options options;
  options.num_eigenvalues = 6;
  options.tolerance = 1.0e-12;
  const gseigs::EigenResult result = gseigs::solve(A, B, options);
  if (!result.ok()) {
    std::cerr << "nonsymmetric status " << static_cast<int>(result.status)
              << " " << result.message << " nfound "
              << result.eigenvalues.size() << " maxr "
              << result.info.max_relative_residual << " maxl "
              << result.info.max_relative_left_residual << '\n';
    for (const auto value : result.eigenvalues) {
      std::cerr << "  eig " << value << '\n';
    }
  }
  check(result.status == gseigs::Status::ok, "nonsymmetric status");
  if (result.status == gseigs::Status::ok) {
    for (std::size_t i = 0; i < result.eigenvalues.size(); ++i) {
      check(residual(A, B, result.right_eigenvectors[i],
                     result.eigenvalues[i], false) < 1.0e-11,
            "nonsymmetric right residual");
      check(residual(A, B, result.left_eigenvectors[i],
                     result.eigenvalues[i], true) < 1.0e-11,
            "nonsymmetric left residual");
    }
  }
}

void test_high_nonnormality() {
  const std::int64_t n = 48;
  std::vector<gseigs::Triplet> triplets;
  for (std::int64_t i = 0; i < n; ++i) {
    triplets.push_back({i, i, 1.0 + static_cast<double>(i)});
    if (i + 1 < n) {
      triplets.push_back({i, i + 1, 30.0});
    }
  }
  gseigs::SparseMatrix A;
  gseigs::make_sparse_matrix(n, n, std::move(triplets), A);
  const gseigs::SparseMatrix B = diagonal(std::vector<double>(n, 1.0));
  gseigs::Options options;
  options.num_eigenvalues = 5;
  options.tolerance = 1.0e-11;
  const gseigs::EigenResult result = gseigs::solve(A, B, options);
  if (!result.ok()) {
    std::cerr << "nonnormal status " << static_cast<int>(result.status) << " "
              << result.message << " maxr "
              << result.info.max_relative_residual << " maxl "
              << result.info.max_relative_left_residual << '\n';
    for (const auto value : result.eigenvalues) {
      std::cerr << "  eig " << value << '\n';
    }
  }
  check(result.status == gseigs::Status::ok, "high nonnormality status");
  if (result.status == gseigs::Status::ok) {
    for (std::size_t i = 0; i < result.eigenvalues.size(); ++i) {
      check(residual(A, B, result.right_eigenvectors[i],
                     result.eigenvalues[i], false) < 1.1e-11,
            "nonnormal right residual");
      check(residual(A, B, result.left_eigenvectors[i],
                     result.eigenvalues[i], true) < 1.1e-11,
            "nonnormal left residual");
    }
  }
}

void test_generalized_nonsingular_mass() {
  const std::int64_t n = 36;
  const gseigs::SparseMatrix A = tridiagonal(n, 3.0, -1.0);
  const gseigs::SparseMatrix B = tridiagonal(n, 5.0, 0.5);
  gseigs::Options options;
  options.num_eigenvalues = 6;
  options.tolerance = 1.0e-11;
  const gseigs::EigenResult result = gseigs::solve(A, B, options);
  check(result.status == gseigs::Status::ok,
        "generalized nonsingular mass status");
  if (result.status == gseigs::Status::ok) {
    for (std::size_t i = 0; i < result.eigenvalues.size(); ++i) {
      check(residual(A, B, result.right_eigenvectors[i],
                     result.eigenvalues[i], false) < 1.1e-11,
            "generalized mass right residual");
      check(residual(A, B, result.left_eigenvectors[i],
                     result.eigenvalues[i], true) < 1.1e-11,
            "generalized mass left residual");
    }
  }
}

void test_complex_shift_rotation_blocks() {
  const std::int64_t n = 12;
  std::vector<gseigs::Triplet> triplets;
  for (std::int64_t block = 0; block < n / 2; ++block) {
    const std::int64_t i = 2 * block;
    const double frequency = 1.0 + 0.5 * static_cast<double>(block);
    triplets.push_back({i, i, 1.0});
    triplets.push_back({i + 1, i + 1, 1.0});
    triplets.push_back({i, i + 1, -frequency});
    triplets.push_back({i + 1, i, frequency});
  }
  gseigs::SparseMatrix A;
  gseigs::make_sparse_matrix(n, n, std::move(triplets), A);
  const gseigs::SparseMatrix B = diagonal(std::vector<double>(n, 1.0));
  gseigs::Options options;
  options.target = gseigs::Target::nearest_shift;
  options.shift = {1.0, 3.1};
  options.num_eigenvalues = 2;
  options.tolerance = 1.0e-11;
  const gseigs::EigenResult result = gseigs::solve(A, B, options);
  check(result.status == gseigs::Status::ok, "complex shift status");
  if (result.status == gseigs::Status::ok) {
    for (std::size_t i = 0; i < result.eigenvalues.size(); ++i) {
      check(residual(A, B, result.right_eigenvectors[i],
                     result.eigenvalues[i], false) < 1.1e-11,
            "complex shift right residual");
      check(residual(A, B, result.left_eigenvectors[i],
                     result.eigenvalues[i], true) < 1.1e-11,
            "complex shift left residual");
    }
  }
}

}  // namespace

int main() {
  test_validation();
  test_diagonal_generalized();
  test_singular_mass();
  test_large_diagonal_singular_mass();
  test_conjugate_pair();
  test_nearest_shift();
  test_repeated_eigenvalues();
  test_nonsymmetric();
  test_high_nonnormality();
  test_generalized_nonsingular_mass();
  test_complex_shift_rotation_blocks();
  if (failures != 0) {
    std::cerr << failures << " test(s) failed\n";
    return 1;
  }
  std::cout << "all tests passed\n";
  return 0;
}
