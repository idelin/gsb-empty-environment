#pragma once

#include "gsb/generalized_eigensolver.hpp"

#include <vector>

namespace gsb::detail {

struct CanonicalSparse {
    int n = 0;
    std::vector<int> offset;
    std::vector<int> index;
    std::vector<double> value;
};

CanonicalSparse canonicalize(const SparseMatrix& matrix, const char* matrix_name);

void validate_common(const SparseMatrix& stiffness, const SparseMatrix& mass,
                     const SolverOptions& options);

void check_symmetry(const CanonicalSparse& matrix, const char* name,
                    double relative_tolerance);

bool mass_is_positive_definite(const CanonicalSparse& mass);

void spmv(const CanonicalSparse& matrix, const double* input, double* output);

// Block SpMV.  X and Y are n x columns column-major with leading dimension n.
void spmv_block(const CanonicalSparse& matrix, const double* x, int columns,
                double* y);

// Block SpMV for row-major n x columns matrices: element (i,j) is at
// x[i * columns + j].  This layout lets the inner block loop vectorize and
// reuse each loaded CSR entry across all right-hand sides.
void spmv_block_row(const CanonicalSparse& matrix, const double* x_row,
                    int columns, double* y_row);

double maximum_absolute_value(const CanonicalSparse& matrix);

double frobenius_norm(const CanonicalSparse& matrix);

double memory_usage_bytes(const CanonicalSparse& matrix);

}  // namespace gsb::detail
