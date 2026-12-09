#pragma once

#include <cstdint>
#include <vector>

namespace ccs {
namespace detail {

// Sparse Cholesky factorization for a symmetric positive-definite matrix in
// CSR form. The structural analysis is performed once; numeric_factor() may be
// called repeatedly with the same nonzero pattern. The implementation uses a
// reverse Cuthill-McKee ordering and an up-looking row Cholesky factorization
// with symbolic fill. All storage is allocated by analyze().
class SparseCholesky {
 public:
  SparseCholesky() = default;

  // row_ptr/col_ind/values describe a symmetric matrix. Both triangles must be
  // present. Duplicate entries are summed.
  bool analyze(std::uint32_t n, const std::uint32_t* row_ptr,
               const std::uint32_t* col_ind, const double* values);

  // Numeric factorization using the pattern supplied to analyze(). values may
  // differ from the analyze call, but the sparsity pattern must be identical.
  bool numeric_factor(const std::uint32_t* row_ptr,
                      const std::uint32_t* col_ind, const double* values,
                      double diagonal_shift = 0.0);

  void solve(const double* rhs, double* x) const;

  std::uint32_t n() const { return n_; }
  std::uint64_t factor_nonzeros() const { return lx_row_.size(); }
  double diagonal_min() const { return diag_min_; }

 private:
  std::uint32_t n_ = 0;

  std::vector<std::uint32_t> perm_;   // new index -> old index
  std::vector<std::uint32_t> iperm_;  // old index -> new index

  // Lower triangle of the permuted matrix, row-wise sorted.
  std::vector<std::uint32_t> ap_;
  std::vector<std::uint32_t> ai_;
  std::vector<double> ax_;

  // Row pattern and numeric values of L, including the diagonal as the last
  // entry of each row.
  std::vector<std::uint32_t> lp_row_;
  std::vector<std::uint32_t> li_row_;
  std::vector<double> lx_row_;
  std::vector<double> diag_;
  std::vector<std::uint32_t> row_off_; // position of diagonal in each row

  // Column form of L (same entries) for the transpose solve.
  std::vector<std::uint32_t> lp_col_;
  std::vector<std::uint32_t> li_col_;
  std::vector<double> lx_col_;
  std::vector<std::uint32_t> row_to_col_pos_;

  // Maps each lower-triangular entry of the original CSR input to its storage
  // position in the permuted lower triangle.
  std::vector<std::uint32_t> orig_to_perm_pos_;

  mutable std::vector<double> work_;
  mutable std::vector<double> gamma_;
  mutable std::vector<std::uint32_t> gamma_tag_;
  mutable std::uint32_t factor_token_ = 0;

  double diag_min_ = 0.0;
};

}  // namespace detail
}  // namespace ccs
