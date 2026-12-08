#pragma once

#include <cstdint>
#include <vector>

#include "spgemm/matrix.hpp"

namespace spgemm {

// ---------------------------------------------------------------------------
// Duality transpose: CSR(A) and CSC(A^T) share the exact same compressed
// arrays (row_ptr <-> col_ptr, col <-> row). These overloads return an
// independent copy in the dual format in O(nnz) time with one allocation per
// buffer and no growth.
// ---------------------------------------------------------------------------

template <class T, class Alloc>
CscMatrix<T, Alloc> transpose(const CsrMatrix<T, Alloc>& matrix) {
    validate_csr(matrix);
    CscMatrix<T, Alloc> result;
    result.rows = matrix.cols;
    result.cols = matrix.rows;
    result.col_ptr = matrix.row_ptr;
    result.row = matrix.col;
    result.val = matrix.val;
    return result;
}

template <class T, class Alloc>
CsrMatrix<T, Alloc> transpose(const CscMatrix<T, Alloc>& matrix) {
    validate_csc(matrix);
    CsrMatrix<T, Alloc> result;
    result.rows = matrix.cols;
    result.cols = matrix.rows;
    result.row_ptr = matrix.col_ptr;
    result.col = matrix.row;
    result.val = matrix.val;
    return result;
}

// ---------------------------------------------------------------------------
// Counting-sort topological transpose, same storage format. These build the
// transposed topology from scratch using a count + prefix + scatter pass; all
// output buffers are sized exactly once and never grow.
// ---------------------------------------------------------------------------

// A^T stored as CSR: shape cols(A) x rows(A), rows grouped by A column.
template <class T, class Alloc = std::allocator<T>>
CsrMatrix<T, Alloc> transpose_to_csr(const CsrMatrix<T, Alloc>& matrix) {
    validate_csr(matrix);
    const dim_t out_rows = matrix.cols;
    const dim_t out_cols = matrix.rows;
    const int64_t nnz = matrix.nnz();

    CsrMatrix<T, Alloc> result;
    result.rows = out_rows;
    result.cols = out_cols;
    result.row_ptr.resize(static_cast<size_t>(out_rows) + 1);

    for (int64_t p = 0; p < nnz; ++p) {
        result.row_ptr[static_cast<size_t>(matrix.col[static_cast<size_t>(p)]) + 1] += 1;
    }
    for (dim_t r = 1; r <= out_rows; ++r) {
        const int64_t count =
            static_cast<int64_t>(result.row_ptr[static_cast<size_t>(r)]);
        const int64_t prefix =
            static_cast<int64_t>(result.row_ptr[static_cast<size_t>(r - 1)]);
        result.row_ptr[static_cast<size_t>(r)] =
            checked_index(checked_add_counts(prefix, count, "transpose prefix"),
                          "transpose row_ptr");
    }

    result.col.resize(static_cast<size_t>(nnz));
    result.val.resize(static_cast<size_t>(nnz));
    std::vector<index_t> cursor(static_cast<size_t>(out_rows));
    for (dim_t r = 0; r < out_rows; ++r) {
        cursor[static_cast<size_t>(r)] =
            result.row_ptr[static_cast<size_t>(r)];
    }

    for (dim_t r = 0; r < matrix.rows; ++r) {
        for (int64_t p = static_cast<int64_t>(
                 matrix.row_ptr[static_cast<size_t>(r)]);
             p < static_cast<int64_t>(
                 matrix.row_ptr[static_cast<size_t>(r + 1)]);
             ++p) {
            const index_t source_col = matrix.col[static_cast<size_t>(p)];
            const size_t target =
                static_cast<size_t>(cursor[static_cast<size_t>(source_col)]);
            cursor[static_cast<size_t>(source_col)] =
                static_cast<index_t>(target + 1);
            result.col[target] = static_cast<index_t>(r);
            result.val[target] = matrix.val[static_cast<size_t>(p)];
        }
    }
    return result;
}

// A^T stored as CSC: shape rows(A) x cols(A)... i.e. transposed shape.
template <class T, class Alloc = std::allocator<T>>
CscMatrix<T, Alloc> transpose_to_csc(const CscMatrix<T, Alloc>& matrix) {
    validate_csc(matrix);
    const dim_t out_rows = matrix.cols;
    const dim_t out_cols = matrix.rows;
    const int64_t nnz = matrix.nnz();

    CscMatrix<T, Alloc> result;
    result.rows = out_rows;
    result.cols = out_cols;
    result.col_ptr.resize(static_cast<size_t>(out_cols) + 1);

    for (int64_t p = 0; p < nnz; ++p) {
        result.col_ptr[static_cast<size_t>(matrix.row[static_cast<size_t>(p)]) + 1] += 1;
    }
    for (dim_t c = 1; c <= out_cols; ++c) {
        const int64_t count =
            static_cast<int64_t>(result.col_ptr[static_cast<size_t>(c)]);
        const int64_t prefix =
            static_cast<int64_t>(result.col_ptr[static_cast<size_t>(c - 1)]);
        result.col_ptr[static_cast<size_t>(c)] =
            checked_index(checked_add_counts(prefix, count, "transpose csc prefix"),
                          "transpose col_ptr");
    }

    result.row.resize(static_cast<size_t>(nnz));
    result.val.resize(static_cast<size_t>(nnz));
    std::vector<index_t> cursor(static_cast<size_t>(out_cols));
    for (dim_t c = 0; c < out_cols; ++c) {
        cursor[static_cast<size_t>(c)] =
            result.col_ptr[static_cast<size_t>(c)];
    }

    for (dim_t c = 0; c < matrix.cols; ++c) {
        for (int64_t p = static_cast<int64_t>(
                 matrix.col_ptr[static_cast<size_t>(c)]);
             p < static_cast<int64_t>(
                 matrix.col_ptr[static_cast<size_t>(c + 1)]);
             ++p) {
            const index_t source_row = matrix.row[static_cast<size_t>(p)];
            const size_t target =
                static_cast<size_t>(cursor[static_cast<size_t>(source_row)]);
            cursor[static_cast<size_t>(source_row)] =
                static_cast<index_t>(target + 1);
            result.row[target] = static_cast<index_t>(c);
            result.val[target] = matrix.val[static_cast<size_t>(p)];
        }
    }
    return result;
}

// Same-orientation format conversion CSR -> CSC (counting sort by column).
template <class T, class Alloc = std::allocator<T>>
CscMatrix<T, Alloc> csr_to_csc(const CsrMatrix<T, Alloc>& matrix) {
    validate_csr(matrix);
    const int64_t nnz = matrix.nnz();
    CscMatrix<T, Alloc> result;
    result.rows = matrix.rows;
    result.cols = matrix.cols;
    result.col_ptr.resize(static_cast<size_t>(matrix.cols) + 1);

    for (int64_t p = 0; p < nnz; ++p) {
        result.col_ptr[static_cast<size_t>(matrix.col[static_cast<size_t>(p)]) + 1] += 1;
    }
    for (dim_t c = 1; c <= matrix.cols; ++c) {
        const int64_t count =
            static_cast<int64_t>(result.col_ptr[static_cast<size_t>(c)]);
        const int64_t prefix =
            static_cast<int64_t>(result.col_ptr[static_cast<size_t>(c - 1)]);
        result.col_ptr[static_cast<size_t>(c)] =
            checked_index(checked_add_counts(prefix, count, "csr_to_csc prefix"),
                          "csr_to_csc col_ptr");
    }

    result.row.resize(static_cast<size_t>(nnz));
    result.val.resize(static_cast<size_t>(nnz));
    std::vector<index_t> cursor(static_cast<size_t>(matrix.cols));
    for (dim_t c = 0; c < matrix.cols; ++c) {
        cursor[static_cast<size_t>(c)] =
            result.col_ptr[static_cast<size_t>(c)];
    }

    for (dim_t r = 0; r < matrix.rows; ++r) {
        for (int64_t p = static_cast<int64_t>(
                 matrix.row_ptr[static_cast<size_t>(r)]);
             p < static_cast<int64_t>(
                 matrix.row_ptr[static_cast<size_t>(r + 1)]);
             ++p) {
            const index_t column = matrix.col[static_cast<size_t>(p)];
            const size_t target =
                static_cast<size_t>(cursor[static_cast<size_t>(column)]);
            cursor[static_cast<size_t>(column)] =
                static_cast<index_t>(target + 1);
            result.row[target] = static_cast<index_t>(r);
            result.val[target] = matrix.val[static_cast<size_t>(p)];
        }
    }
    return result;
}

// Same-orientation format conversion CSC -> CSR (counting sort by row).
template <class T, class Alloc = std::allocator<T>>
CsrMatrix<T, Alloc> csc_to_csr(const CscMatrix<T, Alloc>& matrix) {
    validate_csc(matrix);
    const int64_t nnz = matrix.nnz();
    CsrMatrix<T, Alloc> result;
    result.rows = matrix.rows;
    result.cols = matrix.cols;
    result.row_ptr.resize(static_cast<size_t>(matrix.rows) + 1);

    for (int64_t p = 0; p < nnz; ++p) {
        result.row_ptr[static_cast<size_t>(matrix.row[static_cast<size_t>(p)]) + 1] += 1;
    }
    for (dim_t r = 1; r <= matrix.rows; ++r) {
        const int64_t count =
            static_cast<int64_t>(result.row_ptr[static_cast<size_t>(r)]);
        const int64_t prefix =
            static_cast<int64_t>(result.row_ptr[static_cast<size_t>(r - 1)]);
        result.row_ptr[static_cast<size_t>(r)] =
            checked_index(checked_add_counts(prefix, count, "csc_to_csr prefix"),
                          "csc_to_csr row_ptr");
    }

    result.col.resize(static_cast<size_t>(nnz));
    result.val.resize(static_cast<size_t>(nnz));
    std::vector<index_t> cursor(static_cast<size_t>(matrix.rows));
    for (dim_t r = 0; r < matrix.rows; ++r) {
        cursor[static_cast<size_t>(r)] =
            result.row_ptr[static_cast<size_t>(r)];
    }

    for (dim_t c = 0; c < matrix.cols; ++c) {
        for (int64_t p = static_cast<int64_t>(
                 matrix.col_ptr[static_cast<size_t>(c)]);
             p < static_cast<int64_t>(
                 matrix.col_ptr[static_cast<size_t>(c + 1)]);
             ++p) {
            const index_t row_index = matrix.row[static_cast<size_t>(p)];
            const size_t target =
                static_cast<size_t>(cursor[static_cast<size_t>(row_index)]);
            cursor[static_cast<size_t>(row_index)] =
                static_cast<index_t>(target + 1);
            result.col[target] = static_cast<index_t>(c);
            result.val[target] = matrix.val[static_cast<size_t>(p)];
        }
    }
    return result;
}

}  // namespace spgemm
