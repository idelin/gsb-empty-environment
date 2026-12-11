#include "gsb/svd.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    std::size_t n = 256;
    if (argc > 1) {
        n = static_cast<std::size_t>(std::strtoull(argv[1], nullptr, 10));
    }
    const std::string pattern = argc > 2 ? argv[2] : "random";

    std::vector<double> matrix(n * n, 0.0);
    if (pattern == "random") {
        std::mt19937_64 generator(20261212);
        std::uniform_real_distribution<double> distribution(-1.0, 1.0);
        for (double& value : matrix) {
            value = distribution(generator);
        }
    } else if (pattern == "diagonal") {
        for (std::size_t i = 0; i < n; ++i) {
            matrix[i * n + i] =
                std::pow(10.0, -14.0 * static_cast<double>(i) /
                                   static_cast<double>(std::max<std::size_t>(
                                       1, n - 1)));
        }
    } else if (pattern != "zero") {
        std::cerr << "unknown pattern: " << pattern << '\n';
        return 2;
    }
    std::vector<double> reference;
    if (n <= 512) {
        reference = matrix;
    }

    const auto start = std::chrono::steady_clock::now();
    const gsb::SvdResult result = gsb::svd(std::move(matrix), n, n);
    const auto stop = std::chrono::steady_clock::now();

    if (!result.ok()) {
        std::cerr << "SVD failed: " << gsb::status_message(result.status)
                  << '\n';
        return 1;
    }

    long double source = 0.0L;
    long double reconstructed_norm = 0.0L;
    if (!reference.empty()) {
        for (std::size_t i = 0; i < n; ++i) {
            for (std::size_t j = 0; j < n; ++j) {
                long double reconstructed = 0.0L;
                for (std::size_t k = 0; k < n; ++k) {
                    reconstructed +=
                        static_cast<long double>(result.u[i * n + k]) *
                        result.singular_values[k] *
                        result.vt[k * n + j];
                }
                reconstructed_norm += reconstructed * reconstructed;
                const long double expected = reference[i * n + j];
                source += expected * expected;
            }
        }
    }

    const double seconds =
        std::chrono::duration<double>(stop - start).count();
    std::cout << "n=" << n
              << " seconds=" << seconds
              << " gflop/s~=" << (4.0 * n * n * n / seconds / 1.0e9)
              << " rank=" << result.rank;
    if (!reference.empty()) {
        std::cout << " relative_reconstruction_norm_error="
                  << std::fabs(
                         std::sqrt(static_cast<double>(reconstructed_norm)) -
                         std::sqrt(static_cast<double>(source))) /
                         std::sqrt(static_cast<double>(source));
    }
    std::cout << '\n';
    return 0;
}
