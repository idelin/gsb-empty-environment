#include "sparse_lp/sparse_matrix.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace slp {

SparseMatrix::SparseMatrix(int rows, int cols, std::vector<Triplet> triplets)
    : rows_(rows), cols_(cols) {
    if (rows < 0 || cols < 0) {
        throw std::invalid_argument("SparseMatrix dimensions must be non-negative");
    }

    std::sort(triplets.begin(), triplets.end(), [](const Triplet& a, const Triplet& b) {
        if (a.row != b.row) return a.row < b.row;
        return a.col < b.col;
    });

    std::vector<Triplet> unique_triplets;
    unique_triplets.reserve(triplets.size());
    for (std::size_t k = 0; k < triplets.size();) {
        const Triplet& first = triplets[k];
        double sum = 0.0;
        std::size_t end = k;
        while (end < triplets.size() && triplets[end].row == first.row &&
               triplets[end].col == first.col) {
            sum += triplets[end].value;
            ++end;
        }
        unique_triplets.push_back({first.row, first.col, sum});
        k = end;
    }

    row_ptr_.assign(static_cast<std::size_t>(rows_) + 1, 0);
    for (const Triplet& t : unique_triplets) {
        if (t.row < 0 || t.row >= rows_ || t.col < 0 || t.col >= cols_) {
            throw std::out_of_range("SparseMatrix triplet index is out of range");
        }
        if (std::isnan(t.value) || std::isinf(t.value)) {
            throw std::invalid_argument("SparseMatrix entries must be finite");
        }
        row_ptr_[static_cast<std::size_t>(t.row) + 1]++;
    }
    for (int r = 0; r < rows_; ++r) {
        row_ptr_[r + 1] += row_ptr_[r];
    }

    col_ind_.resize(unique_triplets.size());
    values_.resize(unique_triplets.size());
    std::vector<int> cursor = row_ptr_;
    for (const Triplet& t : unique_triplets) {
        const int position = cursor[t.row]++;
        col_ind_[position] = t.col;
        values_[position] = t.value;
    }

    for (int r = 0; r < rows_; ++r) {
        if (cursor[r] != row_ptr_[r + 1]) {
            throw std::runtime_error("internal CSR assembly error");
        }
    }
    validateShape();
}

SparseMatrix::SparseMatrix(int rows, int cols, std::vector<int> row_ptr,
                           std::vector<int> col_ind, std::vector<double> values)
    : rows_(rows),
      cols_(cols),
      row_ptr_(std::move(row_ptr)),
      col_ind_(std::move(col_ind)),
      values_(std::move(values)) {
    validateShape();
}

void SparseMatrix::validateShape() const {
    if (row_ptr_.size() != static_cast<std::size_t>(rows_) + 1) {
        throw std::invalid_argument("CSR row pointer has invalid length");
    }
    if (col_ind_.size() != values_.size()) {
        throw std::invalid_argument("CSR index/value arrays have different lengths");
    }
    if (rows_ > 0 && (row_ptr_.front() != 0 || row_ptr_.back() != static_cast<int>(nnz()))) {
        throw std::invalid_argument("CSR row pointers must start at zero and end at nnz");
    }
    for (int r = 0; r < rows_; ++r) {
        if (row_ptr_[r] > row_ptr_[r + 1]) {
            throw std::invalid_argument("CSR row pointers must be non-decreasing");
        }
        for (int p = row_ptr_[r]; p < row_ptr_[r + 1]; ++p) {
            if (col_ind_[p] < 0 || col_ind_[p] >= cols_) {
                throw std::out_of_range("CSR column index is out of range");
            }
            if (!std::isfinite(values_[p])) {
                throw std::invalid_argument("CSR values must be finite");
            }
        }
    }
}

