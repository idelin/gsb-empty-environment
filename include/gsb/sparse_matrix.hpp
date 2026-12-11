#pragma once

#include "gsb/bigint.hpp"

#include <map>
#include <vector>

namespace gsb {

// Mutable sparse integer matrix with synchronized row and column indexes.
//
// Row/column positions are logical Smith-elimination positions.  Swapping
// logical positions only changes permutation vectors; the row and column maps
// remain keyed by stable physical indices.  This makes swaps O(1) while all
// elementary linear combinations update both indexes.
class SparseIntegerMatrix {
public:
    using RowMap = std::map<int, BigInt>;
    using ColumnMap = std::map<int, BigInt>;

    SparseIntegerMatrix() = default;
    SparseIntegerMatrix(int rows, int columns);

    int rowCount() const noexcept { return rows_; }
    int columnCount() const noexcept { return columns_; }
    std::size_t nonzeroCount() const;

    void addOriginalEntry(int row, int column, const BigInt& value);

    const BigInt* currentCell(int rowPosition, int columnPosition) const;
    BigInt currentCellCopy(int rowPosition, int columnPosition) const;

    int physicalRow(int position) const noexcept { return rowPermutation_[position]; }
    int physicalColumn(int position) const noexcept { return columnPermutation_[position]; }
    int currentRowPosition(int physicalRow) const noexcept { return rowPosition_[physicalRow]; }
    int currentColumnPosition(int physicalColumn) const noexcept {
        return columnPosition_[physicalColumn];
    }

    void swapCurrentRows(int left, int right);
    void swapCurrentColumns(int left, int right);

    // Applies destination <- destination - factor * source at logical positions.
    void rowSubScaled(int destinationPosition, int sourcePosition, const BigInt& factor);
    void columnSubScaled(int destinationPosition, int sourcePosition, const BigInt& factor);

    void scaleCurrentRow(int position, const BigInt& factor);
    void scaleCurrentColumn(int position, const BigInt& factor);

    const RowMap& physicalRowMap(int physicalRow) const { return rowMaps_[physicalRow]; }
    const ColumnMap& physicalColumnMap(int physicalColumn) const {
        return columnMaps_[physicalColumn];
    }

private:
    void addCell(int row, int column, BigInt delta);

    int rows_ = 0;
    int columns_ = 0;
    std::vector<RowMap> rowMaps_;
    std::vector<ColumnMap> columnMaps_;
    std::vector<int> rowPermutation_;
    std::vector<int> columnPermutation_;
    std::vector<int> rowPosition_;
    std::vector<int> columnPosition_;
};

} // namespace gsb
