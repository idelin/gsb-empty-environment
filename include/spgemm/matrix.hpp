#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "spgemm/config.hpp"

namespace spgemm {

// One coordinate entry of a sparse matrix in coordinate (triplet) form.
template <class T>
struct Triplet {
    index_t row = 0;
    index_t col = 0;
    T value = T{};
};

// Compressed Sparse Row matrix.
//
// row_ptr has length rows + 1; the non-zeros of row r occupy
// col[row_ptr[r] .. row_ptr[r+1]) / val[...]. Column indices are int32_t and
// all offset arithmetic is performed in int64_t before narrowing.
//
// The allocator template parameter exists so the performance/resource audit
// can plug in a counting allocator; the default is the standard allocator and
// `CsrMatrix<T>` is the conventional type every caller should use.
template <class T, class Alloc = std::allocator<T>>
struct CsrMatrix {
    using value_type = T;
    using allocator_type = Alloc;
    using index_allocator_type =
        typename std::allocator_traits<Alloc>::template rebind_alloc<index_t>;

    dim_t rows = 0;
    dim_t cols = 0;
    std::vector<index_t, index_allocator_type> row_ptr;
    std::vector<index_t, index_allocator_type> col;
    std::vector<T, Alloc> val;

    int64_t nnz() const { return static_cast<int64_t>(val.size()); }
    bool empty() const { return val.empty(); }

    // Logical byte footprint of the compressed representation (what the matrix
    // actually contains after exact-zero pruning / resizing).
    int64_t logical_bytes() const {
        return static_cast<int64_t>(sizeof(index_t)) * (rows + 1) +
               static_cast<int64_t>(sizeof(index_t)) * static_cast<int64_t>(col.size()) +
               static_cast<int64_t>(sizeof(T)) * static_cast<int64_t>(val.size());
    }

    // Allocated byte footprint including unused capacity tails.
    int64_t capacity_bytes() const {
        return static_cast<int64_t>(sizeof(index_t)) *
                   static_cast<int64_t>(row_ptr.capacity()) +
               static_cast<int64_t>(sizeof(index_t)) *
                   static_cast<int64_t>(col.capacity()) +
               static_cast<int64_t>(sizeof(T)) *
                   static_cast<int64_t>(val.capacity());
    }
};

// Compressed Sparse Column matrix, dual of CsrMatrix.
template <class T, class Alloc = std::allocator<T>>
struct CscMatrix {
    using value_type = T;
    using allocator_type = Alloc;
    using index_allocator_type =
        typename std::allocator_traits<Alloc>::template rebind_alloc<index_t>;

    dim_t rows = 0;
    dim_t cols = 0;
    std::vector<index_t, index_allocator_type> col_ptr;
    std::vector<index_t, index_allocator_type> row;
    std::vector<T, Alloc> val;

    int64_t nnz() const { return static_cast<int64_t>(val.size()); }
    bool empty() const { return val.empty(); }

    int64_t logical_bytes() const {
        return static_cast<int64_t>(sizeof(index_t)) * (cols + 1) +
               static_cast<int64_t>(sizeof(index_t)) * static_cast<int64_t>(row.size()) +
               static_cast<int64_t>(sizeof(T)) * static_cast<int64_t>(val.size());
    }

