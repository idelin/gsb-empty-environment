#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "ccs/coulomb_contact_solver.hpp"
#include "sparse_cholesky.hpp"

namespace ccs {
namespace detail {

class MassOperator {
 public:
  MassOperator() = default;

  bool setup(const Problem& problem, std::string* error);

  std::uint32_t n() const { return n_; }
  bool uses_block_diagonal() const { return kind_ == 0; }

  void apply_inverse(const double* rhs, double* out) const;
  void apply(const double* x, double* out) const;
  const double* diagonal_inverse() const { return diag_inv_.data(); }

  // Blocks are exposed for the contact-block assembly path.
  const std::vector<std::uint32_t>& block_offsets() const {
    return block_offsets_;
  }
  const std::vector<double>& inverse_blocks() const { return inv_blocks_; }

 private:
  int kind_ = 0;
  std::uint32_t n_ = 0;

  std::vector<std::uint32_t> block_offsets_;
  std::vector<double> blocks_;
  std::vector<double> inv_blocks_;

  std::vector<std::uint32_t> row_ptr_;
  std::vector<std::uint32_t> col_ind_;
  std::vector<double> values_;
  SparseCholesky chol_;

  std::vector<double> diag_inv_;
};

bool dense_cholesky_inverse(std::uint32_t n, const double* a, double* inv,
                            double* l_work);

}  // namespace detail
}  // namespace ccs
