#include "gseigs/gseigs.hpp"

#include <algorithm>
#include <cmath>
#include <new>
#include <numeric>
#include <utility>

namespace gseigs {
namespace {

void set_error(std::string* error, const char* text) {
  if (error != nullptr) {
    *error = text;
  }
}

}  // namespace

const char* status_message(Status status) noexcept {
  switch (status) {
    case Status::ok:
      return "ok";
    case Status::invalid_dimensions:
      return "invalid matrix dimensions";
    case Status::invalid_target_count:
      return "invalid number of requested eigenvalues";
    case Status::non_finite_input:
      return "non-finite numeric input";
    case Status::invalid_sparsity:
      return "invalid sparse matrix storage";
    case Status::singular_matrix:
      return "the shifted matrix pencil is singular";
    case Status::factorization_failed:
      return "sparse factorization failed";
    case Status::not_converged:
      return "eigenpair iteration did not converge";
    case Status::numerical_failure:
      return "numerical failure";
    case Status::out_of_memory:
      return "working memory allocation failed";
  }
  return "unknown status";
}

SparseMatrix::SparseMatrix(std::int64_t n,
                           std::vector<std::int64_t> row_offsets,
                           std::vector<std::int64_t> column_indices,
                           std::vector<double> entries)
    : rows(n),
      cols(n),
      row_ptr(std::move(row_offsets)),
      col_ind(std::move(column_indices)),
      values(std::move(entries)) {}

SparseMatrix::SparseMatrix(std::int64_t nrows, std::int64_t ncols,
                           std::vector<std::int64_t> row_offsets,
                           std::vector<std::int64_t> column_indices,
                           std::vector<double> entries)
    : rows(nrows),
      cols(ncols),
      row_ptr(std::move(row_offsets)),
      col_ind(std::move(column_indices)),
      values(std::move(entries)) {}

SparseMatrix::SparseMatrix(std::int64_t nrows, std::int64_t ncols,
                           std::vector<std::int64_t> row_offsets,
                           std::vector<int> column_indices,
                           std::vector<double> entries)
    : rows(nrows), cols(ncols), row_ptr(std::move(row_offsets)), values(std::move(entries)) {
  col_ind.reserve(column_indices.size());
  for (int column : column_indices) {
    col_ind.push_back(static_cast<std::int64_t>(column));
  }
}

Status make_sparse_matrix(std::int64_t rows, std::int64_t cols,
                          std::vector<Triplet> triplets,
                          SparseMatrix& out, std::string* error) noexcept {
  try {
    if (rows <= 0 || cols <= 0) {
      set_error(error, "matrix dimensions must be positive");
      return Status::invalid_dimensions;
    }
    for (const Triplet& entry : triplets) {
      if (entry.row < 0 || entry.row >= rows || entry.col < 0 || entry.col >= cols) {
        set_error(error, "triplet index is outside the matrix");
        return Status::invalid_sparsity;
      }
      if (!std::isfinite(entry.value)) {
        set_error(error, "triplet contains a non-finite value");
        return Status::non_finite_input;
      }
    }

    std::sort(triplets.begin(), triplets.end(), [](const Triplet& lhs, const Triplet& rhs) {
      if (lhs.row != rhs.row) {
        return lhs.row < rhs.row;
      }
      return lhs.col < rhs.col;
    });

    SparseMatrix result;
    result.rows = rows;
    result.cols = cols;
    result.row_ptr.assign(static_cast<std::size_t>(rows) + 1, 0);
    result.col_ind.reserve(triplets.size());
    result.values.reserve(triplets.size());

    std::size_t cursor = 0;
    for (std::int64_t row = 0; row < rows; ++row) {
      while (cursor < triplets.size() && triplets[cursor].row == row) {
        const std::int64_t column = triplets[cursor].col;
        double value = 0.0;
        while (cursor < triplets.size() && triplets[cursor].row == row &&
               triplets[cursor].col == column) {
          value += triplets[cursor].value;
          ++cursor;
        }
        if (!std::isfinite(value)) {
          set_error(error, "summing duplicate triplets produced a non-finite value");
          return Status::non_finite_input;
        }
        if (value != 0.0) {
          result.col_ind.push_back(column);
          result.values.push_back(value);
        }
      }
      result.row_ptr[static_cast<std::size_t>(row) + 1] =
          static_cast<std::int64_t>(result.values.size());
    }
    out = std::move(result);
    return Status::ok;
  } catch (const std::bad_alloc&) {
    set_error(error, "memory allocation failed");
    return Status::out_of_memory;
  } catch (...) {
    set_error(error, "unexpected failure while constructing sparse matrix");
    return Status::numerical_failure;
  }
}

Status validate_matrix(const SparseMatrix& matrix, std::string* error) noexcept {
  if (matrix.rows <= 0 || matrix.cols <= 0) {
    set_error(error, "matrix dimensions must be positive");
    return Status::invalid_dimensions;
  }
  const std::size_t nrows = static_cast<std::size_t>(matrix.rows);
  if (matrix.row_ptr.size() != nrows + 1) {
    set_error(error, "row_ptr must have rows+1 entries");
    return Status::invalid_sparsity;
  }
  if (matrix.row_ptr.front() != 0) {
    set_error(error, "row_ptr must start at zero");
    return Status::invalid_sparsity;
  }
  if (matrix.row_ptr.back() < 0 ||
      static_cast<std::size_t>(matrix.row_ptr.back()) > matrix.values.size() ||
      matrix.values.size() != matrix.col_ind.size()) {
    set_error(error, "row_ptr, col_ind and values have inconsistent sizes");
    return Status::invalid_sparsity;
  }
  for (std::size_t i = 0; i < nrows; ++i) {
    if (matrix.row_ptr[i] > matrix.row_ptr[i + 1]) {
      set_error(error, "row_ptr must be nondecreasing");
      return Status::invalid_sparsity;
    }
  }
  for (std::int64_t index : matrix.col_ind) {
    if (index < 0 || index >= matrix.cols) {
      set_error(error, "column index is outside the matrix");
      return Status::invalid_sparsity;
    }
  }
  for (double value : matrix.values) {
    if (!std::isfinite(value)) {
      set_error(error, "matrix contains a non-finite value");
      return Status::non_finite_input;
    }
  }
  return Status::ok;
}

}  // namespace gseigs
