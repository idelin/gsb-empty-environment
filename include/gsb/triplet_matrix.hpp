#pragma once

#include "gsb/bigint.hpp"

#include <cstdint>
#include <vector>

namespace gsb {

struct Triplet {
    int row = 0;
    int column = 0;
    BigInt value;

    Triplet() = default;
    Triplet(int rowIndex, int columnIndex, BigInt coefficient)
        : row(rowIndex), column(columnIndex), value(std::move(coefficient)) {}
    Triplet(int rowIndex, int columnIndex, std::int64_t coefficient)
        : row(rowIndex), column(columnIndex), value(coefficient) {}
};

// Sparse matrix supplied as (row, column, value) triples.  Duplicate
// coordinates are summed when the mutable sparse representation is built.
class TripletMatrix {
public:
    TripletMatrix() = default;
    TripletMatrix(int rows, int columns, std::vector<Triplet> triplets)
        : rows_(rows), columns_(columns), triplets_(std::move(triplets)) {}

    int rows() const noexcept { return rows_; }
    int columns() const noexcept { return columns_; }
    const std::vector<Triplet>& triplets() const noexcept { return triplets_; }
    std::vector<Triplet>& triplets() noexcept { return triplets_; }

    static TripletMatrix fromDenseLongLong(
        const std::vector<std::vector<std::int64_t>>& values);

private:
    int rows_ = 0;
    int columns_ = 0;
    std::vector<Triplet> triplets_;
};

} // namespace gsb
