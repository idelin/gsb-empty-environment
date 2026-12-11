#ifndef GSEIGS_GSEIGS_HPP
#define GSEIGS_GSEIGS_HPP

#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace gseigs {

using Complex = std::complex<double>;

enum class Status : int {
  ok = 0,
  invalid_dimensions,
  invalid_target_count,
  non_finite_input,
  invalid_sparsity,
  singular_matrix,
  factorization_failed,
  not_converged,
  numerical_failure,
  out_of_memory
};

const char* status_message(Status status) noexcept;

enum class Target : int {
  largest_magnitude = 0,
  nearest_shift
};

// Compressed sparse row matrix in double precision.  Columns inside a row
// need not be sorted on construction when from_triplets() is used.
struct SparseMatrix {
  std::int64_t rows = 0;
  std::int64_t cols = 0;
  std::vector<std::int64_t> row_ptr;
  std::vector<std::int64_t> col_ind;
  std::vector<double> values;

  SparseMatrix() = default;
  SparseMatrix(std::int64_t n,
               std::vector<std::int64_t> row_offsets,
               std::vector<std::int64_t> column_indices,
               std::vector<double> entries);
  SparseMatrix(std::int64_t nrows, std::int64_t ncols,
               std::vector<std::int64_t> row_offsets,
               std::vector<std::int64_t> column_indices,
               std::vector<double> entries);
  SparseMatrix(std::int64_t nrows, std::int64_t ncols,
               std::vector<std::int64_t> row_offsets,
               std::vector<int> column_indices,
               std::vector<double> entries);

  [[nodiscard]] std::int64_t order() const noexcept {
    return rows == cols ? rows : 0;
  }
  [[nodiscard]] std::int64_t nnz() const noexcept {
    return row_ptr.empty() ? 0 : row_ptr.back();
  }
};

struct Triplet {
  std::int64_t row = 0;
  std::int64_t col = 0;
  double value = 0.0;
};

// Sums duplicates, sorts column indices and removes explicit zeros.
Status make_sparse_matrix(std::int64_t rows, std::int64_t cols,
                          std::vector<Triplet> triplets,
                          SparseMatrix& out, std::string* error = nullptr) noexcept;

Status validate_matrix(const SparseMatrix& matrix, std::string* error = nullptr) noexcept;

struct Options {
  // Selection semantics:
  //   largest_magnitude : return the finite eigenvalues with largest
  //                       |lambda|.  Infinite eigenvalues induced by a
  //                       singular B are excluded.
  //   nearest_shift     : return the finite eigenvalues closest to `shift`.
  Complex shift{0.0, 0.0};
  Target target = Target::largest_magnitude;
  std::size_t num_eigenvalues = 6;

  // The returned generalized residual obeys
  //   ||A x - lambda B x|| / (||A x|| + |lambda| ||B x||) <= tolerance.
  double tolerance = 1.0e-12;

  // One restart is a Rayleigh-Ritz projection on a block Krylov subspace.
  std::size_t max_restarts = 12;
  // Zero selects a memory-conscious automatic dimension.
  std::size_t basis_size = 0;
  std::size_t block_size = 1;
  bool compute_left = true;
  // Used only when the requested shift makes A-shift*B numerically singular.
  // The perturbation is relative to a matrix norm estimate.
  double shift_perturbation = 1.0e-10;
};

struct SolverInfo {
  std::size_t restarts = 0;
  std::size_t matvecs = 0;
  std::size_t linear_solves = 0;
  std::size_t basis_dimension = 0;
  std::size_t factor_nonzeros = 0;
  Complex effective_shift{0.0, 0.0};
  double max_relative_residual = std::numeric_limits<double>::infinity();
  double max_relative_left_residual = std::numeric_limits<double>::infinity();
};

struct EigenResult {
  Status status = Status::ok;
  std::string message;
  std::vector<Complex> eigenvalues;
  std::vector<std::vector<Complex>> right_eigenvectors;
  std::vector<std::vector<Complex>> left_eigenvectors;
  SolverInfo info;

  [[nodiscard]] bool ok() const noexcept { return status == Status::ok; }
};

EigenResult solve(const SparseMatrix& A, const SparseMatrix& B,
                  const Options& options) noexcept;

EigenResult solve(const SparseMatrix& A, const SparseMatrix& B,
                  Complex shift, std::size_t num_eigenvalues,
                  Target target = Target::largest_magnitude) noexcept;

using SpectrumResult = EigenResult;
using SolverOptions = Options;

inline EigenResult generalized_eigen_solve(const SparseMatrix& A,
                                           const SparseMatrix& B,
                                           const Options& options) noexcept {
  return solve(A, B, options);
}

inline EigenResult solve_generalized_eigenproblem(const SparseMatrix& A,
                                                  const SparseMatrix& B,
                                                  const Options& options) noexcept {
  return solve(A, B, options);
}

inline EigenResult compute_generalized_eigenpairs(const SparseMatrix& A,
                                                  const SparseMatrix& B,
                                                  const Options& options) noexcept {
  return solve(A, B, options);
}

class GeneralizedEigenSolver {
 public:
  GeneralizedEigenSolver() = default;
  explicit GeneralizedEigenSolver(Options options)
      : options_(std::move(options)) {}

  [[nodiscard]] EigenResult solve(const SparseMatrix& A,
                                  const SparseMatrix& B) const noexcept {
    return gseigs::solve(A, B, options_);
  }

  void set_options(Options options) { options_ = std::move(options); }
  [[nodiscard]] const Options& options() const noexcept { return options_; }

 private:
  Options options_{};
};

}  // namespace gseigs

namespace spectral = gseigs;

#endif
