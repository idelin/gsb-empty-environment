#include "sparse_ba/sparse_ba.hpp"

#include <sys/resource.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <random>
#include <string_view>
#include <vector>

namespace {

struct LinearBlock {
    int first = 0;
    int second = 0;
    double jacobian[4] = {};
    double target[2] = {};
};

long peak_rss_bytes() {
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
#ifdef __APPLE__
    return usage.ru_maxrss;
#else
    return usage.ru_maxrss * 1024L;
#endif
}

}  // namespace

int main(int argc, char** argv) {
    const bool banded = argc > 1 && std::string_view(argv[1]) == "banded";
    constexpr int parameter_count = 30000;
    constexpr int block_count = 100000;
    std::mt19937_64 random(2026);
    std::normal_distribution<double> normal(0.0, 1.0);
    std::uniform_int_distribution<int> index_distribution(0, parameter_count - 1);

    std::vector<double> truth(parameter_count);
    for (double& value : truth) {
        value = normal(random);
    }
    std::vector<LinearBlock> blocks;
    blocks.reserve(block_count);
    for (int observation = 0; observation < block_count; ++observation) {
        LinearBlock block;
        block.first = index_distribution(random);
        if (banded) {
            block.second = (block.first + 1) % parameter_count;
            if (block.first > block.second) {
                std::swap(block.first, block.second);
            }
        } else {
            do {
                block.second = index_distribution(random);
            } while (block.second == block.first);
        }
        for (double& value : block.jacobian) {
            value = normal(random);
        }
        for (int row = 0; row < 2; ++row) {
            const double first =
                block.jacobian[static_cast<std::size_t>(row * 2)];
            const double second =
                block.jacobian[static_cast<std::size_t>(row * 2 + 1)];
            block.target[row] =
                first * truth[static_cast<std::size_t>(block.first)] +
                second * truth[static_cast<std::size_t>(block.second)];
        }
        blocks.push_back(block);
    }

    sparse_ba::Problem problem;
    problem.parameter_block_sizes.assign(parameter_count, 1);
    problem.residual_blocks.reserve(block_count);
    for (const LinearBlock& block : blocks) {
        problem.residual_blocks.emplace_back(
            2, std::vector<int>{block.first, block.second},
            [block](std::span<const double> x, std::span<double> residual,
                    std::span<double> jacobian) {
                residual[0] =
                    block.jacobian[0] * x[static_cast<std::size_t>(block.first)] +
                    block.jacobian[1] * x[static_cast<std::size_t>(block.second)] -
                    block.target[0];
                residual[1] =
                    block.jacobian[2] * x[static_cast<std::size_t>(block.first)] +
                    block.jacobian[3] * x[static_cast<std::size_t>(block.second)] -
                    block.target[1];
                jacobian[0] = block.jacobian[0];
                jacobian[1] = block.jacobian[1];
                jacobian[2] = block.jacobian[2];
                jacobian[3] = block.jacobian[3];
            });
    }

    sparse_ba::Options options;
    options.robust_kernel = sparse_ba::RobustKernel::None;
    options.max_iterations = 80;
    if (argc > 2 && std::string_view(argv[2]) == "pcg") {
        options.max_solver_memory_bytes = 0;
    }
    const auto start = std::chrono::steady_clock::now();
    const auto result = sparse_ba::optimize(
        problem, std::vector<double>(parameter_count, 0.0), options);
    const auto finish = std::chrono::steady_clock::now();
    const double elapsed =
        std::chrono::duration<double>(finish - start).count();

    std::cout << "status=" << static_cast<int>(result.status)
              << " iterations=" << result.iterations
              << " objective=" << result.objective
              << " gradient_inf=" << result.gradient_inf_norm
              << " seconds=" << elapsed
              << " peak_rss_mib="
              << static_cast<double>(peak_rss_bytes()) / (1024.0 * 1024.0)
              << " message=" << result.message << '\n';
    return result.converged() ? 0 : 1;
}

