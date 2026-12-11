#include "robust_regression/robust_regression.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

std::uint64_t splitmix64(std::uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30U)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27U)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31U);
}

double symmetric(std::uint64_t& state) {
    const std::uint64_t z = splitmix64(state += 0x9e3779b97f4a7c15ULL);
    return static_cast<double>(z >> 11U) * 0x1.0p-52 - 1.0;
}

}  // namespace

int main(int argc, char** argv) {
    std::size_t samples = 1000000;
    std::size_t dimension = 16;
    double minimum_throughput = 0.0;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--samples") == 0 && i + 1 < argc) {
            samples = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--dimension") == 0 && i + 1 < argc) {
            dimension = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--minimum-throughput") == 0 &&
                   i + 1 < argc) {
            minimum_throughput = std::strtod(argv[++i], nullptr);
        }
    }

    robust_regression::RobustLinearRegression model(dimension);
    std::vector<double> x(dimension);
    std::uint64_t state = 0xabcdef1234567890ULL;

    const auto start = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < samples; ++i) {
        double y = 0.25;
        for (std::size_t j = 0; j < dimension; ++j) {
            x[j] = symmetric(state);
            y += (0.3 + 0.01 * static_cast<double>(j)) * x[j];
        }
        model.add_sample(x, y, 1.0);
    }
    const auto stop = std::chrono::steady_clock::now();
    const double seconds =
        std::chrono::duration<double>(stop - start).count();
    const double throughput =
        seconds > 0.0 ? static_cast<double>(samples) / seconds : 0.0;

    const auto result = model.fit();
    std::printf(
        "samples=%zu dimension=%zu seconds=%.6f throughput=%.0f/s "
        "memory=%zu bytes residual_scale=%.12g\n",
        samples, dimension, seconds, throughput, model.memory_bytes(),
        result.residual_scale);
    if (!result.valid) {
        std::fprintf(stderr, "fit did not become valid\n");
        return 1;
    }
    for (double v : result.coefficients) {
        if (!std::isfinite(v)) {
            std::fprintf(stderr, "non-finite coefficient\n");
            return 1;
        }
    }
    if (model.memory_bytes() >= 12ULL * 1024ULL * 1024ULL) {
        std::fprintf(stderr, "memory budget exceeded\n");
        return 1;
    }
    if (minimum_throughput > 0.0 && throughput < minimum_throughput) {
        std::fprintf(stderr, "throughput %.0f/s below %.0f/s\n", throughput,
                     minimum_throughput);
        return 1;
    }
    return 0;
}
