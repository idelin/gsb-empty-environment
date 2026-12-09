#include "sparse_solver.hpp"
#include "certify.hpp"
#include "dense.hpp"
#include "system.hpp"

#include <algorithm>
#include <cmath>

namespace gsb::detail {

SolveResult solve_dense(const CanonicalSparse& stiffness,
                         const CanonicalSparse& mass,
                         const SolverOptions& options) {
    const double start = monotonic_seconds();
    const int n = stiffness.n;
    const int k = options.requested_eigenpairs;

    std::vector<double> kd(static_cast<size_t>(n) * n, 0.0);
    std::vector<double> md(static_cast<size_t>(n) * n, 0.0);
    for (int row = 0; row < n; ++row) {
        for (int p = stiffness.offset[row]; p < stiffness.offset[row + 1]; ++p) {
            kd[stiffness.index[p] + n * row] = stiffness.value[p];
        }
        for (int p = mass.offset[row]; p < mass.offset[row + 1]; ++p) {
            md[mass.index[p] + n * row] = mass.value[p];
        }
    }

    if (!cholesky_upper(md.data(), n)) {
        throw SolverError(ErrorCode::NonPositiveDefiniteMass,
                          "mass matrix is not positive definite");
    }
    const std::vector<double> r = md;

    std::vector<double> b(static_cast<size_t>(n) * n);
    solve_right_upper(n, n, r.data(), kd.data(), b.data());

    std::vector<double> a(static_cast<size_t>(n) * n);
    for (int column = 0; column < n; ++column) {
        const double* rhs = b.data() + static_cast<size_t>(n) * column;
        double* result = a.data() + static_cast<size_t>(n) * column;
        for (int row = 0; row < n; ++row) {
            double value = rhs[row];
            for (int known = 0; known < row; ++known) {
                value -= r[known + n * row] * result[known];
            }
            result[row] = value / r[row + n * row];
        }
    }
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < j; ++i) {
            const double average = 0.5 * (a[i + n * j] + a[j + n * i]);
            a[i + n * j] = average;
            a[j + n * i] = average;
        }
    }

    std::vector<double> all_eigenvalues(n);
    std::vector<double> all_eigenvectors(static_cast<size_t>(n) * n);
    if (!symmetric_eigen(a.data(), n, all_eigenvalues.data(),
                         all_eigenvectors.data())) {
        throw SolverError(ErrorCode::SolverConvergenceFailure,
                          "dense symmetric eigensolver failed");
    }

    SolveResult result;
    result.eigenvalues.assign(all_eigenvalues.begin(),
                              all_eigenvalues.begin() + k);
    result.eigenvectors.resize(static_cast<size_t>(n) * k);
    for (int j = 0; j < k; ++j) {
        const double* y_column = all_eigenvectors.data() + static_cast<size_t>(n) * j;
        double* x_column = result.eigenvectors.data() + static_cast<size_t>(n) * j;
        solve_upper_vector(n, r.data(), y_column, x_column);
    }

    const auto metrics =
        compute_metrics(stiffness, mass, result.eigenvalues, result.eigenvectors);
    result.residual_norms = metrics.residual_norms;
    result.max_normalized_residual = metrics.max_normalized_residual;
    result.max_mass_orthogonality = metrics.max_mass_orthogonality;
    result.iterations = 1;
    result.subspace_dimension = n;
    result.used_direct_shift = false;
    result.elapsed_seconds = monotonic_seconds() - start;
    result.peak_rss_bytes = peak_rss_bytes();

    if (options.strict_accuracy &&
        (result.max_normalized_residual >= 1.0e-11 ||
         result.max_mass_orthogonality >= 1.0e-11)) {
        throw SolverError(ErrorCode::SolverConvergenceFailure,
                          "dense solver did not meet the required accuracy");
    }
    return result;
}

}  // namespace gsb::detail
