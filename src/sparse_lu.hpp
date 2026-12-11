#ifndef GSEIGS_SPARSE_LU_HPP
#define GSEIGS_SPARSE_LU_HPP

#include "gseigs/gseigs.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace gseigs::detail {

struct Permutation {
  std::vector<std::int32_t> order;
};

// Reverse Cuthill-McKee ordering of the union of the two sparsity patterns.
Permutation reverse_cuthill_mckee(const SparseMatrix& A, const SparseMatrix& B);

template <typename Scalar>
class SparseLU {
 public:
  bool factor(const SparseMatrix& A, const SparseMatrix& B, Complex sigma,
              double perturbation, Status& status, std::string* message);

  void solve(const Scalar* rhs, Scalar* x) const;
  void solve_adjoint(const Scalar* rhs, Scalar* x) const;

  template <typename Rhs>
  void solve_as(const Rhs* rhs, Rhs* x) const;
  template <typename Rhs>
  void solve_adjoint_as(const Rhs* rhs, Rhs* x) const;

  [[nodiscard]] std::size_t factor_nonzeros() const noexcept {
    return l_row_.size() + u_row_.size();
  }
  [[nodiscard]] std::size_t order() const noexcept { return n_; }

 private:
  std::int64_t n_ = 0;
  std::vector<std::int32_t> row_perm_;
  std::vector<std::int32_t> col_perm_;
  std::vector<double> row_scale_;
  std::vector<double> col_scale_;

  std::vector<std::int64_t> l_start_;
  std::vector<std::int32_t> l_row_;
  std::vector<Scalar> l_value_;
  std::vector<std::int64_t> u_start_;
  std::vector<std::int32_t> u_row_;
  std::vector<Scalar> u_value_;
  std::vector<Scalar> u_diag_;
};

template <typename Scalar>
void csr_matvec(const SparseMatrix& matrix, const Scalar* x, Scalar* y,
                bool transpose);

extern template class SparseLU<double>;
extern template class SparseLU<Complex>;
extern template void SparseLU<double>::solve_as<double>(const double*, double*) const;
extern template void SparseLU<double>::solve_as<Complex>(const Complex*, Complex*) const;
extern template void SparseLU<Complex>::solve_as<Complex>(const Complex*, Complex*) const;
extern template void SparseLU<double>::solve_adjoint_as<double>(const double*, double*) const;
extern template void SparseLU<double>::solve_adjoint_as<Complex>(const Complex*, Complex*) const;
extern template void SparseLU<Complex>::solve_adjoint_as<Complex>(const Complex*, Complex*) const;

}  // namespace gseigs::detail

#endif
