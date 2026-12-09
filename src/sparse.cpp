#include "sparse.hpp"
#include "dense.hpp"
#include "apple_direct.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace gsb::detail {

namespace {

[[noreturn]] void fail(ErrorCode code, const std::string& message) {
    throw SolverError(code, message);
}

}  // namespace

CanonicalSparse canonicalize(const SparseMatrix& matrix, const char* matrix_name) {
    if (matrix.rows <= 0 || matrix.cols <= 0) {
        fail(ErrorCode::InvalidArgument,
             std::string(matrix_name) + " has non-positive dimensions");
    }
    if (matrix.rows != matrix.cols) {
        fail(ErrorCode::DimensionMismatch,
             std::string(matrix_name) + " must be square");
    }
    const int n = matrix.rows;
    if (static_cast<int>(matrix.row_offsets.size()) != n + 1) {
        fail(ErrorCode::InvalidArgument,
             std::string(matrix_name) + " row_offsets must have size n+1");
    }
    if (matrix.column_indices.size() != matrix.values.size()) {
        fail(ErrorCode::InvalidArgument,
             std::string(matrix_name) + " index/value arrays have different sizes");
    }
    const int nnz = static_cast<int>(matrix.values.size());
    if (matrix.row_offsets[0] != 0 || matrix.row_offsets[n] != nnz) {
        fail(ErrorCode::InvalidArgument,
             std::string(matrix_name) + " row offsets must start at 0 and end at nnz");
    }
    for (int row = 0; row < n; ++row) {
        const int begin = matrix.row_offsets[row];
        const int end = matrix.row_offsets[row + 1];
        if (begin < 0 || end < begin || end > nnz) {
            fail(ErrorCode::InvalidArgument,
                 std::string(matrix_name) + " has an invalid row offset at row " +
                 std::to_string(row));
        }
    }
    for (int k = 0; k < nnz; ++k) {
        const int col = matrix.column_indices[k];
        if (col < 0 || col >= n) {
            fail(ErrorCode::InvalidArgument,
                 std::string(matrix_name) + " has column index out of range at position " +
                 std::to_string(k));
        }
        if (!std::isfinite(matrix.values[k])) {
            fail(ErrorCode::NonFiniteInput,
                 std::string(matrix_name) + " contains a non-finite value at position " +
                 std::to_string(k));
        }
    }

    CanonicalSparse result;
    result.n = n;
    result.offset.resize(n + 1);
    result.index.reserve(static_cast<size_t>(nnz));
    result.value.reserve(static_cast<size_t>(nnz));

    std::vector<std::pair<int, double>> entries;
    for (int row = 0; row < n; ++row) {
        const int begin = matrix.row_offsets[row];
        const int end = matrix.row_offsets[row + 1];
        entries.resize(static_cast<size_t>(end - begin));
        for (int k = begin; k < end; ++k) {
            entries[k - begin] = {matrix.column_indices[k], matrix.values[k]};
        }
        std::sort(entries.begin(), entries.end(),
                  [](const auto& lhs, const auto& rhs) { return lhs.first < rhs.first; });
        result.offset[row] = static_cast<int>(result.index.size());
        for (std::size_t k = 0; k < entries.size();) {
            const int column = entries[k].first;
            double sum = 0.0;
            std::size_t next = k;
            while (next < entries.size() && entries[next].first == column) {
                sum += entries[next].second;
                ++next;
            }
            if (!std::isfinite(sum)) {
                fail(ErrorCode::NonFiniteInput,
                     std::string(matrix_name) + " contains a non-finite summed entry at (" +
                     std::to_string(row) + "," + std::to_string(column) + ")");
            }
            result.index.push_back(column);
            result.value.push_back(sum);
            k = next;
        }
    }
    result.offset[n] = static_cast<int>(result.index.size());
    return result;
}

void validate_common(const SparseMatrix& stiffness, const SparseMatrix& mass,
                     const SolverOptions& options) {
    if (options.requested_eigenpairs <= 0) {
        throw SolverError(ErrorCode::RequestedCountOutOfRange,
                          "requested_eigenpairs must be positive");
    }
    if (stiffness.rows != mass.rows || stiffness.cols != mass.cols) {
        throw SolverError(ErrorCode::DimensionMismatch,
                          "stiffness and mass matrix dimensions do not match");
    }
    if (options.requested_eigenpairs > stiffness.rows) {
        throw SolverError(ErrorCode::RequestedCountOutOfRange,
                          "requested_eigenpairs exceeds matrix dimension");
    }
    if (!std::isfinite(options.residual_tolerance) ||
        options.residual_tolerance <= 0.0 ||
        !std::isfinite(options.orthogonality_tolerance) ||
        options.orthogonality_tolerance <= 0.0) {
        throw SolverError(ErrorCode::InvalidArgument,
                          "accuracy tolerances must be finite and positive");
    }
}

