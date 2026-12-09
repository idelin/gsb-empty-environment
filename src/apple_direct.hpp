#pragma once

#include "sparse.hpp"

#include <cstdio>
#include <vector>

#if defined(__APPLE__)
#include <Accelerate/Accelerate.h>

namespace gsb::detail {

class AppleSparseCholesky {
public:
    AppleSparseCholesky() = default;
    ~AppleSparseCholesky() { cleanup(); }

    AppleSparseCholesky(const AppleSparseCholesky&) = delete;
    AppleSparseCholesky& operator=(const AppleSparseCholesky&) = delete;

    bool factor(const CanonicalSparse& matrix, double* factor_bytes = nullptr) {
        cleanup();
        const int n = matrix.n;
        SparseAttributes_t attributes{};
        attributes.kind = SparseSymmetric;
        attributes.triangle = SparseLowerTriangle;

        coordinate_rows_.reserve(matrix.index.size() / 2 + n);
        coordinate_cols_.reserve(matrix.index.size() / 2 + n);
        coordinate_values_.reserve(matrix.value.size() / 2 + n);
        for (int row = 0; row < n; ++row) {
            for (int k = matrix.offset[row]; k < matrix.offset[row + 1]; ++k) {
                const int col = matrix.index[k];
                if (col <= row) {
                    coordinate_rows_.push_back(row);
                    coordinate_cols_.push_back(col);
                    coordinate_values_.push_back(matrix.value[k]);
                }
            }
        }

        matrix_ = SparseConvertFromCoordinate(
            n, n, static_cast<long>(coordinate_rows_.size()), 1, attributes,
            coordinate_rows_.data(), coordinate_cols_.data(),
            coordinate_values_.data());
        if (matrix_.structure.columnStarts == nullptr || matrix_.data == nullptr) {
            return false;
        }

        factor_ = SparseFactor(SparseFactorizationCholesky, matrix_);
        if (factor_bytes != nullptr) {
            *factor_bytes = static_cast<double>(
                factor_.symbolicFactorization.factorSize_Double);
        }
        if (factor_.status < 0 || factor_.symbolicFactorization.status < 0) {
            cleanup_factor();
            return false;
        }
        valid_ = true;
        return true;
    }

    bool solve_block(const double* right_hand_side, double* solution,
                     int columns) const {
        if (!valid_ || columns <= 0) return false;
        SparseAttributes_t dense_attributes{};
        dense_attributes.kind = SparseOrdinary;
        DenseMatrix_Double b{matrix_.structure.rowCount, columns,
                            matrix_.structure.rowCount, dense_attributes,
                            const_cast<double*>(right_hand_side)};
        DenseMatrix_Double x{matrix_.structure.rowCount, columns,
                            matrix_.structure.rowCount, dense_attributes,
                            solution};
        SparseSolve(factor_, b, x);
        return true;
    }

    std::size_t factor_storage_bytes() const {
        return factor_.symbolicFactorization.factorSize_Double;
    }

    void cleanup() {
        cleanup_factor();
        if (matrix_.data != nullptr || matrix_.structure.columnStarts != nullptr) {
            SparseCleanup(matrix_);
        }
        matrix_ = SparseMatrix_Double{};
        coordinate_rows_.clear();
        coordinate_cols_.clear();
        coordinate_values_.clear();
        valid_ = false;
    }

private:
    void cleanup_factor() {
        if (factor_.status != 0 || factor_.numericFactorization != nullptr ||
            factor_.symbolicFactorization.factorization != nullptr) {
            SparseCleanup(factor_);
        }
        factor_ = SparseOpaqueFactorization_Double{};
    }

    bool valid_ = false;
    SparseMatrix_Double matrix_{};
    SparseOpaqueFactorization_Double factor_{};
    std::vector<int> coordinate_rows_;
    std::vector<int> coordinate_cols_;
    std::vector<double> coordinate_values_;
};

inline bool apple_cholesky_is_positive_definite(const CanonicalSparse& mass) {
    AppleSparseCholesky factor;
    return factor.factor(mass);
}

}  // namespace gsb::detail
#endif
