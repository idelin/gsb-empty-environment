#pragma once

#include "sparse.hpp"

namespace gsb::detail {

struct ComputedMetrics {
    std::vector<double> residual_norms;
    double max_normalized_residual = 0.0;
    double max_mass_orthogonality = 0.0;
    std::vector<double> kx;
    std::vector<double> mx;
    std::vector<double> mass_gram;
};

ComputedMetrics compute_metrics(const CanonicalSparse& stiffness,
                                const CanonicalSparse& mass,
                                const std::vector<double>& eigenvalues,
                                const std::vector<double>& eigenvectors);

ComputedMetrics metrics_from_products(const CanonicalSparse& stiffness,
                                      const CanonicalSparse& mass,
                                      const std::vector<double>& eigenvalues,
                                      const std::vector<double>& eigenvectors,
                                      const std::vector<double>& kx,
                                      const std::vector<double>& mx);

double maximum_row_absolute_sum(const CanonicalSparse& matrix);

}  // namespace gsb::detail
