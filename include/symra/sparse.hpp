#ifndef SYMRA_SPARSE_HPP
#define SYMRA_SPARSE_HPP

#include "symra/rational.hpp"

#include <cstdint>
#include <vector>

namespace symra {

struct Triplet {
    uint32_t row = 0;
    uint32_t col = 0;
    Rational value;
};

struct MatrixEntry {
    uint32_t col = 0;
    Rational value;
};

struct VectorEntry {
    uint32_t index = 0;
    Rational value;
};

// Sparse matrix in row-major form.  Entries in each row are sorted by column
// and duplicate columns are combined.  Indices are zero based.
class SparseMatrix {
public:
    SparseMatrix() = default;
    SparseMatrix(uint32_t rows, uint32_t cols);
    SparseMatrix(uint32_t rows, uint32_t cols,
                 const std::vector<Triplet>& triplets);

    static SparseMatrix from_triplets(uint32_t rows, uint32_t cols,
                                      const std::vector<Triplet>& triplets);

    uint32_t rows() const noexcept { return rows_; }
    uint32_t cols() const noexcept { return cols_; }
    std::size_t nnz() const noexcept { return nnz_; }

    void set(uint32_t row, uint32_t col, const Rational& value);
    void add(uint32_t row, uint32_t col, const Rational& value);
    Rational coefficient(uint32_t row, uint32_t col) const;

    const std::vector<MatrixEntry>& row_entries(uint32_t row) const;
    std::vector<MatrixEntry>& mutable_row_entries(uint32_t row);

    SparseMatrix transpose() const;

    // Structural validation.  Useful for deserialisation paths.
    void validate() const;

private:
    uint32_t rows_ = 0;
    uint32_t cols_ = 0;
    std::size_t nnz_ = 0;
    std::vector<std::vector<MatrixEntry>> row_data_;
};

// Sparse vector with sorted, unique indices.
class SparseVector {
public:
    SparseVector() = default;
    explicit SparseVector(uint32_t size);
    SparseVector(uint32_t size, const std::vector<VectorEntry>& entries);

    static SparseVector from_entries(uint32_t size,
                                     const std::vector<VectorEntry>& entries);

    uint32_t size() const noexcept { return size_; }
    std::size_t nnz() const noexcept { return entries_.size(); }

    void set(uint32_t index, const Rational& value);
    void add(uint32_t index, const Rational& value);
    Rational coefficient(uint32_t index) const;
    Rational operator[](uint32_t index) const;

    const std::vector<VectorEntry>& entries() const noexcept { return entries_; }
    std::vector<VectorEntry>& mutable_entries() noexcept { return entries_; }

    std::vector<Rational> to_dense() const;
    void validate() const;

private:
    uint32_t size_ = 0;
    std::vector<VectorEntry> entries_;
};

} // namespace symra

#endif
