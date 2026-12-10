#pragma once

#include "sparse_lp/ordering.hpp"
#include "sparse_lp/sparse_cholesky.hpp"
#include "sparse_lp/sparse_matrix.hpp"

#include <memory>
#include <string>

namespace slp {

struct NewtonOptions {
    OrderingKind ordering = OrderingKind::MinimumDegree;

    // Columns with at least this many nonzeros are treated as dense rank-one
    // perturbations.  A value <= 0 selects an automatic threshold.
    int dense_nnz_threshold = 0;

    // Explicit dense columns.  When non-empty these take precedence over the
    // automatic density classification.
    std::vector<int> dense_columns;

    // Scaled Cholesky pivots below this value are reported as structurally
    // singular.  The diagonal is equilibrated to approximately one.
    double pivot_tolerance = 1.0e-14;

    // Optional positive diagonal lift used only for strongly scaled but
    // non-singular Newton systems.  Zero preserves strict singularity tests.
    double cholesky_regularization = 0.0;

    int iterative_refinements = 2;
    double refinement_residual_tolerance = 1.0e-12;

    // A successful factorization with a finite solution is returned even when
    // the final residual is only around this threshold.  Callers needing strict
    // Newton accuracy can lower it; the IPM uses a relaxed value near boundary.
    double failure_relative_tolerance = 1.0e-8;
};

struct NewtonSolveDiagnostics {
    FactorStatus status = FactorStatus::Ok;
    std::string message;
    int singular_row = -1;
    int singular_column = -1;

    double relative_residual = 0.0;
    double residual_inf = 0.0;
    double minimum_pivot = 0.0;
    int regularized_pivots = 0;
    int refinement_steps = 0;

    double pattern_seconds = 0.0;
    double assembly_seconds = 0.0;
    double factor_seconds = 0.0;
    double woodbury_seconds = 0.0;
    double total_seconds = 0.0;

    int constraint_rows = 0;
    int variable_cols = 0;
    int dense_column_count = 0;
    long long core_nnz = 0;
    long long factor_nnz = 0;
    long long contribution_records = 0;
};

// Solves the repeated reduced Newton system
//
//     H(d) y = rhs,  H(d) = A diag(d) A^T,  d_j > 0.
//
// High-degree columns are removed from the sparse Cholesky core and handled
// as rank-k Woodbury perturbations.  The symbolic factorization and assembly
// plan are reused for every Newton step.
class SparseNewtonSolver {
public:
    SparseNewtonSolver(const SparseMatrix& matrix, NewtonOptions options);

    int rows() const noexcept { return m_; }
    int cols() const noexcept { return n_; }
    const std::vector<int>& denseColumns() const noexcept { return dense_cols_; }
    const SparseCholesky& cholesky() const { return *chol_; }

    // scale has length A.cols() and contains the positive reduced diagonal
    // d_j = 1 / (z_j/(x_j-l_j) + w_j/(u_j-x_j)).
    bool solve(const std::vector<double>& scale,
               const std::vector<double>& rhs,
               std::vector<double>& solution,
               NewtonSolveDiagnostics& diagnostics);

    // H(d) * y using the same core-plus-dense decomposition.
    std::vector<double> normalMatrixVector(const std::vector<double>& scale,
                                           const std::vector<double>& y) const;

private:
    struct Contribution {
        std::uint32_t h_position;
        std::uint32_t first_local;
        std::uint32_t second_local;
    };

    struct DenseGaussian {
        int k = 0;
        std::vector<double> matrix;
        std::vector<int> pivot;
        FactorStatus status = FactorStatus::Ok;
    };

    void buildPatternAndPlan();
    void classifyDenseColumns();
    void assembleCore(const std::vector<double>& scale);
    void buildScaledDense(const std::vector<double>& scale,
                           const std::vector<double>& row_scale);
    void computeRowScale(const std::vector<double>& scale,
                         std::vector<double>& row_scale) const;

    const SparseMatrix& a_;
    NewtonOptions options_;
    int m_;
    int n_;

    std::vector<int> dense_cols_;
    std::vector<unsigned char> is_dense_;
    std::vector<int> sparse_cols_;

    // Lower-triangular CSC pattern of the sparse core K = A_s diag(d) A_s^T.
    std::vector<int> core_col_ptr_;
    std::vector<int> core_row_ind_;
    std::vector<double> core_values_;

    std::vector<Contribution> contributions_;
    std::vector<int> plan_column_;
    std::vector<int> plan_offset_;

    std::unique_ptr<SparseCholesky> chol_;

    std::vector<double> scaled_core_values_;
    std::vector<double> u_scaled_;  // column-major k * m
    std::vector<double> w_scaled_; // column-major k * m, S^{-1} U_scaled
    double setup_seconds_ = 0.0;
};

}  // namespace slp
