#include "symra/sparse.hpp"

#include <algorithm>
#include <stdexcept>

namespace symra {

namespace {

void check_index(uint32_t index, uint32_t size, const char* what) {
    if (index >= size) {
        throw std::out_of_range(std::string(what) + " index out of range: " +
                                std::to_string(index) + " >= " +
                                std::to_string(size));
    }
}

} // namespace

SparseMatrix::SparseMatrix(uint32_t rows, uint32_t cols)
    : rows_(rows), cols_(cols), row_data_(rows) {}

SparseMatrix::SparseMatrix(uint32_t rows, uint32_t cols,
                           const std::vector<Triplet>& triplets)
    : rows_(rows), cols_(cols), row_data_(rows) {
    for (const Triplet& triplet : triplets) {
        check_index(triplet.row, rows_, "row");
        check_index(triplet.col, cols_, "column");
    }
    std::vector<Triplet> sorted = triplets;
    std::stable_sort(sorted.begin(), sorted.end(),
                     [](const Triplet& a, const Triplet& b) {
                         if (a.row != b.row) {
                             return a.row < b.row;
                         }
                         return a.col < b.col;
                     });
    std::size_t pos = 0;
    while (pos < sorted.size()) {
        const uint32_t row = sorted[pos].row;
        while (pos < sorted.size() && sorted[pos].row == row) {
            const uint32_t col = sorted[pos].col;
            Rational value = sorted[pos].value;
            ++pos;
            while (pos < sorted.size() && sorted[pos].row == row &&
                   sorted[pos].col == col) {
                value += sorted[pos].value;
                ++pos;
            }
            if (!value.is_zero()) {
                row_data_[row].push_back(MatrixEntry{col, std::move(value)});
                ++nnz_;
            }
        }
    }
}

SparseMatrix SparseMatrix::from_triplets(
    uint32_t rows, uint32_t cols, const std::vector<Triplet>& triplets) {
    return SparseMatrix(rows, cols, triplets);
}

void SparseMatrix::set(uint32_t row, uint32_t col, const Rational& value) {
    check_index(row, rows_, "row");
    check_index(col, cols_, "column");
    auto& entries = row_data_[row];
    auto it = std::lower_bound(
        entries.begin(), entries.end(), col,
        [](const MatrixEntry& entry, uint32_t key) { return entry.col < key; });
    if (it != entries.end() && it->col == col) {
        if (value.is_zero()) {
            entries.erase(it);
            --nnz_;
        } else {
            it->value = value;
        }
    } else if (!value.is_zero()) {
        entries.insert(it, MatrixEntry{col, value});
        ++nnz_;
    }
}

void SparseMatrix::add(uint32_t row, uint32_t col, const Rational& value) {
    check_index(row, rows_, "row");
    check_index(col, cols_, "column");
    if (value.is_zero()) {
        return;
    }
    auto& entries = row_data_[row];
    auto it = std::lower_bound(
        entries.begin(), entries.end(), col,
        [](const MatrixEntry& entry, uint32_t key) { return entry.col < key; });
    if (it != entries.end() && it->col == col) {
        Rational updated = it->value + value;
        if (updated.is_zero()) {
            entries.erase(it);
            --nnz_;
        } else {
            it->value = std::move(updated);
        }
    } else {
        entries.insert(it, MatrixEntry{col, value});
        ++nnz_;
    }
}

Rational SparseMatrix::coefficient(uint32_t row, uint32_t col) const {
    check_index(row, rows_, "row");
    check_index(col, cols_, "column");
    const auto& entries = row_data_[row];
    auto it = std::lower_bound(
        entries.begin(), entries.end(), col,
        [](const MatrixEntry& entry, uint32_t key) { return entry.col < key; });
    if (it != entries.end() && it->col == col) {
        return it->value;
    }
    return Rational(0);
}

const std::vector<MatrixEntry>& SparseMatrix::row_entries(uint32_t row) const {
    check_index(row, rows_, "row");
    return row_data_[row];
}

std::vector<MatrixEntry>& SparseMatrix::mutable_row_entries(uint32_t row) {
    check_index(row, rows_, "row");
    return row_data_[row];
}

SparseMatrix SparseMatrix::transpose() const {
    std::vector<Triplet> triplets;
    triplets.reserve(nnz_);
    for (uint32_t row = 0; row < rows_; ++row) {
        for (const MatrixEntry& entry : row_data_[row]) {
            triplets.push_back(Triplet{entry.col, row, entry.value});
        }
    }
    return SparseMatrix(cols_, rows_, triplets);
}

void SparseMatrix::validate() const {
    if (row_data_.size() != rows_) {
        throw std::logic_error("sparse matrix row count mismatch");
    }
    std::size_t count = 0;
    for (const auto& row : row_data_) {
        for (std::size_t i = 0; i < row.size(); ++i) {
            if (row[i].col >= cols_) {
                throw std::out_of_range("sparse matrix column out of range");
            }
            if (row[i].value.is_zero()) {
                throw std::logic_error("sparse matrix stores an explicit zero");
            }
            if (i != 0 && row[i - 1].col >= row[i].col) {
                throw std::logic_error("sparse matrix row is not sorted");
            }
            ++count;
        }
    }
    if (count != nnz_) {
        throw std::logic_error("sparse matrix nnz count mismatch");
    }
}

SparseVector::SparseVector(uint32_t size) : size_(size) {}

SparseVector::SparseVector(uint32_t size,
                           const std::vector<VectorEntry>& entries)
    : size_(size) {
    std::vector<VectorEntry> sorted = entries;
    for (const VectorEntry& entry : sorted) {
        check_index(entry.index, size_, "vector");
    }
    std::stable_sort(sorted.begin(), sorted.end(),
                     [](const VectorEntry& a, const VectorEntry& b) {
                         return a.index < b.index;
                     });
    std::size_t pos = 0;
    while (pos < sorted.size()) {
        const uint32_t index = sorted[pos].index;
        Rational value = sorted[pos].value;
        ++pos;
        while (pos < sorted.size() && sorted[pos].index == index) {
            value += sorted[pos].value;
            ++pos;
        }
        if (!value.is_zero()) {
            entries_.push_back(VectorEntry{index, std::move(value)});
        }
    }
}

SparseVector SparseVector::from_entries(
    uint32_t size, const std::vector<VectorEntry>& entries) {
    return SparseVector(size, entries);
}

void SparseVector::set(uint32_t index, const Rational& value) {
    check_index(index, size_, "vector");
    auto it = std::lower_bound(
        entries_.begin(), entries_.end(), index,
        [](const VectorEntry& entry, uint32_t key) { return entry.index < key; });
    if (it != entries_.end() && it->index == index) {
        if (value.is_zero()) {
            entries_.erase(it);
        } else {
            it->value = value;
        }
    } else if (!value.is_zero()) {
        entries_.insert(it, VectorEntry{index, value});
    }
}

void SparseVector::add(uint32_t index, const Rational& value) {
    check_index(index, size_, "vector");
    if (value.is_zero()) {
        return;
    }
    auto it = std::lower_bound(
        entries_.begin(), entries_.end(), index,
        [](const VectorEntry& entry, uint32_t key) { return entry.index < key; });
    if (it != entries_.end() && it->index == index) {
        Rational updated = it->value + value;
        if (updated.is_zero()) {
            entries_.erase(it);
        } else {
            it->value = std::move(updated);
        }
    } else {
        entries_.insert(it, VectorEntry{index, value});
    }
}

Rational SparseVector::coefficient(uint32_t index) const {
    check_index(index, size_, "vector");
    auto it = std::lower_bound(
        entries_.begin(), entries_.end(), index,
        [](const VectorEntry& entry, uint32_t key) { return entry.index < key; });
    if (it != entries_.end() && it->index == index) {
        return it->value;
    }
    return Rational(0);
}

Rational SparseVector::operator[](uint32_t index) const {
    return coefficient(index);
}

std::vector<Rational> SparseVector::to_dense() const {
    std::vector<Rational> dense(size_);
    for (const VectorEntry& entry : entries_) {
        dense[entry.index] = entry.value;
    }
    return dense;
}

void SparseVector::validate() const {
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i].index >= size_) {
            throw std::out_of_range("sparse vector index out of range");
        }
        if (entries_[i].value.is_zero()) {
            throw std::logic_error("sparse vector stores an explicit zero");
        }
        if (i != 0 && entries_[i - 1].index >= entries_[i].index) {
            throw std::logic_error("sparse vector is not sorted");
        }
    }
}

} // namespace symra