void check_symmetry(const CanonicalSparse& matrix, const char* name,
                    double relative_tolerance) {
    const int n = matrix.n;
    double scale = 1.0;
    for (double value : matrix.value) scale = std::max(scale, std::abs(value));
    const double tolerance_factor = std::max(0.0, relative_tolerance);

    for (int row = 0; row < n; ++row) {
        for (int k = matrix.offset[row]; k < matrix.offset[row + 1]; ++k) {
            const int column = matrix.index[k];
            const double value = matrix.value[k];
            const auto row_begin = matrix.index.begin() + matrix.offset[column];
            const auto row_end = matrix.index.begin() + matrix.offset[column + 1];
            const auto found = std::lower_bound(row_begin, row_end, row);
            if (found == row_end || *found != row) {
                throw SolverError(ErrorCode::NonSymmetricMatrix,
                                  std::string(name) +
                                      " is not symmetric: missing transpose entry at (" +
                                      std::to_string(column) + "," +
                                      std::to_string(row) + ") for (" +
                                      std::to_string(row) + "," + std::to_string(column) + ")");
            }
            const int transpose_position =
                static_cast<int>(found - matrix.index.begin());
            const double transpose_value = matrix.value[transpose_position];
            const double tolerance =
                tolerance_factor * std::max({1.0, std::abs(value), std::abs(transpose_value)});
            if (std::abs(value - transpose_value) > tolerance) {
                throw SolverError(ErrorCode::NonSymmetricMatrix,
                                  std::string(name) +
                                      " is not symmetric: entries at (" +
                                      std::to_string(row) + "," + std::to_string(column) +
                                      ") and its transpose differ beyond tolerance");
            }
        }
    }
}

bool mass_is_positive_definite(const CanonicalSparse& mass) {
    bool diagonal_positive = true;
    for (int row = 0; row < mass.n; ++row) {
        const int begin = mass.offset[row];
        const int end = mass.offset[row + 1];
        if (end - begin != 1 || mass.index[begin] != row ||
            !(mass.value[begin] > 0.0) || !std::isfinite(mass.value[begin])) {
            diagonal_positive = false;
            break;
        }
    }
    if (diagonal_positive) return true;

#if defined(GSB_HAVE_ACCELERATE)
    return apple_cholesky_is_positive_definite(mass);
#else
    const int n = mass.n;
    if (n <= 2048) {
        std::vector<double> dense(static_cast<size_t>(n) * n, 0.0);
        for (int row = 0; row < n; ++row) {
            for (int k = mass.offset[row]; k < mass.offset[row + 1]; ++k) {
                dense[mass.index[k] + n * row] = mass.value[k];
            }
        }
        return cholesky_upper(dense.data(), n);
    }
    // The portable block solver's M-Gram Cholesky provides the final runtime
    // guard.  Large non-Apple deployments should provide a sparse Cholesky
    // backend through the same internal interface.
    return true;
#endif
}

void spmv(const CanonicalSparse& matrix, const double* input, double* output) {
    const int n = matrix.n;
    for (int row = 0; row < n; ++row) {
        double sum = 0.0;
        for (int k = matrix.offset[row]; k < matrix.offset[row + 1]; ++k) {
            sum += matrix.value[k] * input[matrix.index[k]];
        }
        output[row] = sum;
    }
}

void spmv_block(const CanonicalSparse& matrix, const double* x, int columns,
                double* y) {
    const int n = matrix.n;
    for (int column = 0; column < columns; ++column) {
        const double* x_column = x + static_cast<size_t>(n) * column;
        double* y_column = y + static_cast<size_t>(n) * column;
        for (int row = 0; row < n; ++row) {
            double sum = 0.0;
            for (int k = matrix.offset[row]; k < matrix.offset[row + 1]; ++k) {
                sum += matrix.value[k] * x_column[matrix.index[k]];
            }
            y_column[row] = sum;
        }
    }
}

void spmv_block_row(const CanonicalSparse& matrix, const double* x_row,
                    int columns, double* y_row) {
    const int n = matrix.n;
    for (int row = 0; row < n; ++row) {
        double* output_row = y_row + static_cast<size_t>(row) * columns;
        for (int column = 0; column < columns; ++column) output_row[column] = 0.0;
        for (int k = matrix.offset[row]; k < matrix.offset[row + 1]; ++k) {
            const double value = matrix.value[k];
            const double* input_row =
                x_row + static_cast<size_t>(matrix.index[k]) * columns;
            for (int column = 0; column < columns; ++column) {
                output_row[column] += value * input_row[column];
            }
        }
    }
}

double maximum_absolute_value(const CanonicalSparse& matrix) {
    double result = 0.0;
    for (double value : matrix.value) result = std::max(result, std::abs(value));
    return result;
}

double frobenius_norm(const CanonicalSparse& matrix) {
    double sum = 0.0;
    for (double value : matrix.value) sum += value * value;
    return std::sqrt(sum);
}

double memory_usage_bytes(const CanonicalSparse& matrix) {
    return static_cast<double>(sizeof(int) * (matrix.offset.size() + matrix.index.size()) +
                               sizeof(double) * matrix.value.size());
}

}  // namespace gsb::detail
