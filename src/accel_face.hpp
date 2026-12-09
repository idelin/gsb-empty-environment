// Apple Accelerate Sparse backend for the face linear solves.  Used when
// BOXQP_HAVE_ACCELERATE is defined (CMake enables it on Apple platforms).
// The active-set logic stays backend independent; this adapter only factors
// and solves a symmetric positive (semi)definite CSC face system.
#pragma once

#if defined(BOXQP_HAVE_ACCELERATE) && defined(__APPLE__)

#include <Accelerate/Accelerate.h>

#include "face_solver.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace boxqp::core {

class AccelerateFaceSolver : public FaceSolver {
public:
  bool factor(const CscMatrix& a, bool& indefinite) override {
    n_ = a.n;
    indefinite = false;
    ptr_.assign(n_ + 1, 0);
    for (int k = 0; k < n_; ++k) {
      int cnt = 0;
      for (int p = a.col_ptr[k]; p < a.col_ptr[k + 1]; ++p)
        if (a.row_idx[p] >= k) ++cnt;
      ptr_[k + 1] = ptr_[k] + cnt;
    }
    const int lnz = static_cast<int>(ptr_[n_]);
    ri_.resize(lnz);
    dv_.resize(lnz);
    std::vector<long> cur = ptr_;
    for (int k = 0; k < n_; ++k) {
      for (int p = a.col_ptr[k]; p < a.col_ptr[k + 1]; ++p) {
        const int r = a.row_idx[p];
        if (r >= k) {
          const long q = cur[k]++;
          ri_[q] = r;
          dv_[q] = a.values[p];
        }
      }
    }
    mat_ = SparseMatrix_Double{};
    mat_.data = dv_.data();
    mat_.structure.rowCount = n_;
    mat_.structure.columnCount = n_;
    mat_.structure.columnStarts = ptr_.data();
    mat_.structure.rowIndices = ri_.data();
    mat_.structure.blockSize = 1;
    mat_.structure.attributes.transpose = false;
    mat_.structure.attributes.triangle = SparseLowerTriangle;
    mat_.structure.attributes.kind = SparseSymmetric;
    mat_.structure.attributes._allocatedBySparse = false;

    cleanup();
    fac_ = SparseFactor(SparseFactorizationLDLTUnpivoted, mat_);
    have_fac_ = true;
    if (fac_.status != 0) {
      indefinite = true;
      return false;
    }
    return true;
  }

  void solve(const double* b, double* x) override {
    for (int i = 0; i < n_; ++i) x[i] = b[i];
    DenseMatrix_Double XB{n_, 1, n_, SparseAttributes_t{}, x};
    SparseSolve(fac_, XB);
  }

  double refine(const CscMatrix& a, const double* rhs,
                std::vector<double>& z, int max_passes,
                double rel_tol) override {
    const int m = n_;
    std::vector<double> residual(m), correction(m);
    double final_rn = 0.0;
    for (int pass = 0; pass < max_passes; ++pass) {
      double bnorm = 0.0;
      for (int i = 0; i < m; ++i) {
        residual[i] = rhs[i];
        bnorm = std::max(bnorm, std::abs(rhs[i]));
      }
      for (int j = 0; j < m; ++j) {
        const double zj = z[j];
        for (int p = a.col_ptr[j]; p < a.col_ptr[j + 1]; ++p)
          residual[a.row_idx[p]] -= a.values[p] * zj;
      }
      double rn = 0.0;
      for (int i = 0; i < m; ++i) rn = std::max(rn, std::abs(residual[i]));
      final_rn = rn;
      if (rn <= rel_tol * std::max(1.0, bnorm)) break;
      solve(residual.data(), correction.data());
      for (int i = 0; i < m; ++i) z[i] += correction[i];
    }
    return final_rn;
  }

  long long factor_nnz() const { return static_cast<long long>(ri_.size()); }

  ~AccelerateFaceSolver() override { cleanup(); }

private:
  void cleanup() {
    if (have_fac_) {
      SparseCleanup(fac_);
      have_fac_ = false;
    }
  }

  int n_ = 0;
  std::vector<long> ptr_;
  std::vector<int> ri_;
  std::vector<double> dv_;
  SparseMatrix_Double mat_{};
  SparseOpaqueFactorization_Double fac_{};
  bool have_fac_ = false;
};

} // namespace boxqp::core

#endif // BOXQP_HAVE_ACCELERATE && __APPLE__
