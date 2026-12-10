#pragma once

#include <vector>

namespace slp {

enum class OrderingKind {
    Natural,
    MinimumDegree,
    ReverseCuthillMcKee
};

// Returns permutation with perm[new_position] = old_matrix_index.
// h_col_ptr/h_row_ind describe the lower triangle of a symmetric matrix in
// CSC form (each column contains rows >= column).
std::vector<int> computeOrdering(int n, const std::vector<int>& h_col_ptr,
                                const std::vector<int>& h_row_ind,
                                OrderingKind kind);

}  // namespace slp
