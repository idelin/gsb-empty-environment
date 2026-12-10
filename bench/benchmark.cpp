#include "weighted_kcenter.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <sys/resource.h>
#endif

namespace {

struct Dataset {
    std::size_t sample_count;
    std::size_t dimensions;
    std::vector<double> points;
    std::vector<double> weights;
};

std::uint64_t next_random(std::uint64_t& state) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

double uniform(std::uint64_t& state, double low, double high) {
    const double unit =
        static_cast<double>(next_random(state) >> 11) *
        (1.0 / 9007199254740992.0);
    return low + (high - low) * unit;
}

Dataset make_dataset(std::size_t sample_count, std::size_t dimensions) {
    Dataset data{sample_count, dimensions,
                 std::vector<double>(sample_count * dimensions),
                 std::vector<double>(sample_count)};
    std::uint64_t state = 0x9e3779b97f4a7c15ULL;

    constexpr std::size_t cluster_count = 768;
    std::vector<double> cluster_centers(cluster_count * dimensions);
    for (double& coordinate : cluster_centers) {
        coordinate = uniform(state, -1.0e7, 1.0e7);
    }

    for (std::size_t i = 0; i < sample_count; ++i) {
        const std::size_t cluster = i % cluster_count;
        for (std::size_t j = 0; j < dimensions; ++j) {
            double value =
                cluster_centers[cluster * dimensions + j] +
                uniform(state, -2500.0, 2500.0);
            if (i % 20000 == 0) {
                value += uniform(state, -2.0e7, 2.0e7);
            }
            data.points[i * dimensions + j] = value;
        }

        double weight = std::exp(uniform(state, -10.0, 2.5));
        if (i % 997 == 0) {
            weight = 0.0;
        }
        data.weights[i] = weight;
    }

    // Repeated samples exercise exact-coincidence handling without using
    // additional input memory for a full duplicate matrix.
    for (std::size_t i = 1; i < sample_count; i += 1009) {
        const std::size_t source = (i * 37) % sample_count;
        std::copy_n(data.points.data() + source * dimensions,
                    dimensions,
                    data.points.data() + i * dimensions);
    }
    return data;
}

double objective(const Dataset& data,
                 const weighted_kcenter::Result& result) {
    double maximum = 0.0;
    for (std::size_t i = 0; i < data.sample_count; ++i) {
        const std::size_t center =
            result.center_indices[result.assignments[i]];
        double sum = 0.0;
        for (std::size_t j = 0; j < data.dimensions; ++j) {
            const double delta =
                data.points[i * data.dimensions + j] -
                data.points[center * data.dimensions + j];
            sum += delta * delta;
        }
        maximum = std::max(maximum, data.weights[i] * std::sqrt(sum));
    }
    return maximum;
}

std::size_t peak_rss_kib() {
#if defined(__APPLE__)
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        return static_cast<std::size_t>(usage.ru_maxrss / 1024);
    }
#endif
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::size_t sample_count = 500000;
    std::size_t dimensions = 16;
    std::size_t center_count = 256;
    std::size_t refinement_rounds = 6;
    std::size_t start_count = 2;

    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string option = argv[i];
        const std::size_t value =
            static_cast<std::size_t>(std::strtoull(argv[i + 1], nullptr, 10));
        if (option == "--points") {
            sample_count = value;
        } else if (option == "--dimensions") {
            dimensions = value;
        } else if (option == "--centers") {
            center_count = value;
        } else if (option == "--rounds") {
            refinement_rounds = value;
        } else if (option == "--starts") {
            start_count = value;
        } else {
            std::cerr << "unknown option: " << option << '\n';
            return 2;
        }
    }

    try {
        const Dataset data = make_dataset(sample_count, dimensions);
        weighted_kcenter::Config config;
        config.center_count = center_count;
        config.refinement_rounds = refinement_rounds;
        config.start_count = start_count;

        const auto start = std::chrono::steady_clock::now();
        const weighted_kcenter::Result result = weighted_kcenter::compress(
            data.points,
            data.sample_count,
            data.dimensions,
            data.weights,
            config);
        const auto stop = std::chrono::steady_clock::now();
        const double elapsed =
            std::chrono::duration<double>(stop - start).count();

        const double recomputed = objective(data, result);
        const double mismatch =
            result.maximum_weighted_radius == 0.0
                ? recomputed
                : std::abs(recomputed - result.maximum_weighted_radius) /
                      result.maximum_weighted_radius;

        std::cout << std::fixed << std::setprecision(4);
        std::cout << "samples=" << sample_count
                  << " dimensions=" << dimensions
                  << " centers=" << result.center_indices.size() << '\n';
        std::cout << "elapsed_seconds=" << elapsed << '\n';
        std::cout << "maximum_weighted_radius="
                  << result.maximum_weighted_radius << '\n';
        std::cout << "recomputed_objective=" << recomputed << '\n';
        std::cout << "relative_objective_mismatch=" << mismatch << '\n';
        std::cout << "refinement_steps=" << result.refinement_steps << '\n';
        std::cout << "peak_rss_mib="
                  << static_cast<double>(peak_rss_kib()) / 1024.0 << '\n';
        return std::isfinite(recomputed) && mismatch <= 1.0e-9 ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << "benchmark failed: " << error.what() << '\n';
        return 1;
    }
}
