#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace banded {

// Result codes are deliberately explicit: every failure path is reported
// without aborting, throwing, or returning a partially valid solution.
enum class Status : int {
    ok = 0,
    invalid_dimension,
    invalid_bandwidth,
    invalid_stride,
    null_pointer,
    non_finite_input,
    singular_matrix,
    numerical_failure,
    out_of_memory
};

const char* status_message(Status s) noexcept;

// Compact column-major band storage.
//
//   data[j * ld + (ku + i - j)] == A(i, j)
//
// for max(0, j-ku) <= i <= min(n-1, j+kl).  The only used part of each
// column is [0, kl+ku]; ld may be larger.  This is the same layout used by
// LAPACK's general-band format, minus the top fill rows.
//
// The factorizer overwrites the compact band with its L and U factors.  A
// separate fill arena of kl*n doubles is allocated for U fill created by
// partial pivoting.  The arena is the solver's only O(n*bandwidth) workspace.
struct BandMatrix {
    int n = 0;
    int kl = 0;
    int ku = 0;
    int ld = 0;
    double* data = nullptr;

    std::size_t used_elements() const {
        return (n > 0 && ld > 0) ? static_cast<std::size_t>(n) * ld : 0;
    }
};

struct Options {
    // Number of candidate vectors per block 1-norm estimation round.
    int condition_vectors = 4;
    // Number of Hager/Higham sign-refinement rounds.
    int condition_iterations = 2;
    // If true, keep a copy of the original band (n*(kl+ku+1) doubles) so
    // the solver can compute true residuals and perform iterative
    // refinement without the caller retaining the matrix.
    bool keep_original = false;
    // Refinement is stopped once max relative residual is below this.
    double refinement_target = 5.0e-12;
    int max_refinement_steps = 2;
    bool estimate_condition = true;
    bool check_finite_rhs = true;
    // Absolute pivot floor.  Zero means only an exactly zero pivot is
    // declared singular; near-singular but nonzero pivots are accepted and
    // reported through the condition estimate.
    double pivot_floor = 0.0;
};

struct Diagnostics {
    // Natural logarithm of |det(A)|.  Finite even when det(A) is far
    // outside the dynamic range of a double.
    double log_abs_det = 0.0;
    // -1, +1, or 0 for a singular matrix.
    int det_sign = 0;
    // Exact (compensated) 1-norm of the input matrix.
    double norm1_A = 0.0;
    // Estimate of ||A^{-1}||_1 from the factored matrix.
    double inv_norm1_estimate = 0.0;
    // norm1_A * inv_norm1_estimate.
    double cond1_estimate = 0.0;
    // Maximum over right-hand sides of
    //   ||b - A*x||_1 / (||A||_1 * ||x||_1 + ||b||_1).
    // Populated when an original matrix is available.
    double max_rel_residual = 0.0;
    bool residual_checked = false;
    int refinement_steps = 0;
    int condition_solves = 0;
    std::size_t workspace_bytes = 0;
};

// A reusable factorization.  The object holds the pivot sequence, row
// scales, and the U-fill arena.  It references (does not own) the caller's
// compact band storage, which must outlive the factorization.
class Factorization {
public:
    Factorization();
    ~Factorization();
    Factorization(Factorization&&) noexcept;
    Factorization& operator=(Factorization&&) noexcept;

    Factorization(const Factorization&) = delete;
    Factorization& operator=(const Factorization&) = delete;

    // Factor the compact band in place.  On success the caller's matrix
    // contains the L/U factors in the layout described below.
    Status factorize_in_place(const BandMatrix& A, const Options& options = Options());

    // Solve A * X = B for nrhs right-hand sides.  B is row-major with
    // leading dimension ldb >= nrhs and is overwritten with the solution.
    // The diagnostics are filled when non-null.
    Status solve(double* B, int nrhs, int ldb, Diagnostics* diagnostics = nullptr) const;

    // Factor a copy of A and keep the original band for residual checking
    // and iterative refinement.  The caller's data is not modified.  This
    // path needs n*(2*kl+ku+1) doubles of workspace in addition to A.
    Status factorize_copy(const BandMatrix& A, const Options& options = Options());

    // Solve and, when the original band is available, run iterative
    // refinement until the true relative residual meets the configured
    // target.  If no original band is available this is equivalent to solve().
    Status solve_refined(double* B, int nrhs, int ldb, Diagnostics* diagnostics = nullptr);

    bool valid() const noexcept;
    int order() const noexcept;
    int lower_bandwidth() const noexcept;
    int upper_bandwidth() const noexcept;

    // Compute the true relative residual of a known solution X (row-major,
    // n by ldb) against a separate original band matrix.
    static Status true_relative_residual(
        const BandMatrix& original,
        const double* B,
        int ldb,
        const double* X,
        int ldx,
        int nrhs,
        double* out_max_relative_residual);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// One-shot convenience entry point: factor in place, solve, and fill all
// diagnostics.  A = L*U is left in A.
Status banded_solve_in_place(
    const BandMatrix& A,
    double* B,
    int nrhs,
    int ldb,
    Diagnostics* diagnostics = nullptr,
    const Options& options = Options());

}  // namespace banded
