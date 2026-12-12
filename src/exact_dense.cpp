#include "exact_dense.hpp"

#include <stdexcept>

namespace symra::detail {

namespace {

struct DenseRrefResult {
    bool consistent = true;
    std::vector<uint32_t> pivot_columns;
    std::vector<uint32_t> pivot_rows;
    std::vector<uint32_t> free_columns;
};

DenseRrefResult rref(std::vector<std::vector<Rational>>& matrix,
                     uint32_t variables) {
    const uint32_t rows = static_cast<uint32_t>(matrix.size());
    DenseRrefResult result;
    uint32_t next_pivot_row = 0;
    for (uint32_t col = 0; col < variables; ++col) {
        uint32_t pivot = rows;
        for (uint32_t row = next_pivot_row; row < rows; ++row) {
            if (!matrix[row][col].is_zero()) {
                pivot = row;
                break;
            }
        }
        if (pivot == rows) {
            continue;
        }
        if (pivot != next_pivot_row) {
            std::swap(matrix[pivot], matrix[next_pivot_row]);
        }
        Rational inverse = Rational(1) / matrix[next_pivot_row][col];
        for (uint32_t j = col; j <= variables; ++j) {
            matrix[next_pivot_row][j] *= inverse;
        }
        for (uint32_t row = 0; row < rows; ++row) {
            if (row == next_pivot_row || matrix[row][col].is_zero()) {
                continue;
            }
            Rational factor = matrix[row][col];
            for (uint32_t j = col; j <= variables; ++j) {
                matrix[row][j] -= factor * matrix[next_pivot_row][j];
            }
        }
        result.pivot_columns.push_back(col);
        result.pivot_rows.push_back(next_pivot_row);
        ++next_pivot_row;
    }
    std::vector<uint8_t> is_pivot(variables, 0);
    for (uint32_t col : result.pivot_columns) {
        is_pivot[col] = 1;
    }
    for (uint32_t col = 0; col < variables; ++col) {
        if (!is_pivot[col]) {
            result.free_columns.push_back(col);
        }
    }
    for (uint32_t row = next_pivot_row; row < rows; ++row) {
        if (!matrix[row][variables].is_zero()) {
            result.consistent = false;
            break;
        }
    }
    return result;
}

SparseVector reconstruct_particular(
    const std::vector<std::vector<Rational>>& matrix,
    const DenseRrefResult& rref_result, uint32_t variables) {
    SparseVector solution(variables);
    for (std::size_t t = 0; t < rref_result.pivot_columns.size(); ++t) {
        solution.set(rref_result.pivot_columns[t],
                     matrix[rref_result.pivot_rows[t]][variables]);
    }
    return solution;
}

std::vector<SparseVector> reconstruct_kernel(
    const std::vector<std::vector<Rational>>& matrix,
    const DenseRrefResult& rref_result, uint32_t variables) {
    std::vector<SparseVector> basis;
    basis.reserve(rref_result.free_columns.size());
    for (uint32_t free_col : rref_result.free_columns) {
        SparseVector vector(variables);
        vector.set(free_col, Rational(1));
        for (std::size_t t = 0; t < rref_result.pivot_columns.size(); ++t) {
            const Rational value = matrix[rref_result.pivot_rows[t]][free_col];
            if (!value.is_zero()) {
                vector.set(rref_result.pivot_columns[t], -value);
            }
        }
        basis.push_back(std::move(vector));
    }
    return basis;
}

} // namespace

SolveResult solve_dense_exact(const SparseMatrix& matrix,
                              const SparseVector& rhs) {
    if (rhs.size() != matrix.rows()) {
        throw std::invalid_argument("right-hand side size mismatch");
    }
    const uint32_t rows = matrix.rows();
    const uint32_t cols = matrix.cols();
    std::vector<std::vector<Rational>> augmented(
        rows, std::vector<Rational>(cols + 1));
    for (uint32_t row = 0; row < rows; ++row) {
        for (const MatrixEntry& entry : matrix.row_entries(row)) {
            augmented[row][entry.col] = entry.value;
        }
        augmented[row][cols] = rhs.coefficient(row);
    }
    DenseRrefResult reduced = rref(augmented, cols);

    SolveResult result;
    result.rows = rows;
    result.cols = cols;
    result.rank = static_cast<uint32_t>(reduced.pivot_columns.size());
    result.pivot_columns = reduced.pivot_columns;
    result.free_columns = reduced.free_columns;
    result.kernel_basis = reconstruct_kernel(augmented, reduced, cols);
    if (reduced.consistent) {
        result.status = SolveStatus::Consistent;
        result.particular_solution =
            reconstruct_particular(augmented, reduced, cols);
        return result;
    }

    result.status = SolveStatus::Inconsistent;
    // Solve the dual strict-feasibility system:
    //   A^T z = 0,  b^T z = 1.
    std::vector<std::vector<Rational>> dual(
        cols + 1, std::vector<Rational>(rows + 1));
    for (uint32_t row = 0; row < rows; ++row) {
        for (const MatrixEntry& entry : matrix.row_entries(row)) {
            dual[entry.col][row] = entry.value;
        }
        dual[cols][row] = rhs.coefficient(row);
    }
    dual[cols][rows] = Rational(1);
    DenseRrefResult dual_reduced = rref(dual, rows);
    if (!dual_reduced.consistent) {
        throw std::logic_error(
            "infeasible system does not admit a strict dual certificate");
    }
    result.dual_certificate =
        reconstruct_particular(dual, dual_reduced, rows);
    return result;
}

} // namespace symra::detail
