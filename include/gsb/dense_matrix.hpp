#pragma once

#include <cstddef>
#include <stdexcept>
#include <utility>
#include <vector>

namespace gsb {

template <typename T>
class DenseMatrix {
public:
    DenseMatrix() = default;

    DenseMatrix(int rows, int columns, T value = T{})
        : rows_(rows), columns_(columns), data_(static_cast<std::size_t>(rows) * columns, value) {
        if (rows < 0 || columns < 0) throw std::invalid_argument("negative matrix dimension");
    }

    int rows() const noexcept { return rows_; }
    int columns() const noexcept { return columns_; }
    std::size_t size() const noexcept { return data_.size(); }
    const std::vector<T>& data() const noexcept { return data_; }
    std::vector<T>& data() noexcept { return data_; }

    T& operator()(int row, int column) {
        check(row, column);
        return data_[static_cast<std::size_t>(row) * columns_ + column];
    }

    const T& operator()(int row, int column) const {
        check(row, column);
        return data_[static_cast<std::size_t>(row) * columns_ + column];
    }

    void setRow(int row, const std::vector<T>& values) {
        if (static_cast<int>(values.size()) != columns_) {
            throw std::invalid_argument("row width mismatch");
        }
        for (int column = 0; column < columns_; ++column) {
            (*this)(row, column) = values[static_cast<std::size_t>(column)];
        }
    }

    void swapRows(int left, int right) {
        if (left == right) return;
        for (int column = 0; column < columns_; ++column) {
            using std::swap;
            swap((*this)(left, column), (*this)(right, column));
        }
    }

    void swapColumns(int left, int right) {
        if (left == right) return;
        for (int row = 0; row < rows_; ++row) {
            using std::swap;
            swap((*this)(row, left), (*this)(row, right));
        }
    }

    static DenseMatrix identity(int size) {
        DenseMatrix result(size, size, T{});
        for (int i = 0; i < size; ++i) result(i, i) = T{1};
        return result;
    }

private:
    void check(int row, int column) const {
        if (row < 0 || row >= rows_ || column < 0 || column >= columns_) {
            throw std::out_of_range("DenseMatrix index out of range");
        }
    }

    int rows_ = 0;
    int columns_ = 0;
    std::vector<T> data_;
};

} // namespace gsb
