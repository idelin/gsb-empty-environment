#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace slp {

struct Triplet {
    int row;
    int col;
    double value;
};

// CSR matrix with a lazily built CSC view.  Both representations use 0-based
// indices.  The matrix is intentionally immutable after construction so the
// Newton solver can reuse its symbolic structure across iterations.
class SparseMatrix {
public:
    SparseMatrix() = default;
    SparseMatrix(int rows, int cols, std::vector<Triplet> triplets);
    SparseMatrix(int rows, int cols, std::vector<int> row_ptr,
                 std::vector<int> col_ind, std::vector<double> values);

    int rows() const noexcept { return rows_; }
    int cols() const noexcept { return cols_; }
    std::size_t nnz() const noexcept { return values_.size(); }

    const std::vector<int>& rowPtr() const noexcept { return row_ptr_; }
    const std::vector<int>& colInd() const noexcept { return col_ind_; }
    const std::vector<double>& values() const noexcept { return values_; }

    const std::vector<int>& colPtr() const;
    const std::vector<int>& rowInd() const;
    const std::vector<double>& colValues() const;

    int columnNnz(int col) const;
    std::vector<int> denseColumns(int minimum_nnz) const;

    // y = A * x.  x and y may not alias.
    void multiply(const double* x, double* y) const;
    std::vector<double> multiply(const std::vector<double>& x) const;

    // y = A^T * x.  x and y may not alias.
    void multiplyTranspose(const double* x, double* y) const;
    std::vector<double> multiplyTranspose(const std::vector<double>& x) const;

    bool finite() const;

private:
    void buildCsc() const;
    void validateShape() const;

    int rows_ = 0;
    int cols_ = 0;
    std::vector<int> row_ptr_;
    std::vector<int> col_ind_;
    std::vector<double> values_;

    mutable bool csc_built_ = false;
    mutable std::vector<int> col_ptr_;
    mutable std::vector<int> row_ind_;
    mutable std::vector<double> col_values_;
};

double vectorNormInf(const std::vector<double>& x);
double vectorNorm2(const std::vector<double>& x);
double dot(const std::vector<double>& a, const std::vector<double>& b);

}  // namespace slp
