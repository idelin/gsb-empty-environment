#include "gsb/sparse_matrix.hpp"

#include <utility>

namespace gsb {

SparseIntegerMatrix::SparseIntegerMatrix(int rows, int columns)
    : rows_(rows),
      columns_(columns),
      rowMaps_(static_cast<std::size_t>(rows)),
      columnMaps_(static_cast<std::size_t>(columns)),
      rowPermutation_(rows),
      columnPermutation_(columns),
      rowPosition_(rows),
      columnPosition_(columns) {
    for (int i = 0; i < rows; ++i) {
        rowPermutation_[i] = i;
        rowPosition_[i] = i;
    }
    for (int j = 0; j < columns; ++j) {
        columnPermutation_[j] = j;
        columnPosition_[j] = j;
    }
}

std::size_t SparseIntegerMatrix::nonzeroCount() const {
    std::size_t count = 0;
    for (const auto& row : rowMaps_) count += row.size();
    return count;
}

void SparseIntegerMatrix::addOriginalEntry(int row, int column, const BigInt& value) {
    if (row < 0 || row >= rows_ || column < 0 || column >= columns_) {
        throw std::out_of_range("sparse matrix coordinate out of range");
    }
    if (!value.isZero()) addCell(row, column, value);
}

void SparseIntegerMatrix::addCell(int row, int column, BigInt delta) {
    if (delta.isZero()) return;
    RowMap& rowMap = rowMaps_[static_cast<std::size_t>(row)];
    auto existing = rowMap.find(column);
    if (existing == rowMap.end()) {
        rowMap.emplace(column, delta);
        columnMaps_[static_cast<std::size_t>(column)].emplace(row, std::move(delta));
        return;
    }

    existing->second += delta;
    if (existing->second.isZero()) {
        rowMap.erase(existing);
        columnMaps_[static_cast<std::size_t>(column)].erase(row);
    } else {
        columnMaps_[static_cast<std::size_t>(column)][row] = existing->second;
    }
}

const BigInt* SparseIntegerMatrix::currentCell(int rowPosition, int columnPosition) const {
    if (rowPosition < 0 || rowPosition >= rows_ ||
        columnPosition < 0 || columnPosition >= columns_) {
        throw std::out_of_range("current sparse matrix coordinate out of range");
    }
    const RowMap& row = rowMaps_[static_cast<std::size_t>(rowPermutation_[rowPosition])];
    auto it = row.find(columnPermutation_[columnPosition]);
    return it == row.end() ? nullptr : &it->second;
}

BigInt SparseIntegerMatrix::currentCellCopy(int rowPosition, int columnPosition) const {
    const BigInt* value = currentCell(rowPosition, columnPosition);
    return value ? *value : BigInt{};
}

void SparseIntegerMatrix::swapCurrentRows(int left, int right) {
    if (left == right) return;
    std::swap(rowPermutation_[left], rowPermutation_[right]);
    rowPosition_[rowPermutation_[left]] = left;
    rowPosition_[rowPermutation_[right]] = right;
}

void SparseIntegerMatrix::swapCurrentColumns(int left, int right) {
    if (left == right) return;
    std::swap(columnPermutation_[left], columnPermutation_[right]);
    columnPosition_[columnPermutation_[left]] = left;
    columnPosition_[columnPermutation_[right]] = right;
}

void SparseIntegerMatrix::rowSubScaled(int destinationPosition, int sourcePosition,
                                       const BigInt& factor) {
    if (destinationPosition == sourcePosition || factor.isZero()) return;
    const int destinationRow = rowPermutation_[destinationPosition];
    const int sourceRow = rowPermutation_[sourcePosition];
    for (const auto& [column, value] : rowMaps_[static_cast<std::size_t>(sourceRow)]) {
        BigInt change = factor * value;
        addCell(destinationRow, column, -change);
    }
}

void SparseIntegerMatrix::columnSubScaled(int destinationPosition, int sourcePosition,
                                          const BigInt& factor) {
    if (destinationPosition == sourcePosition || factor.isZero()) return;
    const int destinationColumn = columnPermutation_[destinationPosition];
    const int sourceColumn = columnPermutation_[sourcePosition];
    for (const auto& [row, value] : columnMaps_[static_cast<std::size_t>(sourceColumn)]) {
        BigInt change = factor * value;
        addCell(row, destinationColumn, -change);
    }
}

void SparseIntegerMatrix::scaleCurrentRow(int position, const BigInt& factor) {
    if (factor.isZero()) throw std::invalid_argument("cannot scale row by zero");
    const int physicalRow = rowPermutation_[position];
    for (auto& [column, value] : rowMaps_[static_cast<std::size_t>(physicalRow)]) {
        value *= factor;
        columnMaps_[static_cast<std::size_t>(column)][physicalRow] = value;
    }
}

void SparseIntegerMatrix::scaleCurrentColumn(int position, const BigInt& factor) {
    if (factor.isZero()) throw std::invalid_argument("cannot scale column by zero");
    const int physicalColumn = columnPermutation_[position];
    for (auto& [row, value] :
         columnMaps_[static_cast<std::size_t>(physicalColumn)]) {
        value *= factor;
        rowMaps_[static_cast<std::size_t>(row)][physicalColumn] = value;
    }
}

} // namespace gsb
