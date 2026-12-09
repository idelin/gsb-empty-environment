#include "nn_cp/nn_cp.hpp"

#include <cmath>
#include <cstdio>
#include <vector>

int main() {
    constexpr int d0 = 24, d1 = 24, d2 = 8, rank = 3;
    std::vector<double> tensor(static_cast<std::size_t>(d0) * d1 * d2, 0.0);
    for (int i = 0; i < d0; ++i) {
        for (int j = 0; j < d1; ++j) {
            for (int k = 0; k < d2; ++k) {
                tensor[(static_cast<std::size_t>(i) * d1 + j) * d2 + k] =
                    std::exp(-0.5 * ((i - 12) / 3.0) * ((i - 12) / 3.0)) *
                        std::exp(-0.5 * ((j - 12) / 3.0) * ((j - 12) / 3.0)) *
                        std::exp(-0.5 * ((k - 4) / 1.2) * ((k - 4) / 1.2)) +
                    0.1 * (i + 1) * (j + 1) * (k + 1) / 4608.0;
            }
        }
    }

    nncp::Options options;
    options.rank = rank;
    options.relative_tolerance = 5.0e-4;
    options.max_iterations = 300;
    options.inner_passes = 12;
    options.seed = 20261210;

    nncp::Result result =
        nncp::factorize_cp(tensor.data(), d0, d1, d2, options);
    const double verified = nncp::relative_reconstruction_error(
        tensor.data(), d0, d1, d2, result.factors);

    std::printf("iterations=%d converged=%d report_rel=%.6g verified_rel=%.6g "
                "elapsed_ms=%.3f backend=%s\n",
                result.report.iterations,
                static_cast<int>(result.report.converged),
                result.report.relative_error, verified, result.report.elapsed_ms,
                result.report.backend.c_str());
    return result.report.converged && verified < 1.0e-3 ? 0 : 1;
}
