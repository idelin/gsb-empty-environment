#include <ewma_covariance.hpp>

#include <iomanip>
#include <iostream>
#include <vector>

int main() {
    using Real = long double;

    riskstats::EwmaConfig<Real> config;
    config.decay_tau = 2.0L;

    riskstats::EwmaCovariance<Real> monitor(2, config);
    const std::vector<Real> times = {0.0L, 0.7L, 1.9L, 3.1L, 4.8L};
    const std::vector<std::vector<Real>> features = {
        {0.10L, -0.20L},
        {0.35L, 0.05L},
        {-0.15L, 0.40L},
        {0.55L, 0.25L},
        {0.05L, -0.35L},
    };
    const std::vector<Real> weights = {1.0L, 0.8L, 1.2L, 0.9L, 1.1L};

    for (std::size_t i = 0; i < times.size(); ++i) {
        const auto result = monitor.add(times[i], features[i], weights[i]);
        if (!result) {
            std::cerr << "Invalid sample: " << riskstats::to_string(result.error) << '\n';
            return 1;
        }
    }

    const auto snapshot = monitor.snapshot();
    std::cout << std::setprecision(12) << std::fixed;
    std::cout << "status      : " << riskstats::to_string(snapshot.diagnostics.status)
              << '\n';
    std::cout << "rank        : " << snapshot.diagnostics.rank << " / "
              << snapshot.diagnostics.dimension << '\n';
    std::cout << "condition   : " << snapshot.diagnostics.condition_number << '\n';
    std::cout << "log det     : " << snapshot.diagnostics.log_determinant << '\n';
    std::cout << "covariance  :\n";
    for (std::size_t i = 0; i < snapshot.diagnostics.dimension; ++i) {
        for (std::size_t j = 0; j < snapshot.diagnostics.dimension; ++j) {
            std::cout << "  " << snapshot.covariance[i * snapshot.diagnostics.dimension + j];
        }
        std::cout << '\n';
    }
    std::cout << "inverse     :\n";
    for (std::size_t i = 0; i < snapshot.diagnostics.dimension; ++i) {
        for (std::size_t j = 0; j < snapshot.diagnostics.dimension; ++j) {
            std::cout << "  " << snapshot.inverse[i * snapshot.diagnostics.dimension + j];
        }
        std::cout << '\n';
    }
    return 0;
}