    int64_t capacity_bytes() const {
        return static_cast<int64_t>(sizeof(index_t)) *
                   static_cast<int64_t>(col_ptr.capacity()) +
               static_cast<int64_t>(sizeof(index_t)) *
                   static_cast<int64_t>(row.capacity()) +
               static_cast<int64_t>(sizeof(T)) *
                   static_cast<int64_t>(val.capacity());
    }
};

using CsrMatrixDouble = CsrMatrix<double>;
using CscMatrixDouble = CscMatrix<double>;

// ---------------------------------------------------------------------------
// Validation
// ---------------------------------------------------------------------------

template <class T, class Alloc>
void validate_csr(const CsrMatrix<T, Alloc>& matrix, bool require_nonempty = true) {
    if (matrix.rows < 0 || matrix.cols < 0) {
        throw DimensionError("CSR matrix dimensions must be non-negative");
    }
    if (matrix.rows == 0 || matrix.cols == 0) {
        throw DimensionError("CSR matrix has a zero dimension (rows=" +
                             std::to_string(matrix.rows) + ", cols=" +
                             std::to_string(matrix.cols) + ")");
    }
    if (matrix.rows > kIndexMax || matrix.cols > kIndexMax) {
        throw IndexOverflowError("CSR dimension exceeds int32_t range: rows=" +
                                 std::to_string(matrix.rows) + ", cols=" +
                                 std::to_string(matrix.cols));
    }
    const size_t expected_ptr_size = static_cast<size_t>(matrix.rows) + 1;
    if (matrix.row_ptr.size() != expected_ptr_size) {
        throw InvalidStructureError("CSR row_ptr length must be rows + 1 (expected " +
                                    std::to_string(expected_ptr_size) + ", got " +
                                    std::to_string(matrix.row_ptr.size()) + ")");
    }
    if (matrix.col.size() != matrix.val.size()) {
        throw InvalidStructureError("CSR col and val must have the same length");
    }
    if (matrix.row_ptr[0] != 0) {
        throw InvalidStructureError("CSR row_ptr[0] must be 0");
    }

    const int64_t stored_nnz = static_cast<int64_t>(matrix.col.size());
    for (dim_t r = 0; r < matrix.rows; ++r) {
        const int64_t lo = static_cast<int64_t>(matrix.row_ptr[static_cast<size_t>(r)]);
        const int64_t hi =
            static_cast<int64_t>(matrix.row_ptr[static_cast<size_t>(r + 1)]);
        if (lo < 0 || hi < 0 || hi < lo) {
            throw InvalidStructureError("CSR row_ptr is not non-decreasing at row " +
                                       std::to_string(r));
        }
        if (hi > stored_nnz) {
            throw InvalidStructureError("CSR row segment " + std::to_string(r) +
                                         " exceeds the col/val arrays");
        }
        for (int64_t p = lo; p < hi; ++p) {
            const int64_t column =
                static_cast<int64_t>(matrix.col[static_cast<size_t>(p)]);
            if (column < 0 || column >= matrix.cols) {
                throw InvalidStructureError("CSR column index " + std::to_string(column) +
                                            " out of range [0, " +
                                            std::to_string(matrix.cols) + ") at position " +
                                            std::to_string(p));
            }
        }
    }

    const int64_t final_offset =
        static_cast<int64_t>(matrix.row_ptr[static_cast<size_t>(matrix.rows)]);
    if (final_offset != stored_nnz) {
        throw InvalidStructureError("CSR row_ptr[rows] (" + std::to_string(final_offset) +
                                    ") does not equal nnz (" + std::to_string(stored_nnz) +
                                    ")");
    }
    if (stored_nnz > kIndexMax) {
        throw IndexOverflowError("CSR nnz " + std::to_string(stored_nnz) +
                                " exceeds int32_t range");
    }
    if (require_nonempty && matrix.col.empty()) {
        throw EmptyMatrixError("CSR matrix is empty (nnz == 0); zero-row/zero-column "
                               "shapes and empty operands are rejected by SpGEMM");
    }
}

template <class T, class Alloc>
void validate_csc(const CscMatrix<T, Alloc>& matrix, bool require_nonempty = true) {
    if (matrix.rows < 0 || matrix.cols < 0) {
        throw DimensionError("CSC matrix dimensions must be non-negative");
    }
    if (matrix.rows == 0 || matrix.cols == 0) {
        throw DimensionError("CSC matrix has a zero dimension (rows=" +
                             std::to_string(matrix.rows) + ", cols=" +
                             std::to_string(matrix.cols) + ")");
    }
    if (matrix.rows > kIndexMax || matrix.cols > kIndexMax) {
        throw IndexOverflowError("CSC dimension exceeds int32_t range: rows=" +
                                 std::to_string(matrix.rows) + ", cols=" +
                                 std::to_string(matrix.cols));
    }
    const size_t expected_ptr_size = static_cast<size_t>(matrix.cols) + 1;
    if (matrix.col_ptr.size() != expected_ptr_size) {
        throw InvalidStructureError("CSC col_ptr length must be cols + 1 (expected " +
                                    std::to_string(expected_ptr_size) + ", got " +
                                    std::to_string(matrix.col_ptr.size()) + ")");
    }
    if (matrix.row.size() != matrix.val.size()) {
        throw InvalidStructureError("CSC row and val must have the same length");
    }
    if (matrix.col_ptr[0] != 0) {
        throw InvalidStructureError("CSC col_ptr[0] must be 0");
    }

    const int64_t stored_nnz = static_cast<int64_t>(matrix.row.size());
    for (dim_t c = 0; c < matrix.cols; ++c) {
        const int64_t lo = static_cast<int64_t>(matrix.col_ptr[static_cast<size_t>(c)]);
        const int64_t hi =
            static_cast<int64_t>(matrix.col_ptr[static_cast<size_t>(c + 1)]);
        if (lo < 0 || hi < 0 || hi < lo) {
            throw InvalidStructureError("CSC col_ptr is not non-decreasing at column " +
                                       std::to_string(c));
        }
        if (hi > stored_nnz) {
            throw InvalidStructureError("CSC column segment " + std::to_string(c) +
                                         " exceeds the row/val arrays");
        }
        for (int64_t p = lo; p < hi; ++p) {
            const int64_t row_index =
                static_cast<int64_t>(matrix.row[static_cast<size_t>(p)]);
            if (row_index < 0 || row_index >= matrix.rows) {
                throw InvalidStructureError("CSC row index " + std::to_string(row_index) +
                                            " out of range [0, " +
                                            std::to_string(matrix.rows) + ") at position " +
                                            std::to_string(p));
            }
        }
    }

    const int64_t final_offset =
        static_cast<int64_t>(matrix.col_ptr[static_cast<size_t>(matrix.cols)]);
    if (final_offset != stored_nnz) {
        throw InvalidStructureError("CSC col_ptr[cols] (" + std::to_string(final_offset) +
                                    ") does not equal nnz (" + std::to_string(stored_nnz) +
                                    ")");
    }
    if (stored_nnz > kIndexMax) {
        throw IndexOverflowError("CSC nnz " + std::to_string(stored_nnz) +
                                " exceeds int32_t range");
    }
    if (require_nonempty && matrix.row.empty()) {
        throw EmptyMatrixError("CSC matrix is empty (nnz == 0); empty operands are "
                               "rejected by SpGEMM");
    }
}

// ---------------------------------------------------------------------------
// Triplet builders
// ---------------------------------------------------------------------------

namespace detail {

template <class T>
void validate_triplet_range(const Triplet<T>& triplet, dim_t rows, dim_t cols) {
    const int64_t r = static_cast<int64_t>(triplet.row);
    const int64_t c = static_cast<int64_t>(triplet.col);
    if (r < 0 || r >= rows || c < 0 || c >= cols) {
        throw InvalidStructureError("triplet (" + std::to_string(r) + "," +
                                    std::to_string(c) + ") out of range for shape " +
                                    std::to_string(rows) + "x" + std::to_string(cols));
    }
}

}  // namespace detail

// Build a sorted, canonical CSR matrix from COO triplets. Duplicate coordinates
// are merged by summing their values. Exact-zero values are retained as stored
// entries (the SpGEMM output path is responsible for exact-zero pruning).
template <class T, class Alloc = std::allocator<T>>
CsrMatrix<T, Alloc> csr_from_triplets(dim_t rows, dim_t cols,
                                      std::vector<Triplet<T>> triplets,
                                      bool merge_duplicates = true) {
    if (rows <= 0 || cols <= 0) {
        throw DimensionError("csr_from_triplets requires positive dimensions, got " +
                             std::to_string(rows) + "x" + std::to_string(cols));
    }
    if (rows > kIndexMax || cols > kIndexMax) {
        throw IndexOverflowError("csr_from_triplets dimensions exceed int32_t range");
    }
    for (const Triplet<T>& triplet : triplets) {
        detail::validate_triplet_range(triplet, rows, cols);
    }

    std::sort(triplets.begin(), triplets.end(), [](const Triplet<T>& lhs,
                                                   const Triplet<T>& rhs) {
        if (lhs.row != rhs.row) return lhs.row < rhs.row;
        return lhs.col < rhs.col;
    });

    std::vector<Triplet<T>> merged;
    if (merge_duplicates) {
        merged.reserve(triplets.size());
        for (const Triplet<T>& triplet : triplets) {
            if (!merged.empty() && merged.back().row == triplet.row &&
                merged.back().col == triplet.col) {
                merged.back().value += triplet.value;
            } else {
                merged.push_back(triplet);
            }
        }
    } else {
        merged = std::move(triplets);
    }
    if (static_cast<int64_t>(merged.size()) > kIndexMax) {
        throw IndexOverflowError("CSR nnz after merge exceeds int32_t range");
    }

    CsrMatrix<T, Alloc> matrix;
    matrix.rows = rows;
    matrix.cols = cols;
    matrix.row_ptr.resize(static_cast<size_t>(rows) + 1);

    for (const Triplet<T>& triplet : merged) {
        matrix.row_ptr[static_cast<size_t>(triplet.row) + 1] += 1;
    }
    for (dim_t r = 1; r <= rows; ++r) {
        const int64_t count =
            static_cast<int64_t>(matrix.row_ptr[static_cast<size_t>(r)]);
        const int64_t prefix =
            static_cast<int64_t>(matrix.row_ptr[static_cast<size_t>(r - 1)]);
        matrix.row_ptr[static_cast<size_t>(r)] =
            checked_index(checked_add_counts(prefix, count, "CSR builder prefix"),
                          "CSR builder row_ptr");
    }

    matrix.col.resize(merged.size());
    matrix.val.resize(merged.size());
    for (size_t p = 0; p < merged.size(); ++p) {
        matrix.col[p] = merged[p].col;
        matrix.val[p] = merged[p].value;
    }
    return matrix;
}

// Build a sorted, canonical CSC matrix from COO triplets.
template <class T, class Alloc = std::allocator<T>>
CscMatrix<T, Alloc> csc_from_triplets(dim_t rows, dim_t cols,
                                      std::vector<Triplet<T>> triplets,
                                      bool merge_duplicates = true) {
    if (rows <= 0 || cols <= 0) {
        throw DimensionError("csc_from_triplets requires positive dimensions, got " +
                             std::to_string(rows) + "x" + std::to_string(cols));
    }
    if (rows > kIndexMax || cols > kIndexMax) {
        throw IndexOverflowError("csc_from_triplets dimensions exceed int32_t range");
    }
    for (const Triplet<T>& triplet : triplets) {
        detail::validate_triplet_range(triplet, rows, cols);
    }

    std::sort(triplets.begin(), triplets.end(), [](const Triplet<T>& lhs,
                                                   const Triplet<T>& rhs) {
        if (lhs.col != rhs.col) return lhs.col < rhs.col;
        return lhs.row < rhs.row;
    });

    std::vector<Triplet<T>> merged;
    if (merge_duplicates) {
        merged.reserve(triplets.size());
        for (const Triplet<T>& triplet : triplets) {
            if (!merged.empty() && merged.back().col == triplet.col &&
                merged.back().row == triplet.row) {
                merged.back().value += triplet.value;
            } else {
                merged.push_back(triplet);
            }
        }
    } else {
        merged = std::move(triplets);
    }
    if (static_cast<int64_t>(merged.size()) > kIndexMax) {
        throw IndexOverflowError("CSC nnz after merge exceeds int32_t range");
    }

    CscMatrix<T, Alloc> matrix;
    matrix.rows = rows;
    matrix.cols = cols;
    matrix.col_ptr.resize(static_cast<size_t>(cols) + 1);

    for (const Triplet<T>& triplet : merged) {
        matrix.col_ptr[static_cast<size_t>(triplet.col) + 1] += 1;
    }
    for (dim_t c = 1; c <= cols; ++c) {
        const int64_t count =
            static_cast<int64_t>(matrix.col_ptr[static_cast<size_t>(c)]);
        const int64_t prefix =
            static_cast<int64_t>(matrix.col_ptr[static_cast<size_t>(c - 1)]);
        matrix.col_ptr[static_cast<size_t>(c)] =
            checked_index(checked_add_counts(prefix, count, "CSC builder prefix"),
                          "CSC builder col_ptr");
    }

    matrix.row.resize(merged.size());
    matrix.val.resize(merged.size());
    for (size_t p = 0; p < merged.size(); ++p) {
        matrix.row[p] = merged[p].row;
        matrix.val[p] = merged[p].value;
    }
    return matrix;
}

// Flatten a CSR matrix back into sorted COO triplets.
template <class T, class Alloc>
std::vector<Triplet<T>> to_triplets(const CsrMatrix<T, Alloc>& matrix) {
    std::vector<Triplet<T>> triplets;
    triplets.reserve(matrix.val.size());
    for (dim_t r = 0; r < matrix.rows; ++r) {
        for (int64_t p = static_cast<int64_t>(matrix.row_ptr[static_cast<size_t>(r)]);
             p < static_cast<int64_t>(
                     matrix.row_ptr[static_cast<size_t>(r + 1)]);
             ++p) {
            triplets.push_back(Triplet<T>{
                static_cast<index_t>(r), matrix.col[static_cast<size_t>(p)],
                matrix.val[static_cast<size_t>(p)]});
        }
    }
    return triplets;
}

// Flatten a CSC matrix back into sorted COO triplets.
template <class T, class Alloc>
std::vector<Triplet<T>> to_triplets(const CscMatrix<T, Alloc>& matrix) {
    std::vector<Triplet<T>> triplets;
    triplets.reserve(matrix.val.size());
    for (dim_t c = 0; c < matrix.cols; ++c) {
        for (int64_t p = static_cast<int64_t>(matrix.col_ptr[static_cast<size_t>(c)]);
             p < static_cast<int64_t>(
                     matrix.col_ptr[static_cast<size_t>(c + 1)]);
             ++p) {
            triplets.push_back(Triplet<T>{
                matrix.row[static_cast<size_t>(p)], static_cast<index_t>(c),
                matrix.val[static_cast<size_t>(p)]});
        }
    }
    return triplets;
}

}  // namespace spgemm
