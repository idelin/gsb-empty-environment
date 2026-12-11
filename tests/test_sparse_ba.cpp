#include "sparse_ba/sparse_ba.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <vector>

namespace {

using sparse_ba::Options;
using sparse_ba::Problem;
using sparse_ba::ResidualBlock;
using sparse_ba::StatusCode;

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

double infinity_norm(const std::vector<double>& values) {
    double norm = 0.0;
    for (double value : values) {
        norm = std::max(norm, std::abs(value));
    }
    return norm;
}

void test_linear_blocks() {
    Problem problem;
    problem.parameter_block_sizes = {2, 1};
    problem.residual_blocks = {
        ResidualBlock(2, {0},
                      [](std::span<const double> x, std::span<double> residual,
                         std::span<double> jacobian) {
                          residual[0] = x[0] + x[1] - 4.0;
                          residual[1] = 2.0 * x[0] - x[1] - 1.0;
                          jacobian[0] = 1.0;
                          jacobian[1] = 1.0;
                          jacobian[2] = 2.0;
                          jacobian[3] = -1.0;
                      }),
        ResidualBlock(1, {1},
                      [](const double* x, double* residual, double* jacobian) {
                          residual[0] = x[2] + 7.0;
                          jacobian[0] = 1.0;
                      })};
    const std::vector<double> initial = {0.0, 0.0, 0.0};
    Options options;
    options.robust_kernel = sparse_ba::RobustKernel::None;
    const auto result = sparse_ba::optimize(problem, initial, options);
    check(result.status == StatusCode::Success, "linear blocks status");
    check(std::abs(result.parameters[0] - 5.0 / 3.0) < 1e-12,
          "linear blocks x0");
    check(std::abs(result.parameters[1] - 7.0 / 3.0) < 1e-12,
          "linear blocks x1");
    check(std::abs(result.parameters[2] + 7.0) < 1e-12, "linear blocks x2");
    check(result.objective < 1e-24, "linear blocks objective");
    check(result.gradient_inf_norm < 1e-12, "linear blocks gradient");
}

void test_perfect_initial() {
    Problem problem;
    problem.parameter_block_sizes = {2};
    problem.residual_blocks = {ResidualBlock(
        2, {0}, [](std::span<const double> x, std::span<double> residual,
                   std::span<double> jacobian) {
            residual[0] = x[0] - 2.0;
            residual[1] = x[1] + 3.0;
            jacobian[0] = 1.0;
            jacobian[1] = 0.0;
            jacobian[2] = 0.0;
            jacobian[3] = 1.0;
        })};
    const auto result = sparse_ba::optimize(problem, std::vector<double>{2.0, -3.0});
    check(result.status == StatusCode::Success, "perfect initial status");
    check(result.iterations == 0, "perfect initial does no iterations");
    check(result.objective == 0.0, "perfect initial objective");
    check(result.gradient_inf_norm == 0.0, "perfect initial gradient");
}

void test_rank_deficiency() {
    Problem problem;
    problem.parameter_block_sizes = {2};
    problem.residual_blocks = {
        ResidualBlock(1, {0},
                      [](std::span<const double> x, std::span<double> residual,
                         std::span<double> jacobian) {
                          residual[0] = x[0] + x[1] - 2.0;
                          jacobian[0] = 1.0;
                          jacobian[1] = 1.0;
                      })};
    Options options;
    options.max_iterations = 100;
    options.robust_kernel = sparse_ba::RobustKernel::None;
    const auto result =
        sparse_ba::optimize(problem, std::vector<double>{0.0, 0.0}, options);
    check(result.status == StatusCode::Success, "rank deficient status");
    check(std::abs(result.parameters[0] + result.parameters[1] - 2.0) < 1e-10,
          "rank deficient sum");
    check(result.gradient_inf_norm < 1e-10, "rank deficient gradient");
}

void test_unused_and_locally_rank_deficient_blocks() {
    Problem problem;
    problem.parameter_block_sizes = {2, 1};
    problem.residual_blocks = {ResidualBlock(
        2, {0}, [](std::span<const double> x, std::span<double> residual,
                   std::span<double> jacobian) {
            residual[0] = x[0] - 1.0;
            residual[1] = 0.25 * x[0] - 0.25;
            jacobian[0] = 1.0;
            jacobian[1] = 0.0;
            jacobian[2] = 0.25;
            jacobian[3] = 0.0;
        })};
    Options options;
    options.robust_kernel = sparse_ba::RobustKernel::None;
    const auto result =
        sparse_ba::optimize(problem, std::vector<double>{0.0, 4.0, 9.0}, options);
    check(result.status == StatusCode::Success, "unused block status");
    check(std::abs(result.parameters[0] - 1.0) < 1e-12, "unused block x0");
    check(result.parameters[1] == 4.0, "unreferenced variable remains fixed");
    check(result.parameters[2] == 9.0, "unused parameter block remains fixed");
}

void test_scaling() {
    Problem problem;
    problem.parameter_block_sizes = {1, 1};
    problem.residual_blocks = {
        ResidualBlock(1, {0},
                      [](std::span<const double> x, std::span<double> residual,
                         std::span<double> jacobian) {
                          residual[0] = 1e-6 * x[0] - 1.0;
                          jacobian[0] = 1e-6;
                      }),
        ResidualBlock(1, {1},
                      [](std::span<const double> x, std::span<double> residual,
                         std::span<double> jacobian) {
                          residual[0] = 1e6 * x[1] - 1.0;
                          jacobian[0] = 1e6;
                      })};
    Options options;
    options.robust_kernel = sparse_ba::RobustKernel::None;
    const auto result =
        sparse_ba::optimize(problem, std::vector<double>{0.0, 0.0}, options);
    check(result.status == StatusCode::Success, "scaling status");
    check(std::abs(result.parameters[0] - 1e6) < 1e-4, "scaling x0");
    check(std::abs(result.parameters[1] - 1e-6) < 1e-16, "scaling x1");
    check(result.objective < 1e-20, "scaling objective");
}

void test_huber_outlier() {
    Problem problem;
    problem.parameter_block_sizes = {1};
    problem.residual_blocks = {
        ResidualBlock(1, {0},
                      [](std::span<const double> x, std::span<double> residual,
                         std::span<double> jacobian) {
                          residual[0] = x[0] - 5.0;
                          jacobian[0] = 1.0;
                      }),
        ResidualBlock(1, {0},
                      [](std::span<const double> x, std::span<double> residual,
                         std::span<double> jacobian) {
                          residual[0] = x[0] - 500.0;
                          jacobian[0] = 1.0;
                      })};
    Options options;
    options.robust_kernel = sparse_ba::RobustKernel::Huber;
    options.robust_threshold = 2.0;
    const auto result =
        sparse_ba::optimize(problem, std::vector<double>{0.0}, options);
    check(result.status == StatusCode::Success, "huber status");
    check(result.parameters[0] > 6.5 && result.parameters[0] < 500.5,
          "huber downweights outlier");
    check(result.gradient_inf_norm < 1e-10, "huber gradient");
}

void test_tukey_all_outliers() {
    Problem problem;
    problem.parameter_block_sizes = {1};
    problem.residual_blocks = {ResidualBlock(
        1, {0}, [](std::span<const double> x, std::span<double> residual,
                   std::span<double> jacobian) {
            residual[0] = x[0] - 1e8;
            jacobian[0] = 1.0;
        })};
    Options options;
    options.robust_kernel = sparse_ba::RobustKernel::Tukey;
    options.robust_threshold = 2.0;
    const auto result =
        sparse_ba::optimize(problem, std::vector<double>{0.0}, options);
    check(result.status == StatusCode::Success, "Tukey outlier status");
    check(result.gradient_inf_norm == 0.0, "Tukey outlier gradient");
    check(result.parameters[0] == 0.0, "Tukey outlier leaves initial");
}

void test_invalid_and_nonfinite() {
    Problem invalid;
    invalid.parameter_block_sizes = {0};
    invalid.residual_blocks = {ResidualBlock(
        1, {0}, [](std::span<const double>, std::span<double> residual,
                   std::span<double>) { residual[0] = 0.0; })};
    auto result = sparse_ba::optimize(invalid, std::vector<double>{0.0});
    check(result.status == StatusCode::InvalidArgument, "invalid dimension status");

    Problem bad_callback;
    bad_callback.parameter_block_sizes = {1};
    bad_callback.residual_blocks = {ResidualBlock(
        1, {0}, [](std::span<const double>, std::span<double> residual,
                   std::span<double> jacobian) {
            residual[0] = std::numeric_limits<double>::quiet_NaN();
            jacobian[0] = 1.0;
        })};
    result = sparse_ba::optimize(bad_callback, std::vector<double>{0.0});
    check(result.status == StatusCode::NonFiniteEvaluation,
          "non-finite callback status");

    result = sparse_ba::optimize(bad_callback, std::vector<double>{});
    check(result.status == StatusCode::InvalidArgument, "wrong initial size status");
}

void test_iterative_fallback() {
    Problem problem;
    problem.parameter_block_sizes = {3};
    problem.residual_blocks = {
        ResidualBlock(3, {0},
                      [](std::span<const double> x, std::span<double> residual,
                         std::span<double> jacobian) {
                          residual[0] = 2.0 * x[0] + x[1] - 1.0;
                          residual[1] = x[0] + 3.0 * x[1] + x[2] - 2.0;
                          residual[2] = x[1] + 4.0 * x[2] - 3.0;
                          jacobian[0] = 2.0;
                          jacobian[1] = 1.0;
                          jacobian[2] = 0.0;
                          jacobian[3] = 1.0;
                          jacobian[4] = 3.0;
                          jacobian[5] = 1.0;
                          jacobian[6] = 0.0;
                          jacobian[7] = 1.0;
                          jacobian[8] = 4.0;
                      })};
    Options options;
    options.max_solver_memory_bytes = 0;
    options.allow_iterative_fallback = true;
    options.pcg_relative_tolerance = 1e-14;
    const auto result =
        sparse_ba::optimize(problem, std::vector<double>{0.0, 0.0, 0.0}, options);
    check(result.status == StatusCode::Success, "PCG fallback status");
    check(result.objective < 1e-18, "PCG fallback objective");
}

void test_random_sparse_linear_system() {
    std::mt19937_64 random(7);
    std::normal_distribution<double> normal(0.0, 1.0);
    constexpr int parameter_count = 60;
    std::vector<double> truth(parameter_count);
    for (double& value : truth) {
        value = normal(random);
    }

    struct LinearBlock {
        std::vector<int> variables;
        std::vector<double> jacobian;
        std::vector<double> target;
    };
    std::vector<LinearBlock> linear_blocks;
    std::uniform_int_distribution<int> variable_distribution(0, parameter_count - 1);
    for (int observation = 0; observation < 180; ++observation) {
        LinearBlock block;
        while (block.variables.size() < 3) {
            const int candidate = variable_distribution(random);
            if (std::find(block.variables.begin(), block.variables.end(), candidate) ==
                block.variables.end()) {
                block.variables.push_back(candidate);
            }
        }
        block.jacobian.resize(6);
        for (double& value : block.jacobian) {
            value = normal(random);
        }
        block.target.assign(2, 0.0);
        for (int row = 0; row < 2; ++row) {
            for (int column = 0; column < 3; ++column) {
                block.target[static_cast<std::size_t>(row)] +=
                    block.jacobian[static_cast<std::size_t>(row * 3 + column)] *
                    truth[static_cast<std::size_t>(block.variables[static_cast<std::size_t>(
                        column)])];
            }
        }
        linear_blocks.push_back(std::move(block));
    }

    Problem problem;
    problem.parameter_block_sizes.assign(parameter_count, 1);
    for (const LinearBlock& block : linear_blocks) {
        problem.residual_blocks.emplace_back(
            2, block.variables,
            [block](std::span<const double> x, std::span<double> residual,
                    std::span<double> jacobian) {
                for (int row = 0; row < 2; ++row) {
                    double sum = 0.0;
                    for (int column = 0; column < 3; ++column) {
                        const double value =
                            block.jacobian[static_cast<std::size_t>(row * 3 + column)];
                        sum += value *
                               x[static_cast<std::size_t>(
                                   block.variables[static_cast<std::size_t>(column)])];
                        jacobian[static_cast<std::size_t>(row * 3 + column)] = value;
                    }
                    residual[static_cast<std::size_t>(row)] =
                        sum - block.target[static_cast<std::size_t>(row)];
                }
            });
    }
    Options options;
    options.robust_kernel = sparse_ba::RobustKernel::None;
    const auto result = sparse_ba::optimize(
        problem, std::vector<double>(parameter_count, 0.0), options);
    check(result.status == StatusCode::Success, "random sparse status");
    check(result.objective < 1e-16, "random sparse objective");
    check(result.gradient_inf_norm < 1e-9, "random sparse gradient");
}

void test_random_mixed_block_system() {
    std::mt19937_64 random(19);
    std::normal_distribution<double> normal(0.0, 1.0);
    constexpr int block_count = 24;
    std::vector<int> block_sizes(block_count);
    std::vector<int> block_offsets(block_count);
    int parameter_count = 0;
    for (int block = 0; block < block_count; ++block) {
        block_sizes[static_cast<std::size_t>(block)] = 1 + block % 5;
        block_offsets[static_cast<std::size_t>(block)] = parameter_count;
        parameter_count += block_sizes[static_cast<std::size_t>(block)];
    }
    std::vector<double> truth(static_cast<std::size_t>(parameter_count));
    for (double& value : truth) {
        value = normal(random);
    }

    struct LinearBlock {
        int first = 0;
        int second = 0;
        int columns = 0;
        std::vector<int> global_columns;
        std::vector<double> jacobian;
        std::vector<double> target;
    };
    std::vector<LinearBlock> linear_blocks;
    std::uniform_int_distribution<int> block_distribution(0, block_count - 1);
    for (int observation = 0; observation < 140; ++observation) {
        int first = block_distribution(random);
        int second = block_distribution(random);
        while (second == first) {
            second = block_distribution(random);
        }
        if (first > second) {
            std::swap(first, second);
        }
        LinearBlock block;
        block.first = first;
        block.second = second;
        block.columns = block_sizes[static_cast<std::size_t>(first)] +
                        block_sizes[static_cast<std::size_t>(second)];
        block.global_columns.resize(static_cast<std::size_t>(block.columns));
        for (int column = 0; column < block.columns; ++column) {
            block.global_columns[static_cast<std::size_t>(column)] =
                column < block_sizes[static_cast<std::size_t>(first)]
                    ? block_offsets[static_cast<std::size_t>(first)] + column
                    : block_offsets[static_cast<std::size_t>(second)] + column -
                          block_sizes[static_cast<std::size_t>(first)];
        }
        block.jacobian.resize(
            static_cast<std::size_t>(2 * block.columns));
        for (double& value : block.jacobian) {
            value = normal(random);
        }
        block.target.assign(2, 0.0);
        for (int row = 0; row < 2; ++row) {
            for (int column = 0; column < block.columns; ++column) {
                const int global_column =
                    block.global_columns[static_cast<std::size_t>(column)];
                block.target[static_cast<std::size_t>(row)] +=
                    block.jacobian[static_cast<std::size_t>(
                        row * block.columns + column)] *
                    truth[static_cast<std::size_t>(global_column)];
            }
        }
        linear_blocks.push_back(std::move(block));
    }

    Problem problem;
    problem.parameter_block_sizes = block_sizes;
    for (const LinearBlock& block : linear_blocks) {
        problem.residual_blocks.emplace_back(
            2, std::vector<int>{block.first, block.second},
            [block](std::span<const double> x, std::span<double> residual,
                    std::span<double> jacobian) {
                for (int row = 0; row < 2; ++row) {
                    double sum = 0.0;
                    for (int column = 0; column < block.columns; ++column) {
                        const double value = block.jacobian[static_cast<std::size_t>(
                            row * block.columns + column)];
                        sum += value *
                               x[static_cast<std::size_t>(
                                   block.global_columns[static_cast<std::size_t>(
                                       column)])];
                        jacobian[static_cast<std::size_t>(
                            row * block.columns + column)] = value;
                    }
                    residual[static_cast<std::size_t>(row)] =
                        sum - block.target[static_cast<std::size_t>(row)];
                }
            });
    }
    Options options;
    options.robust_kernel = sparse_ba::RobustKernel::None;
    const auto result = sparse_ba::optimize(
        problem, std::vector<double>(parameter_count, 0.0), options);
    check(result.status == StatusCode::Success, "mixed block status");
    check(result.objective < 1e-16, "mixed block objective");
    check(result.gradient_inf_norm < 1e-9, "mixed block gradient");
}

void test_ill_conditioned_chain() {
    constexpr int parameter_count = 800;
    constexpr int observation_count = 3200;
    std::mt19937_64 random(123);
    std::normal_distribution<double> normal(0.0, 1.0);
    std::vector<double> truth(parameter_count);
    for (double& value : truth) {
        value = normal(random);
    }
    struct ChainBlock {
        int first = 0;
        int second = 0;
        double first_weight = 0.0;
        double second_weight = 0.0;
        double target = 0.0;
    };
    std::vector<ChainBlock> chain;
    chain.reserve(observation_count);
    for (int observation = 0; observation < observation_count; ++observation) {
        ChainBlock block;
        block.first = observation % parameter_count;
        block.second = (block.first + 1) % parameter_count;
        const double exponent =
            -3.0 + 6.0 * static_cast<double>((observation * 37) % 1000) / 999.0;
        const double scale = std::pow(10.0, exponent);
        block.first_weight = scale * (1.0 + 0.1 * normal(random));
        block.second_weight = scale * normal(random);
        block.target =
            block.first_weight * truth[static_cast<std::size_t>(block.first)] +
            block.second_weight * truth[static_cast<std::size_t>(block.second)];
        chain.push_back(block);
    }
    Problem problem;
    problem.parameter_block_sizes.assign(parameter_count, 1);
    for (const ChainBlock& block : chain) {
        problem.residual_blocks.emplace_back(
            1, std::vector<int>{block.first, block.second},
            [block](std::span<const double> x, std::span<double> residual,
                    std::span<double> jacobian) {
                residual[0] =
                    block.first_weight *
                        x[static_cast<std::size_t>(block.first)] +
                    block.second_weight *
                        x[static_cast<std::size_t>(block.second)] -
                    block.target;
                jacobian[0] = block.first_weight;
                jacobian[1] = block.second_weight;
            });
    }
    Options options;
    options.robust_kernel = sparse_ba::RobustKernel::None;
    const auto result = sparse_ba::optimize(
        problem, std::vector<double>(parameter_count, 0.0), options);
    double parameter_error = 0.0;
    for (int i = 0; i < parameter_count; ++i) {
        parameter_error =
            std::max(parameter_error,
                     std::abs(result.parameters[static_cast<std::size_t>(i)] -
                              truth[static_cast<std::size_t>(i)]));
    }
    check(result.status == StatusCode::Success, "ill-conditioned status");
    check(parameter_error < 1e-3, "ill-conditioned parameters");
    Options pcg_options = options;
    pcg_options.max_solver_memory_bytes = 0;
    pcg_options.pcg_relative_tolerance = 1e-11;
    const auto pcg_result = sparse_ba::optimize(
        problem, std::vector<double>(parameter_count, 0.0), pcg_options);
    check(pcg_result.status == StatusCode::Success,
          "ill-conditioned PCG status");
    check(pcg_result.objective < 1e-3, "ill-conditioned PCG objective");
}

}  // namespace

int main() {
    test_linear_blocks();
    test_perfect_initial();
    test_rank_deficiency();
    test_unused_and_locally_rank_deficient_blocks();
    test_scaling();
    test_huber_outlier();
    test_tukey_all_outliers();
    test_invalid_and_nonfinite();
    test_iterative_fallback();
    test_random_sparse_linear_system();
    test_random_mixed_block_system();
    test_ill_conditioned_chain();
    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "all tests passed\n";
    return EXIT_SUCCESS;
}