void SparseMatrix::buildCsc() const {
    col_ptr_.assign(static_cast<std::size_t>(cols_) + 1, 0);
    for (int col : col_ind_) {
        ++col_ptr_[static_cast<std::size_t>(col) + 1];
    }
    for (int c = 0; c < cols_; ++c) {
        col_ptr_[c + 1] += col_ptr_[c];
    }

    row_ind_.resize(nnz());
    col_values_.resize(nnz());
    std::vector<int> cursor = col_ptr_;
    for (int r = 0; r < rows_; ++r) {
        for (int p = row_ptr_[r]; p < row_ptr_[r + 1]; ++p) {
            const int c = col_ind_[p];
            const int q = cursor[c]++;
            row_ind_[q] = r;
            col_values_[q] = values_[p];
        }
    }

    for (int c = 0; c < cols_; ++c) {
        std::sort(row_ind_.begin() + col_ptr_[c],
                  row_ind_.begin() + col_ptr_[c + 1]);
        // Sort values together with indices by rebuilding through the CSR map is
        // unnecessary for the solver because only column-wise row lists and
        // aligned values are consumed; keep CSC entries in insertion order.
    }
    csc_built_ = true;
}

const std::vector<int>& SparseMatrix::colPtr() const {
    if (!csc_built_) buildCsc();
    return col_ptr_;
}

const std::vector<int>& SparseMatrix::rowInd() const {
    if (!csc_built_) buildCsc();
    return row_ind_;
}

const std::vector<double>& SparseMatrix::colValues() const {
    if (!csc_built_) buildCsc();
    return col_values_;
}

int SparseMatrix::columnNnz(int col) const {
    const auto& ptr = colPtr();
    return ptr[col + 1] - ptr[col];
}

std::vector<int> SparseMatrix::denseColumns(int minimum_nnz) const {
    const auto& ptr = colPtr();
    std::vector<int> result;
    for (int c = 0; c < cols_; ++c) {
        if (ptr[c + 1] - ptr[c] >= minimum_nnz) result.push_back(c);
    }
    return result;
}

void SparseMatrix::multiply(const double* x, double* y) const {
    std::fill(y, y + rows_, 0.0);
    for (int r = 0; r < rows_; ++r) {
        double sum = 0.0;
        for (int p = row_ptr_[r]; p < row_ptr_[r + 1]; ++p) {
            sum += values_[p] * x[col_ind_[p]];
        }
        y[r] = sum;
    }
}

std::vector<double> SparseMatrix::multiply(const std::vector<double>& x) const {
    if (static_cast<int>(x.size()) != cols_) {
        throw std::invalid_argument("A*x dimension mismatch");
    }
    std::vector<double> y(rows_);
    multiply(x.data(), y.data());
    return y;
}

void SparseMatrix::multiplyTranspose(const double* x, double* y) const {
    std::fill(y, y + cols_, 0.0);
    for (int r = 0; r < rows_; ++r) {
        const double xr = x[r];
        for (int p = row_ptr_[r]; p < row_ptr_[r + 1]; ++p) {
            y[col_ind_[p]] += values_[p] * xr;
        }
    }
}

std::vector<double> SparseMatrix::multiplyTranspose(const std::vector<double>& x) const {
    if (static_cast<int>(x.size()) != rows_) {
        throw std::invalid_argument("A^T*x dimension mismatch");
    }
    std::vector<double> y(cols_);
    multiplyTranspose(x.data(), y.data());
    return y;
}

bool SparseMatrix::finite() const {
    for (double v : values_) {
        if (!std::isfinite(v)) return false;
    }
    return true;
}

double vectorNormInf(const std::vector<double>& x) {
    double result = 0.0;
    for (double v : x) result = std::max(result, std::abs(v));
    return result;
}

double vectorNorm2(const std::vector<double>& x) {
    double sum = 0.0;
    for (double v : x) sum += v * v;
    return std::sqrt(sum);
}

double dot(const std::vector<double>& a, const std::vector<double>& b) {
    if (a.size() != b.size()) throw std::invalid_argument("dot product dimension mismatch");
    double sum = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) sum += a[i] * b[i];
    return sum;
}

}  // namespace slp
