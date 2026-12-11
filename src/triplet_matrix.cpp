#include "gsb/triplet_matrix.hpp"

namespace gsb {

TripletMatrix TripletMatrix::fromDenseLongLong(
    const std::vector<std::vector<std::int64_t>>& values) {
    if (values.empty()) return TripletMatrix{0, 0, {}};
    const int rows = static_cast<int>(values.size());
    const int columns = static_cast<int>(values[0].size());
    std::vector<Triplet> triplets;
    triplets.reserve(static_cast<std::size_t>(rows) * columns);
    for (int row = 0; row < rows; ++row) {
        if (static_cast<int>(values[row].size()) != columns) {
            throw std::invalid_argument("dense matrix rows have different widths");
        }
        for (int column = 0; column < columns; ++column) {
            if (values[row][column] != 0) {
                triplets.emplace_back(row, column, BigInt(values[row][column]));
            }
        }
    }
    return TripletMatrix(rows, columns, std::move(triplets));
}

} // namespace gsb
