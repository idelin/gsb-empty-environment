#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace gsb {

enum class ErrorCode {
    InvalidArgument,
    DimensionMismatch,
    NonFiniteInput,
    NonSymmetricMatrix,
    NonPositiveDefiniteMass,
    RequestedCountOutOfRange,
    SolverConvergenceFailure,
    ResourceLimit
};

class SolverError : public std::runtime_error {
public:
    SolverError(ErrorCode code, std::string message);
    ErrorCode code() const noexcept { return code_; }

private:
    ErrorCode code_;
};

struct SparseMatrix {
    int rows = 0;
    int cols = 0;
    std::vector<int> row_offsets;
    std::vector<int> column_indices;
    std::vector<double> values;
};

struct SolverOptions {
    int requested_eigenpairs = 32;

    // Width of each block.  The solver always uses at least requested_eigenpairs.
    int block_size = 48;

    // Maximum number of M-orthonormal vectors retained in the search subspace.
    int max_subspace_dimension = 160;

    // Maximum thick-restarted Davidson/Lanczos outer iterations.
    int max_iterations = 80;

    // Internal residual target.  The public acceptance threshold is 1e-11;
    // this margin keeps the returned metrics strictly below it.
    double residual_tolerance = 1.0e-12;

    double orthogonality_tolerance = 1.0e-14;

    // Symmetry check tolerance, relative to the largest absolute entry.
    double symmetry_relative_tolerance = 1.0e-13;

    // Use the platform sparse direct shift-invert backend when available.
    bool use_direct_shift = true;

    // Negative shift magnitude as a fraction of a diagonal eigenvalue scale.
    double shift_fraction = 1.0e-7;

    // Number of final Rayleigh/refinement cycles.
    int refinement_cycles = 4;

    // If true, raise when the requested accuracy cannot be certified.
    bool strict_accuracy = true;
};

struct SolveResult {
    // Sorted non-decreasing generalized eigenvalues, length requested.
    std::vector<double> eigenvalues;

    // Column-major M-orthonormal eigenvectors:
    // eigenvectors[i + n * j] is component i of eigenvector j.
    std::vector<double> eigenvectors;

    // Per-pair normalized residual used by the solver's final certification.
    std::vector<double> residual_norms;

    // Maximum absolute M-orthogonality defect over all returned pairs.
    double max_mass_orthogonality = 0.0;

    double max_normalized_residual = 0.0;

    int iterations = 0;
    int subspace_dimension = 0;
    bool used_direct_shift = false;
    double elapsed_seconds = 0.0;
    std::uint64_t peak_rss_bytes = 0;
};

// Solve K x = lambda M x for the algebraically smallest requested pairs.
// K must be finite and symmetric; M must be finite, symmetric and positive
// definite.  Eigenvectors are normalized so that X^T M X = I.
SolveResult solve_smallest_generalized(const SparseMatrix& stiffness,
                                     const SparseMatrix& mass,
                                     const SolverOptions& options = {});

// Convenience overload with an explicit requested count.
SolveResult solve_smallest_generalized(const SparseMatrix& stiffness,
                                     const SparseMatrix& mass,
                                     int requested_eigenpairs,
                                     const SolverOptions& options = {});

// Compute the certification metrics for an already returned set.
struct CertificationMetrics {
    std::vector<double> residual_norms;
    double max_normalized_residual = 0.0;
    double max_mass_orthogonality = 0.0;
};

CertificationMetrics certify(const SparseMatrix& stiffness,
                             const SparseMatrix& mass,
                             const std::vector<double>& eigenvalues,
                             const std::vector<double>& eigenvectors);

}  // namespace gsb
