#include "certify.hpp"
#include "dense.hpp"

#include <cmath>

namespace gsb::detail {

double maximum_row_absolute_sum(const CanonicalSparse& matrix) {
    double result = 0.0;
    for (int row = 0; row < matrix.n; ++row) {
        double sum = 0.0;
        for (int k = matrix.offset[row]; k < matrix.offset[row + 1]; ++k) {
            sum += std::abs(matrix.value[k]);
        }
        result = std::max(result, sum);
    }
    return result;
}

ComputedMetrics compute_metrics(const CanonicalSparse& stiffness,
                                const CanonicalSparse& mass,
                                const std::vector<double>& eigenvalues,
                                const std::vector<double>& eigenvectors) {
    const int n = stiffness.n;
    const int k = static_cast<int>(eigenvalues.size());
    if (mass.n != n ||
        eigenvectors.size() != static_cast<size_t>(n) * static_cast<size_t>(k)) {
        throw SolverError(ErrorCode::DimensionMismatch,
                          "certification received inconsistent eigenpair arrays");
    }

    ComputedMetrics metrics;
    metrics.kx.resize(static_cast<size_t>(n) * k);
    metrics.mx.resize(static_cast<size_t>(n) * k);
    metrics.mass_gram.resize(static_cast<size_t>(k) * k);
    spmv_block(stiffness, eigenvectors.data(), k, metrics.kx.data());
    spmv_block(mass, eigenvectors.data(), k, metrics.mx.data());
    return metrics_from_products(stiffness, mass, eigenvalues, eigenvectors,
                                 metrics.kx, metrics.mx);
}

ComputedMetrics metrics_from_products(const CanonicalSparse& stiffness,
                                      const CanonicalSparse& mass,
                                      const std::vector<double>& eigenvalues,
                                      const std::vector<double>& eigenvectors,
                                      const std::vector<double>& kx_input,
                                      const std::vector<double>& mx_input) {
    const int n = stiffness.n;
    const int k = static_cast<int>(eigenvalues.size());
    if (mass.n != n ||
        eigenvectors.size() != static_cast<size_t>(n) * static_cast<size_t>(k) ||
        kx_input.size() != static_cast<size_t>(n) * static_cast<size_t>(k) ||
        mx_input.size() != static_cast<size_t>(n) * static_cast<size_t>(k)) {
        throw SolverError(ErrorCode::DimensionMismatch,
                          "certification products have inconsistent dimensions");
    }

    ComputedMetrics metrics;
    metrics.kx = kx_input;
    metrics.mx = mx_input;
    metrics.mass_gram.resize(static_cast<size_t>(k) * k);
    dense_atb(n, k, k, eigenvectors.data(), metrics.mx.data(),
              metrics.mass_gram.data());

    const double k_bound = maximum_row_absolute_sum(stiffness);
    const double m_bound = maximum_row_absolute_sum(mass);
    metrics.residual_norms.resize(k);

    for (int j = 0; j < k; ++j) {
        const double lambda = eigenvalues[j];
        double residual_square = 0.0;
        double x_square = 0.0;
        double kx_square = 0.0;
        double mx_square = 0.0;
        for (int i = 0; i < n; ++i) {
            const size_t base = static_cast<size_t>(n) * j + i;
            const double residual =
                metrics.kx[base] - lambda * metrics.mx[base];
            residual_square += residual * residual;
            const double x = eigenvectors[base];
            x_square += x * x;
            kx_square += metrics.kx[base] * metrics.kx[base];
            mx_square += metrics.mx[base] * metrics.mx[base];
        }
        const double residual_norm = std::sqrt(residual_square);
        const double x_norm = std::sqrt(x_square);
        const double equation_scale =
            std::sqrt(kx_square) + std::abs(lambda) * std::sqrt(mx_square);
        const double spectral_scale =
            (k_bound + std::abs(lambda) * m_bound) * std::max(1.0, x_norm);
        const double denominator = std::max({1.0, equation_scale, spectral_scale});
        metrics.residual_norms[j] = residual_norm / denominator;
        metrics.max_normalized_residual =
            std::max(metrics.max_normalized_residual, metrics.residual_norms[j]);
    }

    for (int j = 0; j < k; ++j) {
        for (int i = 0; i < k; ++i) {
            const double expected = (i == j ? 1.0 : 0.0);
            const double defect =
                std::abs(metrics.mass_gram[i + k * j] - expected);
            metrics.max_mass_orthogonality =
                std::max(metrics.max_mass_orthogonality, defect);
        }
    }
    return metrics;
}

}  // namespace gsb::detail

namespace gsb {

CertificationMetrics certify(const SparseMatrix& stiffness,
                             const SparseMatrix& mass,
                             const std::vector<double>& eigenvalues,
                             const std::vector<double>& eigenvectors) {
    const auto canonical_k = detail::canonicalize(stiffness, "stiffness");
    const auto canonical_m = detail::canonicalize(mass, "mass");
    detail::check_symmetry(canonical_k, "stiffness", 1.0e-13);
    detail::check_symmetry(canonical_m, "mass", 1.0e-13);
    if (!detail::mass_is_positive_definite(canonical_m)) {
        throw SolverError(ErrorCode::NonPositiveDefiniteMass,
                          "mass matrix is not positive definite");
    }
    const auto metrics =
        detail::compute_metrics(canonical_k, canonical_m, eigenvalues, eigenvectors);
    return {metrics.residual_norms, metrics.max_normalized_residual,
            metrics.max_mass_orthogonality};
}

}  // namespace gsb
