#pragma once

#include <cstddef>
#include <span>
#include <vector>

namespace gsb::tensor_stats::detail {

bool all_finite(const double* values, std::size_t count) noexcept;

void symmetrize_copy(const double* input, double* output, std::size_t n) noexcept;

/// Symmetric eigendecomposition using cyclic Jacobi rotations.
/// `values` and `eigenvectors` are resized to n and n*n respectively.
/// `eigenvectors[row * n + column]` stores column k's eigenvector.
bool jacobi_eigen(
    const double* matrix,
    std::size_t n,
    std::vector<double>& scratch_matrix,
    std::vector<double>& scratch_vectors,
    std::vector<double>& values,
    std::vector<double>& eigenvectors,
    int max_sweeps = 160,
    int* sweeps_used = nullptr);

bool symmetric_matrix_log(
    const double* matrix,
    std::size_t n,
    double* output,
    std::vector<double>& scratch_matrix,
    std::vector<double>& scratch_vectors,
    std::vector<double>& values,
    std::vector<double>& eigenvectors);

bool symmetric_matrix_exp(
    const double* logarithm,
    std::size_t n,
    double* output,
    std::vector<double>& scratch_matrix,
    std::vector<double>& scratch_vectors,
    std::vector<double>& values,
    std::vector<double>& eigenvectors);

bool symmetric_matrix_inverse(
    const double* matrix,
    std::size_t n,
    double* output,
    std::vector<double>& scratch_matrix,
    std::vector<double>& scratch_vectors,
    std::vector<double>& values,
    std::vector<double>& eigenvectors);

void congruence_multiply(
    const double* x,
    const double* a,
    std::size_t n,
    double* y,
    std::vector<double>& scratch);

}  // namespace gsb::tensor_stats::detail
