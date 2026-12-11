#include "sparse_ba/sparse_ba.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <new>
#include <queue>
#include <unordered_map>
#include <unordered_set>

namespace sparse_ba {
namespace {

struct LossEvaluation {
    double cost = 0.0;
    double weight = 0.0;
};

double squared_norm(const double* values, int count) {
    long double sum = 0.0L;
    for (int i = 0; i < count; ++i) {
        const long double value = static_cast<long double>(values[i]);
        sum += value * value;
    }
    return static_cast<double>(sum);
}

bool is_finite(double value) {
    return std::isfinite(value);
}

LossEvaluation evaluate_loss(double squared_residual, double threshold,
                             RobustKernel kernel) {
    if (kernel == RobustKernel::None || squared_residual <= 0.0) {
        return {0.5 * squared_residual, 1.0};
    }

    const double threshold_squared = threshold * threshold;
    switch (kernel) {
        case RobustKernel::None:
            return {0.5 * squared_residual, 1.0};
        case RobustKernel::Huber: {
            if (squared_residual <= threshold_squared) {
                return {0.5 * squared_residual, 1.0};
            }
            const double norm = std::sqrt(squared_residual);
            return {threshold * norm - 0.5 * threshold_squared,
                    threshold / norm};
        }
        case RobustKernel::Cauchy: {
            const double ratio = squared_residual / threshold_squared;
            return {0.5 * threshold_squared * std::log1p(ratio),
                    1.0 / (1.0 + ratio)};
        }
        case RobustKernel::Tukey: {
            if (squared_residual >= threshold_squared) {
                return {threshold_squared / 6.0, 0.0};
            }
            const double q = 1.0 - squared_residual / threshold_squared;
            return {threshold_squared * (1.0 - q * q * q) / 6.0, q * q};
        }
        case RobustKernel::PseudoHuber: {
            const double ratio = squared_residual / threshold_squared;
            const double root = std::sqrt(1.0 + ratio);
            return {threshold_squared * (root - 1.0), 1.0 / root};
        }
    }
    return {0.5 * squared_residual, 1.0};
}

struct Edge {
    int a = -1;
    int b = -1;
    int size_a = 0;
    int size_b = 0;
    std::size_t coefficient_offset = 0;
};

struct BlockView {
    int residual_dimension = 0;
    int local_dimension = 0;
    int block_count = 0;
    std::vector<int> block_ids;
    std::vector<int> local_offsets;
    std::vector<int> column_block_position;
    std::vector<int> column_in_block;
    std::vector<int> pair_edge;
    int residual_scratch_offset = 0;
    int jacobian_scratch_offset = 0;
};

struct Model {
    const Problem* problem = nullptr;
    std::vector<int> block_sizes;
    std::vector<int> block_offsets;
    std::vector<BlockView> blocks;
    std::vector<Edge> edges;
    std::vector<int> diagonal_edges;
    std::size_t coefficient_count = 0;
    int parameter_count = 0;
    int residual_scratch_size = 0;
    int jacobian_scratch_size = 0;
    bool valid = false;
    std::string error;
};

std::uint64_t edge_key(int a, int b) {
    if (a > b) {
        std::swap(a, b);
    }
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(a)) << 32) |
           static_cast<std::uint32_t>(b);
}

bool build_model(const Problem& problem, const Options& options, Model& model) {
    model = Model{};
    model.problem = &problem;

    if (problem.parameter_block_sizes.empty()) {
        model.error = "parameter_block_sizes must not be empty";
        return false;
    }
    if (problem.residual_blocks.empty()) {
        model.error = "residual_blocks must not be empty";
        return false;
    }

    const int block_count = static_cast<int>(problem.parameter_block_sizes.size());
    model.block_sizes.reserve(problem.parameter_block_sizes.size());
    model.block_offsets.resize(problem.parameter_block_sizes.size());

    std::int64_t running_size = 0;
    for (int i = 0; i < block_count; ++i) {
        const int size = problem.parameter_block_sizes[static_cast<std::size_t>(i)];
        if (size <= 0) {
            model.error = "every parameter block size must be positive";
            return false;
        }
        if (running_size > std::numeric_limits<int>::max() - size) {
            model.error = "parameter count overflows int";
            return false;
        }
        model.block_offsets[static_cast<std::size_t>(i)] = static_cast<int>(running_size);
        model.block_sizes.push_back(size);
        running_size += size;
    }
    model.parameter_count = static_cast<int>(running_size);

    if (!std::isfinite(options.robust_threshold) || options.robust_threshold <= 0.0) {
        if (options.robust_kernel != RobustKernel::None) {
            model.error = "robust_threshold must be finite and positive";
            return false;
        }
    }
    if (!std::isfinite(options.initial_damping) || options.initial_damping <= 0.0 ||
        !std::isfinite(options.min_damping) || options.min_damping <= 0.0 ||
        !std::isfinite(options.max_damping) || options.max_damping < options.min_damping ||
        !std::isfinite(options.damping_increase) || options.damping_increase <= 1.0 ||
        !std::isfinite(options.damping_decrease) || options.damping_decrease <= 0.0 ||
        options.damping_decrease >= 1.0) {
        model.error = "invalid damping options";
        return false;
    }
    const double tolerances[] = {
        options.gradient_tolerance, options.relative_gradient_tolerance,
        options.parameter_tolerance, options.objective_tolerance,
        options.pcg_relative_tolerance};
    for (double tolerance : tolerances) {
        if (!std::isfinite(tolerance) || tolerance < 0.0) {
            model.error = "tolerances must be finite and non-negative";
            return false;
        }
    }
    if (options.max_iterations < 0 || options.max_pcg_iterations <= 0) {
        model.error = "invalid iteration limit";
        return false;
    }

    std::unordered_map<std::uint64_t, int> edge_index;
    edge_index.reserve(problem.residual_blocks.size() * 3);
    model.blocks.reserve(problem.residual_blocks.size());

    for (int block = 0; block < block_count; ++block) {
        const std::uint64_t key = edge_key(block, block);
        auto [it, inserted] =
            edge_index.emplace(key, static_cast<int>(model.edges.size()));
        if (!inserted) {
            continue;
        }
        Edge edge;
        edge.a = block;
        edge.b = block;
        edge.size_a = model.block_sizes[static_cast<std::size_t>(block)];
        edge.size_b = edge.size_a;
        const std::size_t coefficient_count =
            static_cast<std::size_t>(edge.size_a) *
            static_cast<std::size_t>(edge.size_b);
        edge.coefficient_offset = model.coefficient_count;
        model.coefficient_count += coefficient_count;
        model.edges.push_back(edge);
        it->second = static_cast<int>(model.edges.size() - 1);
    }

    for (std::size_t block_index = 0; block_index < problem.residual_blocks.size();
         ++block_index) {
        const ResidualBlock& input = problem.residual_blocks[block_index];
        if (input.residual_dimension <= 0) {
            model.error = "every residual dimension must be positive";
            return false;
        }
        if (input.parameter_blocks.empty()) {
            model.error = "every residual block must reference parameters";
            return false;
        }
        if (!input.evaluate && (!input.residual || !input.jacobian)) {
            model.error = "every residual block needs either a combined or two callbacks";
            return false;
        }

        BlockView view;
        view.residual_dimension = input.residual_dimension;
        view.block_count = static_cast<int>(input.parameter_blocks.size());
        view.block_ids.reserve(input.parameter_blocks.size());
        view.local_offsets.resize(input.parameter_blocks.size());

        std::vector<int> seen;
        seen.reserve(input.parameter_blocks.size());
        std::int64_t local_size = 0;
        for (int position = 0; position < view.block_count; ++position) {
            const int block_id = input.parameter_blocks[static_cast<std::size_t>(position)];
            if (block_id < 0 || block_id >= block_count) {
                model.error = "parameter block index out of range";
                return false;
            }
            if (std::find(seen.begin(), seen.end(), block_id) != seen.end()) {
                model.error = "a residual block may not list the same parameter block twice";
                return false;
            }
            seen.push_back(block_id);
            if (local_size >
                std::numeric_limits<int>::max() - model.block_sizes[static_cast<std::size_t>(
                                                          block_id)]) {
                model.error = "local Jacobian dimension overflows int";
                return false;
            }
            view.local_offsets[static_cast<std::size_t>(position)] =
                static_cast<int>(local_size);
            local_size += model.block_sizes[static_cast<std::size_t>(block_id)];
            view.block_ids.push_back(block_id);
        }
        view.local_dimension = static_cast<int>(local_size);
        if (view.local_dimension <= 0 ||
            view.residual_dimension >
                std::numeric_limits<int>::max() / view.local_dimension) {
            model.error = "Jacobian block size overflows int";
            return false;
        }
        if (model.residual_scratch_size >
            std::numeric_limits<int>::max() - view.residual_dimension) {
            model.error = "scratch size overflows int";
            return false;
        }
        if (model.jacobian_scratch_size >
            std::numeric_limits<int>::max() -
                view.residual_dimension * view.local_dimension) {
            model.error = "scratch size overflows int";
            return false;
        }
        view.residual_scratch_offset = model.residual_scratch_size;
        view.jacobian_scratch_offset = model.jacobian_scratch_size;
        model.residual_scratch_size += view.residual_dimension;
        model.jacobian_scratch_size += view.residual_dimension * view.local_dimension;

        view.column_block_position.resize(static_cast<std::size_t>(view.local_dimension));
        view.column_in_block.resize(static_cast<std::size_t>(view.local_dimension));
        for (int position = 0; position < view.block_count; ++position) {
            const int block_id = view.block_ids[static_cast<std::size_t>(position)];
            const int size = model.block_sizes[static_cast<std::size_t>(block_id)];
            for (int column = 0; column < size; ++column) {
                const int local_column =
                    view.local_offsets[static_cast<std::size_t>(position)] + column;
                view.column_block_position[static_cast<std::size_t>(local_column)] =
                    position;
                view.column_in_block[static_cast<std::size_t>(local_column)] = column;
            }
        }

        view.pair_edge.assign(static_cast<std::size_t>(view.block_count * view.block_count),
                              -1);
        for (int p = 0; p < view.block_count; ++p) {
            for (int q = p; q < view.block_count; ++q) {
                const int block_a = view.block_ids[static_cast<std::size_t>(p)];
                const int block_b = view.block_ids[static_cast<std::size_t>(q)];
                const int a = std::min(block_a, block_b);
                const int b = std::max(block_a, block_b);
                const std::uint64_t key = edge_key(a, b);
                auto [it, inserted] =
                    edge_index.emplace(key, static_cast<int>(model.edges.size()));
                if (inserted) {
                    Edge edge;
                    edge.a = a;
                    edge.b = b;
                    edge.size_a = model.block_sizes[static_cast<std::size_t>(a)];
                    edge.size_b = model.block_sizes[static_cast<std::size_t>(b)];
                    const std::size_t coefficient_count =
                        static_cast<std::size_t>(edge.size_a) *
                        static_cast<std::size_t>(edge.size_b);
                    if (model.coefficient_count >
                        std::numeric_limits<std::size_t>::max() - coefficient_count) {
                        model.error = "sparse coefficient count overflows size_t";
                        return false;
                    }
                    edge.coefficient_offset = model.coefficient_count;
                    model.coefficient_count += coefficient_count;
                    model.edges.push_back(edge);
                }
                const int edge = it->second;
                view.pair_edge[static_cast<std::size_t>(p * view.block_count + q)] = edge;
                view.pair_edge[static_cast<std::size_t>(q * view.block_count + p)] = edge;
            }
        }
        model.blocks.push_back(std::move(view));
    }

    model.diagonal_edges.assign(static_cast<std::size_t>(block_count), -1);
    for (int edge = 0; edge < static_cast<int>(model.edges.size()); ++edge) {
        const Edge& item = model.edges[static_cast<std::size_t>(edge)];
        if (item.a == item.b) {
            model.diagonal_edges[static_cast<std::size_t>(item.a)] = edge;
        }
    }
    for (std::size_t block = 0; block < model.diagonal_edges.size(); ++block) {
        if (model.diagonal_edges[block] < 0) {
            model.error = "internal error: missing diagonal block";
            return false;
        }
    }

    model.valid = true;
    return true;
}

struct Evaluation {
    double objective = 0.0;
    std::vector<double> gradient;
    std::vector<double> hessian;
    bool ok = false;
    std::string error;
};

class Evaluator {
public:
    Evaluator(const Model& model, const Options& options)
        : model_(model),
          options_(options),
          residual_scratch_(static_cast<std::size_t>(model.residual_scratch_size)),
          jacobian_scratch_(static_cast<std::size_t>(model.jacobian_scratch_size)) {}

    Evaluation evaluate(std::span<const double> parameters) const {
        Evaluation result;
        result.gradient.assign(static_cast<std::size_t>(model_.parameter_count), 0.0);
        result.hessian.assign(model_.coefficient_count, 0.0);

        std::vector<long double> gradient(static_cast<std::size_t>(model_.parameter_count),
                                          0.0L);
        long double objective = 0.0L;

        for (const BlockView& block : model_.blocks) {
            double* residuals =
                residual_scratch_.data() + block.residual_scratch_offset;
            double* jacobian =
                jacobian_scratch_.data() + block.jacobian_scratch_offset;
            const int residual_size = block.residual_dimension;
            const int local_size = block.local_dimension;
            std::fill(jacobian,
                      jacobian + static_cast<std::size_t>(residual_size) *
                                     static_cast<std::size_t>(local_size),
                      0.0);

            bool callback_ok = false;
            if (block_from_model_is_combined(block)) {
                callback_ok = active_block(block).evaluate(
                    parameters, {residuals, static_cast<std::size_t>(residual_size)},
                    {jacobian, static_cast<std::size_t>(residual_size * local_size)});
            } else {
                const ResidualBlock& input = active_block(block);
                callback_ok =
                    input.residual(parameters,
                                   {residuals, static_cast<std::size_t>(residual_size)});
                if (callback_ok) {
                    callback_ok = input.jacobian(
                        parameters,
                        {jacobian, static_cast<std::size_t>(residual_size * local_size)});
                }
            }
            if (!callback_ok) {
                result.error = "residual or Jacobian callback returned false";
                return result;
            }

            for (int i = 0; i < residual_size; ++i) {
                if (!is_finite(residuals[i])) {
                    result.error = "residual callback produced a non-finite value";
                    return result;
                }
            }
            const std::size_t jacobian_size =
                static_cast<std::size_t>(residual_size) *
                static_cast<std::size_t>(local_size);
            for (std::size_t i = 0; i < jacobian_size; ++i) {
                if (!is_finite(jacobian[i])) {
                    result.error = "Jacobian callback produced a non-finite value";
                    return result;
                }
            }

            const double squared_residual = squared_norm(residuals, residual_size);
            if (!is_finite(squared_residual)) {
                result.error = "residual norm is not finite";
                return result;
            }
            const LossEvaluation loss =
                evaluate_loss(squared_residual, options_.robust_threshold,
                              options_.robust_kernel);
            if (!is_finite(loss.cost) || !is_finite(loss.weight)) {
                result.error = "robust loss is not finite";
                return result;
            }
            objective += static_cast<long double>(loss.cost);
            if (loss.weight == 0.0) {
                continue;
            }

            const double weight = loss.weight;
            for (int row = 0; row < residual_size; ++row) {
                const double weighted_residual = weight * residuals[row];
                const double* row_jacobian =
                    jacobian + static_cast<std::size_t>(row) *
                                   static_cast<std::size_t>(local_size);
                for (int column = 0; column < local_size; ++column) {
                    const int position =
                        block.column_block_position[static_cast<std::size_t>(column)];
                    const int block_id =
                        block.block_ids[static_cast<std::size_t>(position)];
                    const int global_column =
                        model_.block_offsets[static_cast<std::size_t>(block_id)] +
                        block.column_in_block[static_cast<std::size_t>(column)];
                    gradient[static_cast<std::size_t>(global_column)] +=
                        static_cast<long double>(weighted_residual) *
                        static_cast<long double>(row_jacobian[column]);
                }
            }

            for (int column_a = 0; column_a < local_size; ++column_a) {
                const int position_a =
                    block.column_block_position[static_cast<std::size_t>(column_a)];
                const int block_a = block.block_ids[static_cast<std::size_t>(position_a)];
                const int a_in_block =
                    block.column_in_block[static_cast<std::size_t>(column_a)];
                const int edge_a = block.pair_edge[static_cast<std::size_t>(
                    position_a * block.block_count + position_a)];
                const Edge& self_edge = model_.edges[static_cast<std::size_t>(edge_a)];
                const std::size_t self_offset = self_edge.coefficient_offset;

                for (int column_b = column_a; column_b < local_size; ++column_b) {
                    const int position_b =
                        block.column_block_position[static_cast<std::size_t>(column_b)];
                    const int block_b =
                        block.block_ids[static_cast<std::size_t>(position_b)];
                    const int b_in_block =
                        block.column_in_block[static_cast<std::size_t>(column_b)];
                    const int edge =
                        block.pair_edge[static_cast<std::size_t>(
                            position_a * block.block_count + position_b)];
                    const Edge& item = model_.edges[static_cast<std::size_t>(edge)];

                    std::size_t coefficient_index = 0;
                    if (block_a == block_b) {
                        coefficient_index =
                            self_offset +
                            static_cast<std::size_t>(a_in_block) *
                                static_cast<std::size_t>(self_edge.size_b) +
                            static_cast<std::size_t>(b_in_block);
                    } else if (block_a < block_b) {
                        coefficient_index =
                            item.coefficient_offset +
                            static_cast<std::size_t>(a_in_block) *
                                static_cast<std::size_t>(item.size_b) +
                            static_cast<std::size_t>(b_in_block);
                    } else {
                        coefficient_index =
                            item.coefficient_offset +
                            static_cast<std::size_t>(b_in_block) *
                                static_cast<std::size_t>(item.size_b) +
                            static_cast<std::size_t>(a_in_block);
                    }

                    double coefficient = 0.0;
                    for (int row = 0; row < residual_size; ++row) {
                        const double* row_jacobian =
                            jacobian + static_cast<std::size_t>(row) *
                                           static_cast<std::size_t>(local_size);
                        coefficient +=
                            weight * row_jacobian[column_a] * row_jacobian[column_b];
                    }
                    result.hessian[coefficient_index] += coefficient;
                    if (block_a == block_b && a_in_block != b_in_block) {
                        const std::size_t mirror_index =
                            self_offset +
                            static_cast<std::size_t>(b_in_block) *
                                static_cast<std::size_t>(self_edge.size_b) +
                            static_cast<std::size_t>(a_in_block);
                        result.hessian[mirror_index] += coefficient;
                    }
                }
            }
        }

        result.objective = static_cast<double>(objective);
        for (int i = 0; i < model_.parameter_count; ++i) {
            result.gradient[static_cast<std::size_t>(i)] =
                static_cast<double>(gradient[static_cast<std::size_t>(i)]);
            if (!std::isfinite(result.gradient[static_cast<std::size_t>(i)])) {
                result.error = "gradient is not finite";
                return result;
            }
        }
        for (double coefficient : result.hessian) {
            if (!std::isfinite(coefficient)) {
                result.error = "sparse Hessian coefficient is not finite";
                return result;
            }
        }
        if (!std::isfinite(result.objective)) {
            result.error = "objective is not finite";
            return result;
        }
        result.ok = true;
        return result;
    }

private:
    const ResidualBlock& active_block(const BlockView& block) const {
        const std::size_t index =
            static_cast<std::size_t>(&block - model_.blocks.data());
        return model_.problem->residual_blocks[index];
    }

    bool block_from_model_is_combined(const BlockView& block) const {
        return static_cast<bool>(active_block(block).evaluate);
    }

    const Model& model_;
    const Options& options_;
    mutable std::vector<double> residual_scratch_;
    mutable std::vector<double> jacobian_scratch_;
};

struct Ordering {
    std::vector<int> order;
    std::vector<int> position;
    std::vector<std::vector<int>> pattern;
    std::size_t factor_coefficient_count = 0;
    bool too_large = false;
};

int weighted_degree(const std::unordered_set<int>& neighbors,
                    const std::vector<int>& block_sizes) {
    std::int64_t degree = 0;
    for (int neighbor : neighbors) {
        degree += block_sizes[static_cast<std::size_t>(neighbor)];
    }
    return static_cast<int>(
        std::min<std::int64_t>(degree, std::numeric_limits<int>::max()));
}

bool compute_ordering(const Model& model, std::size_t memory_limit, Ordering& ordering) {
    const int block_count = static_cast<int>(model.block_sizes.size());
    std::vector<std::unordered_set<int>> adjacency(static_cast<std::size_t>(block_count));
    for (const Edge& edge : model.edges) {
        if (edge.a == edge.b) {
            continue;
        }
        adjacency[static_cast<std::size_t>(edge.a)].insert(edge.b);
        adjacency[static_cast<std::size_t>(edge.b)].insert(edge.a);
    }

    struct QueueItem {
        int degree = 0;
        int block = 0;
        bool operator>(const QueueItem& other) const {
            return degree > other.degree ||
                   (degree == other.degree && block > other.block);
        }
    };
    std::priority_queue<QueueItem, std::vector<QueueItem>, std::greater<>> queue;
    for (int block = 0; block < block_count; ++block) {
        queue.push({weighted_degree(adjacency[static_cast<std::size_t>(block)],
                                    model.block_sizes),
                    block});
    }

    std::vector<unsigned char> eliminated(static_cast<std::size_t>(block_count), 0);
    ordering.order.reserve(static_cast<std::size_t>(block_count));
    ordering.pattern.assign(static_cast<std::size_t>(block_count), {});
    ordering.position.assign(static_cast<std::size_t>(block_count), -1);

    std::vector<int> neighbors;
    std::size_t symbolic_entries = 0;
    std::size_t factor_coefficients = 0;
    std::size_t fill_work = 0;
    const std::size_t symbol_limit =
        std::max<std::size_t>(1, memory_limit / 256);
    const std::size_t coefficient_limit =
        std::max<std::size_t>(1, (memory_limit * 3 / 4) / sizeof(double));
    const std::size_t fill_work_limit =
        std::max<std::size_t>(1, memory_limit / 256);
    while (ordering.order.size() < static_cast<std::size_t>(block_count)) {
        if (queue.empty()) {
            return false;
        }
        const QueueItem item = queue.top();
        queue.pop();
        const int block = item.block;
        if (eliminated[static_cast<std::size_t>(block)] != 0) {
            continue;
        }
        const int current_degree =
            weighted_degree(adjacency[static_cast<std::size_t>(block)],
                            model.block_sizes);
        if (item.degree != current_degree) {
            queue.push({current_degree, block});
            continue;
        }

        neighbors.clear();
        neighbors.insert(neighbors.end(),
                         adjacency[static_cast<std::size_t>(block)].begin(),
                         adjacency[static_cast<std::size_t>(block)].end());
        std::sort(neighbors.begin(), neighbors.end());
        ordering.position[static_cast<std::size_t>(block)] =
            static_cast<int>(ordering.order.size());
        ordering.order.push_back(block);
        ordering.pattern[static_cast<std::size_t>(ordering.order.size() - 1)] =
            neighbors;
        symbolic_entries += neighbors.size();
        fill_work += neighbors.size() * neighbors.size();
        const int size_v = model.block_sizes[static_cast<std::size_t>(block)];
        for (int neighbor : neighbors) {
            const std::size_t addition =
                static_cast<std::size_t>(size_v) *
                static_cast<std::size_t>(
                    model.block_sizes[static_cast<std::size_t>(neighbor)]);
            if (factor_coefficients >
                std::numeric_limits<std::size_t>::max() - addition) {
                ordering.too_large = true;
                break;
            }
            factor_coefficients += addition;
        }
        if (fill_work > fill_work_limit || symbolic_entries > symbol_limit ||
            factor_coefficients > coefficient_limit) {
            ordering.too_large = true;
        }
        if (ordering.too_large) {
            ordering.order.clear();
            ordering.position.clear();
            ordering.pattern.clear();
            return true;
        }
        eliminated[static_cast<std::size_t>(block)] = 1;

        for (int neighbor : neighbors) {
            adjacency[static_cast<std::size_t>(neighbor)].erase(block);
        }
        for (std::size_t p = 0; p < neighbors.size(); ++p) {
            auto& row = adjacency[static_cast<std::size_t>(neighbors[p])];
            for (std::size_t q = p + 1; q < neighbors.size(); ++q) {
                const int u = neighbors[p];
                const int v = neighbors[q];
                if (row.insert(v).second) {
                    adjacency[static_cast<std::size_t>(v)].insert(u);
                }
            }
        }
        for (int neighbor : neighbors) {
            queue.push({weighted_degree(adjacency[static_cast<std::size_t>(neighbor)],
                                        model.block_sizes),
                        neighbor});
        }
        adjacency[static_cast<std::size_t>(block)].clear();
    }

    // The running estimate above is over all neighbors, including ones that
    // will be oriented below the diagonal.  It is an upper bound on the final
    // factor storage, which is what the memory guard needs.
    ordering.factor_coefficient_count = factor_coefficients;
    return true;
}

struct AEntry {
    int row = -1;
    int edge = -1;
    bool transpose = false;
};

struct LRowEntry {
    int column = -1;
    int value_index = -1;
};

struct DiagInverse {
    std::vector<double> lower;
};

class DirectBlockFactor {
public:
    DirectBlockFactor(const Model& model, const Ordering& ordering)
        : model_(model), ordering_(ordering) {}

    bool prepare() {
        const int block_count = static_cast<int>(model_.block_sizes.size());
        pattern_.resize(static_cast<std::size_t>(block_count));
        column_start_.assign(static_cast<std::size_t>(block_count + 1), 0);
        value_start_.assign(static_cast<std::size_t>(block_count + 1), 0);
        diagonal_value_start_.assign(static_cast<std::size_t>(block_count + 1), 0);

        std::size_t value_count = 0;
        std::size_t diagonal_count = 0;
        for (int position = 0; position < block_count; ++position) {
            const int block = ordering_.order[static_cast<std::size_t>(position)];
            const int size_k = model_.block_sizes[static_cast<std::size_t>(block)];
            diagonal_count += static_cast<std::size_t>(size_k) * size_k;
            diagonal_value_start_[static_cast<std::size_t>(position + 1)] =
                diagonal_count;

            std::vector<int> values;
            values.reserve(ordering_.pattern[static_cast<std::size_t>(position)].size());
            for (int neighbor :
                 ordering_.pattern[static_cast<std::size_t>(position)]) {
                const int neighbor_position =
                    ordering_.position[static_cast<std::size_t>(neighbor)];
                if (neighbor_position > position) {
                    values.push_back(neighbor);
                }
            }
            std::sort(values.begin(), values.end(), [&](int lhs, int rhs) {
                return ordering_.position[static_cast<std::size_t>(lhs)] <
                       ordering_.position[static_cast<std::size_t>(rhs)];
            });
            pattern_[static_cast<std::size_t>(position)] = std::move(values);

            const int pattern_size =
                static_cast<int>(pattern_[static_cast<std::size_t>(position)].size());
            column_start_[static_cast<std::size_t>(position + 1)] =
                column_start_[static_cast<std::size_t>(position)] +
                static_cast<std::size_t>(pattern_size);

            for (int neighbor : pattern_[static_cast<std::size_t>(position)]) {
                const int size_i =
                    model_.block_sizes[static_cast<std::size_t>(neighbor)];
                value_count += static_cast<std::size_t>(size_i) * size_k;
            }
            value_start_[static_cast<std::size_t>(position + 1)] = value_count;
        }

        factor_values_.assign(value_count, 0.0);
        diagonal_lower_.assign(diagonal_count, 0.0);
        row_entries_.assign(static_cast<std::size_t>(block_count), {});
        for (int position = 0; position < block_count; ++position) {
            const auto& pattern = pattern_[static_cast<std::size_t>(position)];
            std::size_t column_offset = 0;
            for (int q = 0; q < static_cast<int>(pattern.size()); ++q) {
                const int row = pattern[static_cast<std::size_t>(q)];
                const int row_position =
                    ordering_.position[static_cast<std::size_t>(row)];
                if (row_position <= position) {
                    continue;
                }
                row_entries_[static_cast<std::size_t>(row_position)].push_back(
                    {position,
                     static_cast<int>(value_start_[static_cast<std::size_t>(position)] +
                                      column_offset)});
                column_offset +=
                    static_cast<std::size_t>(
                        model_.block_sizes[static_cast<std::size_t>(row)]) *
                    static_cast<std::size_t>(
                        model_.block_sizes[static_cast<std::size_t>(
                            ordering_.order[static_cast<std::size_t>(position)])]);
            }
        }

        diagonal_edges_.assign(static_cast<std::size_t>(block_count), -1);
        a_columns_.assign(static_cast<std::size_t>(block_count), {});
        for (int edge_index = 0; edge_index < static_cast<int>(model_.edges.size());
             ++edge_index) {
            const Edge& edge = model_.edges[static_cast<std::size_t>(edge_index)];
            const int position_a =
                ordering_.position[static_cast<std::size_t>(edge.a)];
            const int position_b =
                ordering_.position[static_cast<std::size_t>(edge.b)];
            if (position_a == position_b) {
                diagonal_edges_[static_cast<std::size_t>(position_a)] = edge_index;
                continue;
            }
            const int row = std::max(position_a, position_b);
            const int column = std::min(position_a, position_b);
            a_columns_[static_cast<std::size_t>(column)].push_back(
                {row, edge_index, position_a < position_b});
        }
        for (auto& column : a_columns_) {
            std::sort(column.begin(), column.end(),
                      [](const AEntry& lhs, const AEntry& rhs) {
                          return lhs.row < rhs.row;
                      });
        }

        max_column_storage_ = 0;
        max_diagonal_block_ = 0;
        int max_block_size = 0;
        for (int position = 0; position < block_count; ++position) {
            std::size_t storage = 0;
            const int block = ordering_.order[static_cast<std::size_t>(position)];
            const int size_k = model_.block_sizes[static_cast<std::size_t>(block)];
            max_block_size = std::max(max_block_size, size_k);
            max_diagonal_block_ =
                std::max(max_diagonal_block_, size_k * size_k);
            for (int neighbor : pattern_[static_cast<std::size_t>(position)]) {
                storage += static_cast<std::size_t>(size_k) *
                           static_cast<std::size_t>(
                               model_.block_sizes[static_cast<std::size_t>(neighbor)]);
            }
            max_column_storage_ = std::max(max_column_storage_, storage);
        }
        column_workspace_.assign(max_column_storage_, 0.0);
        diagonal_workspace_.assign(static_cast<std::size_t>(max_diagonal_block_), 0.0);
        row_workspace_.assign(static_cast<std::size_t>(max_block_size), 0.0);
        row_index_.assign(static_cast<std::size_t>(block_count), -1);
        column_offsets_.resize(
            static_cast<std::size_t>(pattern_.empty() ? 1 : block_count + 1), 0);
        return true;
    }

    std::size_t memory_bytes() const {
        return factor_values_.capacity() * sizeof(double) +
               diagonal_lower_.capacity() * sizeof(double) +
               column_start_.capacity() * sizeof(std::size_t) +
               value_start_.capacity() * sizeof(std::size_t) +
               diagonal_value_start_.capacity() * sizeof(std::size_t) +
               row_index_.capacity() * sizeof(int);
    }

    bool factor(double lambda, const std::vector<double>& hessian,
                const std::vector<double>& inverse_scale) {
        const int block_count = static_cast<int>(model_.block_sizes.size());
        for (int position = 0; position < block_count; ++position) {
            const int block = ordering_.order[static_cast<std::size_t>(position)];
            const int size_k = model_.block_sizes[static_cast<std::size_t>(block)];
            const auto& pattern = pattern_[static_cast<std::size_t>(position)];

            for (int q = 0; q < static_cast<int>(pattern.size()); ++q) {
                const int row_position =
                    ordering_.position[static_cast<std::size_t>(
                        pattern[static_cast<std::size_t>(q)])];
                row_index_[static_cast<std::size_t>(row_position)] = q;
            }
            std::size_t workspace_offset = 0;
            for (int row_block : pattern) {
                const int row_size =
                    model_.block_sizes[static_cast<std::size_t>(row_block)];
                const std::size_t block_storage =
                    static_cast<std::size_t>(row_size) *
                    static_cast<std::size_t>(size_k);
                std::fill(column_workspace_.begin() +
                              static_cast<std::ptrdiff_t>(workspace_offset),
                          column_workspace_.begin() +
                              static_cast<std::ptrdiff_t>(workspace_offset +
                                                          block_storage),
                          0.0);
                workspace_offset += block_storage;
            }
            std::fill(diagonal_workspace_.begin(),
                      diagonal_workspace_.begin() + size_k * size_k, 0.0);

            const int diagonal_edge =
                diagonal_edges_[static_cast<std::size_t>(position)];
            if (diagonal_edge < 0) {
                return false;
            }
            const Edge& diagonal = model_.edges[static_cast<std::size_t>(diagonal_edge)];
            const int global_block = ordering_.order[static_cast<std::size_t>(position)];
            const int global_offset =
                model_.block_offsets[static_cast<std::size_t>(global_block)];
            copy_scaled_block(hessian, diagonal, false, inverse_scale,
                              inverse_scale, size_k, size_k,
                              diagonal_workspace_.data(), global_offset,
                              global_offset);
            for (int i = 0; i < size_k; ++i) {
                diagonal_workspace_[static_cast<std::size_t>(i * size_k + i)] += lambda;
            }

            for (const AEntry& entry :
                 a_columns_[static_cast<std::size_t>(position)]) {
                const int q = row_index_[static_cast<std::size_t>(entry.row)];
                if (q < 0) {
                    continue;
                }
                const int row_block =
                    ordering_.order[static_cast<std::size_t>(entry.row)];
                const int row_size =
                    model_.block_sizes[static_cast<std::size_t>(row_block)];
                const int row_global_offset =
                    model_.block_offsets[static_cast<std::size_t>(row_block)];
                std::size_t offset = 0;
                for (int j = 0; j < q; ++j) {
                    const int other =
                        pattern[static_cast<std::size_t>(j)];
                    offset +=
                        static_cast<std::size_t>(size_k) *
                        static_cast<std::size_t>(
                            model_.block_sizes[static_cast<std::size_t>(other)]);
                }
                double* destination = column_workspace_.data() + offset;
                std::fill(destination, destination + row_size * size_k, 0.0);
                copy_scaled_block(hessian,
                                  model_.edges[static_cast<std::size_t>(entry.edge)],
                                  entry.transpose, inverse_scale, inverse_scale,
                                  row_size, size_k, destination,
                                  row_global_offset, global_offset);
            }

            for (const LRowEntry& row_entry :
                 row_entries_[static_cast<std::size_t>(position)]) {
                const int previous_position = row_entry.column;
                const double* l_kj = factor_values_.data() + row_entry.value_index;
                const auto& previous_pattern =
                    pattern_[static_cast<std::size_t>(previous_position)];
                const int previous_block =
                    ordering_.order[static_cast<std::size_t>(previous_position)];
                const int size_j =
                    model_.block_sizes[static_cast<std::size_t>(previous_block)];
                std::size_t l_ij_offset = 0;
                for (int q = 0; q < static_cast<int>(previous_pattern.size()); ++q) {
                    const int row_block = previous_pattern[static_cast<std::size_t>(q)];
                    const int row_position =
                        ordering_.position[static_cast<std::size_t>(row_block)];
                    if (row_position < position) {
                        l_ij_offset +=
                            static_cast<std::size_t>(
                                model_.block_sizes[static_cast<std::size_t>(row_block)]) *
                            static_cast<std::size_t>(size_j);
                        continue;
                    }
                    const int size_i =
                        model_.block_sizes[static_cast<std::size_t>(row_block)];
                    const double* l_ij =
                        factor_values_.data() +
                        value_start_[static_cast<std::size_t>(previous_position)] +
                        l_ij_offset;
                    l_ij_offset +=
                        static_cast<std::size_t>(size_i) *
                        static_cast<std::size_t>(size_j);
                    if (row_position == position) {
                        block_subtract_transpose_product(l_kj, l_kj, size_k, size_j,
                                                         size_k,
                                                         diagonal_workspace_.data());
                    } else {
                        const int row_slot =
                            row_index_[static_cast<std::size_t>(row_position)];
                        if (row_slot < 0) {
                            continue;
                        }
                        std::size_t offset = 0;
                        for (int j = 0; j < row_slot; ++j) {
                            const int other = pattern[static_cast<std::size_t>(j)];
                            offset +=
                                static_cast<std::size_t>(size_k) *
                                static_cast<std::size_t>(
                                    model_.block_sizes[static_cast<std::size_t>(other)]);
                        }
                        block_subtract_product(l_ij, l_kj, size_i, size_j, size_k,
                                               column_workspace_.data() + offset);
                    }
                }
            }

            double* diagonal_lower =
                diagonal_lower_.data() +
                diagonal_value_start_[static_cast<std::size_t>(position)];
            if (!block_cholesky(diagonal_workspace_.data(), diagonal_lower, size_k)) {
                clear_row_index(pattern);
                return false;
            }

            double* factor_column =
                factor_values_.data() + value_start_[static_cast<std::size_t>(position)];
            for (int q = 0; q < static_cast<int>(pattern.size()); ++q) {
                const int row_block = pattern[static_cast<std::size_t>(q)];
                const int row_size =
                    model_.block_sizes[static_cast<std::size_t>(row_block)];
                std::size_t offset = 0;
                for (int j = 0; j < q; ++j) {
                    const int other = pattern[static_cast<std::size_t>(j)];
                    offset +=
                        static_cast<std::size_t>(size_k) *
                        static_cast<std::size_t>(
                            model_.block_sizes[static_cast<std::size_t>(other)]);
                }
                double* destination = factor_column + offset;
                const double* source = column_workspace_.data() + offset;
                for (int row = 0; row < row_size; ++row) {
                    const double* source_row =
                        source + static_cast<std::size_t>(row) * size_k;
                    std::copy(source_row, source_row + size_k, row_workspace_.begin());
                    cholesky_solve_lower(diagonal_lower, size_k,
                                         row_workspace_.data(),
                                         row_workspace_.data());
                    std::copy(row_workspace_.begin(),
                              row_workspace_.begin() + size_k,
                              destination + static_cast<std::size_t>(row) * size_k);
                }
            }
            std::fill(column_workspace_.begin(),
                      column_workspace_.begin() + column_storage_for(position), 0.0);
            clear_row_index(pattern);
        }
        return true;
    }

    void solve(const std::vector<double>& rhs, std::vector<double>& solution) const {
        const int block_count = static_cast<int>(model_.block_sizes.size());
        solution = rhs;
        std::vector<double> temporary;
        for (int position = 0; position < block_count; ++position) {
            const int block = ordering_.order[static_cast<std::size_t>(position)];
            const int size_k = model_.block_sizes[static_cast<std::size_t>(block)];
            const int global_offset =
                model_.block_offsets[static_cast<std::size_t>(block)];
            temporary.assign(solution.begin() + global_offset,
                             solution.begin() + global_offset + size_k);
            for (const LRowEntry& row_entry :
                 row_entries_[static_cast<std::size_t>(position)]) {
                const int previous_block =
                    ordering_.order[static_cast<std::size_t>(row_entry.column)];
                const int previous_offset =
                    model_.block_offsets[static_cast<std::size_t>(previous_block)];
                const int size_j =
                    model_.block_sizes[static_cast<std::size_t>(previous_block)];
                const double* l_kj =
                    factor_values_.data() + row_entry.value_index;
                for (int row = 0; row < size_k; ++row) {
                    double sum = 0.0;
                    const double* lrow =
                        l_kj + static_cast<std::size_t>(row) * size_j;
                    for (int column = 0; column < size_j; ++column) {
                        sum += lrow[column] *
                               solution[static_cast<std::size_t>(previous_offset + column)];
                    }
                    temporary[static_cast<std::size_t>(row)] -= sum;
                }
            }
            const double* diagonal_lower =
                diagonal_lower_.data() +
                diagonal_value_start_[static_cast<std::size_t>(position)];
            cholesky_solve_lower(diagonal_lower, size_k, temporary.data(),
                                 temporary.data());
            std::copy(temporary.begin(), temporary.end(),
                      solution.begin() + global_offset);
        }

        for (int position = block_count - 1; position >= 0; --position) {
            const int block = ordering_.order[static_cast<std::size_t>(position)];
            const int size_k = model_.block_sizes[static_cast<std::size_t>(block)];
            const int global_offset =
                model_.block_offsets[static_cast<std::size_t>(block)];
            temporary.assign(solution.begin() + global_offset,
                             solution.begin() + global_offset + size_k);
            const auto& pattern = pattern_[static_cast<std::size_t>(position)];
            for (int q = 0; q < static_cast<int>(pattern.size()); ++q) {
                const int row_block = pattern[static_cast<std::size_t>(q)];
                const int row_offset =
                    model_.block_offsets[static_cast<std::size_t>(row_block)];
                const int row_size =
                    model_.block_sizes[static_cast<std::size_t>(row_block)];
                std::size_t offset = 0;
                for (int j = 0; j < q; ++j) {
                    const int other = pattern[static_cast<std::size_t>(j)];
                    offset +=
                        static_cast<std::size_t>(size_k) *
                        static_cast<std::size_t>(
                            model_.block_sizes[static_cast<std::size_t>(other)]);
                }
                const double* l_ik =
                    factor_values_.data() +
                    value_start_[static_cast<std::size_t>(position)] + offset;
                for (int row = 0; row < row_size; ++row) {
                    const double value =
                        solution[static_cast<std::size_t>(row_offset + row)];
                    const double* lrow =
                        l_ik + static_cast<std::size_t>(row) * size_k;
                    for (int column = 0; column < size_k; ++column) {
                        temporary[static_cast<std::size_t>(column)] -=
                            lrow[column] * value;
                    }
                }
            }
            const double* diagonal_lower =
                diagonal_lower_.data() +
                diagonal_value_start_[static_cast<std::size_t>(position)];
            cholesky_solve_lower_transpose(diagonal_lower, size_k, temporary.data(),
                                           temporary.data());
            std::copy(temporary.begin(), temporary.end(),
                      solution.begin() + global_offset);
        }
    }

private:
    std::size_t column_storage_for(int position) const {
        std::size_t storage = 0;
        const int block = ordering_.order[static_cast<std::size_t>(position)];
        const int size_k = model_.block_sizes[static_cast<std::size_t>(block)];
        for (int neighbor : pattern_[static_cast<std::size_t>(position)]) {
            storage += static_cast<std::size_t>(size_k) *
                       static_cast<std::size_t>(
                           model_.block_sizes[static_cast<std::size_t>(neighbor)]);
        }
        return storage;
    }

    void clear_row_index(const std::vector<int>& pattern) {
        for (int block : pattern) {
            const int position =
                ordering_.position[static_cast<std::size_t>(block)];
            row_index_[static_cast<std::size_t>(position)] = -1;
        }
    }

    void copy_scaled_block(const std::vector<double>& hessian, const Edge& edge,
                           bool transpose, const std::vector<double>& inverse_scale,
                           const std::vector<double>&, int destination_rows,
                           int destination_columns, double* destination,
                           int row_global_offset, int column_global_offset) const {
        const double* source =
            hessian.data() + edge.coefficient_offset;
        for (int row = 0; row < destination_rows; ++row) {
            const double left_scale =
                inverse_scale[static_cast<std::size_t>(row_global_offset + row)];
            double* destination_row =
                destination + static_cast<std::size_t>(row) * destination_columns;
            for (int column = 0; column < destination_columns; ++column) {
                const double right_scale =
                    inverse_scale[static_cast<std::size_t>(column_global_offset +
                                                           column)];
                double value = 0.0;
                if (!transpose) {
                    value =
                        source[static_cast<std::size_t>(row) * edge.size_b + column];
                } else {
                    value =
                        source[static_cast<std::size_t>(column) * edge.size_b + row];
                }
                destination_row[column] = value * left_scale * right_scale;
            }
        }
    }

    static bool block_cholesky(const double* matrix, double* lower, int size) {
        std::fill(lower, lower + static_cast<std::size_t>(size) * size, 0.0);
        for (int row = 0; row < size; ++row) {
            for (int column = 0; column <= row; ++column) {
                double sum = matrix[static_cast<std::size_t>(row) * size + column];
                for (int inner = 0; inner < column; ++inner) {
                    sum -= lower[static_cast<std::size_t>(row) * size + inner] *
                           lower[static_cast<std::size_t>(column) * size + inner];
                }
                if (row == column) {
                    if (!(sum > 0.0) || !std::isfinite(sum)) {
                        return false;
                    }
                    lower[static_cast<std::size_t>(row) * size + column] =
                        std::sqrt(sum);
                } else {
                    const double diagonal =
                        lower[static_cast<std::size_t>(column) * size + column];
                    if (diagonal == 0.0) {
                        return false;
                    }
                    lower[static_cast<std::size_t>(row) * size + column] =
                        sum / diagonal;
                }
            }
        }
        return true;
    }

    static void cholesky_solve_lower(const double* lower, int size, const double* rhs,
                                     double* result) {
        for (int row = 0; row < size; ++row) {
            double sum = rhs[row];
            for (int column = 0; column < row; ++column) {
                sum -= lower[static_cast<std::size_t>(row) * size + column] *
                       result[column];
            }
            result[row] = sum / lower[static_cast<std::size_t>(row) * size + row];
        }
    }

    static void cholesky_solve_lower_transpose(const double* lower, int size,
                                               const double* rhs, double* result) {
        for (int row = size - 1; row >= 0; --row) {
            double sum = rhs[row];
            for (int column = row + 1; column < size; ++column) {
                sum -= lower[static_cast<std::size_t>(column) * size + row] *
                       result[column];
            }
            result[row] = sum / lower[static_cast<std::size_t>(row) * size + row];
        }
    }

    static void block_subtract_product(const double* left, const double* right,
                                       int rows, int inner, int columns,
                                       double* destination) {
        for (int row = 0; row < rows; ++row) {
            for (int column = 0; column < columns; ++column) {
                double sum = 0.0;
                for (int p = 0; p < inner; ++p) {
                    sum += left[static_cast<std::size_t>(row) * inner + p] *
                           right[static_cast<std::size_t>(column) * inner + p];
                }
                destination[static_cast<std::size_t>(row) * columns + column] -= sum;
            }
        }
    }

    static void block_subtract_transpose_product(const double* left,
                                                 const double* right, int rows,
                                                 int inner, int columns,
                                                 double* destination) {
        block_subtract_product(left, right, rows, inner, columns, destination);
    }

    const Model& model_;
    const Ordering& ordering_;
    std::vector<std::vector<int>> pattern_;
    std::vector<std::size_t> column_start_;
    std::vector<std::size_t> value_start_;
    std::vector<std::size_t> diagonal_value_start_;
    std::vector<double> factor_values_;
    std::vector<double> diagonal_lower_;
    std::vector<std::vector<LRowEntry>> row_entries_;
    std::vector<int> diagonal_edges_;
    std::vector<std::vector<AEntry>> a_columns_;
    std::vector<double> column_workspace_;
    std::vector<double> diagonal_workspace_;
    std::vector<double> row_workspace_;
    std::vector<int> row_index_;
    std::vector<std::size_t> column_offsets_;
    std::size_t max_column_storage_ = 0;
    int max_diagonal_block_ = 0;
};

void apply_scaled_hessian(const Model& model, const std::vector<double>& hessian,
                          const std::vector<double>& inverse_scale, double lambda,
                          const std::vector<double>& vector,
                          std::vector<double>& output) {
    output.assign(vector.size(), 0.0);
    for (int i = 0; i < model.parameter_count; ++i) {
        output[static_cast<std::size_t>(i)] = lambda * vector[static_cast<std::size_t>(i)];
    }
    for (const Edge& edge : model.edges) {
        const double* matrix =
            hessian.data() + edge.coefficient_offset;
        const int offset_a = model.block_offsets[static_cast<std::size_t>(edge.a)];
        const int offset_b = model.block_offsets[static_cast<std::size_t>(edge.b)];
        if (edge.a == edge.b) {
            for (int row = 0; row < edge.size_a; ++row) {
                const double left =
                    inverse_scale[static_cast<std::size_t>(offset_a + row)];
                double sum = 0.0;
                for (int column = 0; column < edge.size_b; ++column) {
                    sum += matrix[static_cast<std::size_t>(row) * edge.size_b + column] *
                           inverse_scale[static_cast<std::size_t>(offset_b + column)] *
                           vector[static_cast<std::size_t>(offset_b + column)];
                }
                output[static_cast<std::size_t>(offset_a + row)] += left * sum;
            }
        } else {
            for (int row = 0; row < edge.size_a; ++row) {
                const double left_a =
                    inverse_scale[static_cast<std::size_t>(offset_a + row)];
                double sum = 0.0;
                for (int column = 0; column < edge.size_b; ++column) {
                    sum += matrix[static_cast<std::size_t>(row) * edge.size_b + column] *
                           inverse_scale[static_cast<std::size_t>(offset_b + column)] *
                           vector[static_cast<std::size_t>(offset_b + column)];
                }
                output[static_cast<std::size_t>(offset_a + row)] += left_a * sum;
            }
            for (int row = 0; row < edge.size_b; ++row) {
                const double left_b =
                    inverse_scale[static_cast<std::size_t>(offset_b + row)];
                double sum = 0.0;
                for (int column = 0; column < edge.size_a; ++column) {
                    sum += matrix[static_cast<std::size_t>(column) * edge.size_b + row] *
                           inverse_scale[static_cast<std::size_t>(offset_a + column)] *
                           vector[static_cast<std::size_t>(offset_a + column)];
                }
                output[static_cast<std::size_t>(offset_b + row)] += left_b * sum;
            }
        }
    }
}

double dot(const std::vector<double>& a, const std::vector<double>& b) {
    long double sum = 0.0L;
    for (std::size_t i = 0; i < a.size(); ++i) {
        sum += static_cast<long double>(a[i]) * static_cast<long double>(b[i]);
    }
    return static_cast<double>(sum);
}

double norm(const std::vector<double>& values) {
    return std::sqrt(dot(values, values));
}

struct NeighborEntry {
    int block = -1;
    int edge = -1;
};

class SymmetricGaussSeidelPreconditioner {
public:
    std::vector<int> start;
    std::vector<double> lower;
    std::vector<std::vector<NeighborEntry>> lower_neighbors;
    std::vector<std::vector<NeighborEntry>> upper_neighbors;

    bool build(const Model& model, const std::vector<double>& hessian,
               const std::vector<double>& inverse_scale, double lambda) {
        const int block_count = static_cast<int>(model.block_sizes.size());
        start.assign(static_cast<std::size_t>(block_count + 1), 0);
        lower_neighbors.assign(static_cast<std::size_t>(block_count), {});
        upper_neighbors.assign(static_cast<std::size_t>(block_count), {});
        std::size_t count = 0;
        for (int block = 0; block < block_count; ++block) {
            const int size = model.block_sizes[static_cast<std::size_t>(block)];
            count += static_cast<std::size_t>(size) * size;
            start[static_cast<std::size_t>(block + 1)] = count;
        }
        lower.assign(count, 0.0);
        for (int edge_index = 0; edge_index < static_cast<int>(model.edges.size());
             ++edge_index) {
            const Edge& edge = model.edges[static_cast<std::size_t>(edge_index)];
            if (edge.a == edge.b) {
                continue;
            }
            lower_neighbors[static_cast<std::size_t>(edge.b)].push_back(
                {edge.a, edge_index});
            upper_neighbors[static_cast<std::size_t>(edge.a)].push_back(
                {edge.b, edge_index});
        }
        for (int block = 0; block < block_count; ++block) {
            const int size = model.block_sizes[static_cast<std::size_t>(block)];
            const Edge& edge =
                model.edges[static_cast<std::size_t>(model.diagonal_edges[
                    static_cast<std::size_t>(block)])];
            const int global_offset =
                model.block_offsets[static_cast<std::size_t>(block)];
            std::vector<double> dense(static_cast<std::size_t>(size * size), 0.0);
            for (int row = 0; row < size; ++row) {
                for (int column = 0; column < size; ++column) {
                    dense[static_cast<std::size_t>(row) * size + column] =
                        edge_coefficient(hessian, edge, row, column) *
                        inverse_scale[static_cast<std::size_t>(global_offset + row)] *
                        inverse_scale[static_cast<std::size_t>(global_offset + column)];
                }
                dense[static_cast<std::size_t>(row) * size + row] += lambda;
            }
            double* factor = lower.data() + start[static_cast<std::size_t>(block)];
            if (!cholesky(dense.data(), factor, size)) {
                return false;
            }
        }
        hessian_ = &hessian;
        inverse_scale_ = &inverse_scale;
        lambda_ = lambda;
        return true;
    }

    void apply(const Model& model, const std::vector<double>& rhs,
               std::vector<double>& result) const {
        result = rhs;
        const int block_count = static_cast<int>(model.block_sizes.size());
        std::vector<double> temporary(static_cast<std::size_t>(
            *std::max_element(model.block_sizes.begin(), model.block_sizes.end())));

        for (int block = 0; block < block_count; ++block) {
            const int size = model.block_sizes[static_cast<std::size_t>(block)];
            const int offset = model.block_offsets[static_cast<std::size_t>(block)];
            std::copy(result.begin() + offset, result.begin() + offset + size,
                      temporary.begin());
            for (const NeighborEntry& neighbor :
                 lower_neighbors[static_cast<std::size_t>(block)]) {
                const Edge& edge =
                    model.edges[static_cast<std::size_t>(neighbor.edge)];
                const int neighbor_offset =
                    model.block_offsets[static_cast<std::size_t>(neighbor.block)];
                const int neighbor_size =
                    model.block_sizes[static_cast<std::size_t>(neighbor.block)];
                for (int row = 0; row < size; ++row) {
                    double sum = 0.0;
                    for (int column = 0; column < neighbor_size; ++column) {
                        sum +=
                            scaled_coefficient(model, edge, column, row,
                                               neighbor.block, block) *
                            result[static_cast<std::size_t>(neighbor_offset +
                                                            column)];
                    }
                    temporary[static_cast<std::size_t>(row)] -= sum;
                }
            }
            const double* factor = lower.data() + start[static_cast<std::size_t>(block)];
            solve_lower(factor, size, temporary.data(), temporary.data());
            solve_lower_transpose(factor, size, temporary.data(),
                                  temporary.data());
            std::copy(temporary.begin(), temporary.begin() + size,
                      result.begin() + offset);
        }

        for (int block = block_count - 1; block >= 0; --block) {
            const int size = model.block_sizes[static_cast<std::size_t>(block)];
            const int offset = model.block_offsets[static_cast<std::size_t>(block)];
            std::fill(temporary.begin(), temporary.begin() + size, 0.0);
            const Edge& diagonal_edge =
                model.edges[static_cast<std::size_t>(
                    model.diagonal_edges[static_cast<std::size_t>(block)])];
            for (int row = 0; row < size; ++row) {
                double sum = 0.0;
                for (int column = 0; column < size; ++column) {
                    sum += scaled_coefficient(model, diagonal_edge, row, column,
                                              block, block) *
                           result[static_cast<std::size_t>(offset + column)];
                }
                sum += lambda_ * result[static_cast<std::size_t>(offset + row)];
                temporary[static_cast<std::size_t>(row)] = sum;
            }
            // D_i y_i = temporary.  If D_i is represented by an upper/lower
            // factor, recover y_i by one forward and one transpose solve.
            const double* factor = lower.data() + start[static_cast<std::size_t>(block)];
            // temporary currently contains D_i*y_i.  Solve D_i z_i = D_i y_i
            // is just y_i; the transpose pass only sees off-diagonal terms.
            for (const NeighborEntry& neighbor :
                 upper_neighbors[static_cast<std::size_t>(block)]) {
                const Edge& edge =
                    model.edges[static_cast<std::size_t>(neighbor.edge)];
                const int neighbor_offset =
                    model.block_offsets[static_cast<std::size_t>(neighbor.block)];
                const int neighbor_size =
                    model.block_sizes[static_cast<std::size_t>(neighbor.block)];
                for (int row = 0; row < size; ++row) {
                    double sum = 0.0;
                    for (int column = 0; column < neighbor_size; ++column) {
                        sum +=
                            scaled_coefficient(model, edge, row, column, block,
                                               neighbor.block) *
                            result[static_cast<std::size_t>(neighbor_offset +
                                                            column)];
                    }
                    temporary[static_cast<std::size_t>(row)] -= sum;
                }
            }
            solve_lower(factor, size, temporary.data(), temporary.data());
            solve_lower_transpose(factor, size, temporary.data(),
                                  temporary.data());
            std::copy(temporary.begin(), temporary.begin() + size,
                      result.begin() + offset);
        }
    }

private:
    double scaled_coefficient(const Model& model, const Edge& edge, int row,
                              int column, int row_block, int column_block) const {
        const int row_offset =
            model.block_offsets[static_cast<std::size_t>(row_block)];
        const int column_offset =
            model.block_offsets[static_cast<std::size_t>(column_block)];
        return (*hessian_)[edge.coefficient_offset +
                           static_cast<std::size_t>(row) * edge.size_b + column] *
               (*inverse_scale_)[static_cast<std::size_t>(row_offset + row)] *
               (*inverse_scale_)[static_cast<std::size_t>(column_offset + column)];
    }

    const std::vector<double>* hessian_ = nullptr;
    const std::vector<double>* inverse_scale_ = nullptr;
    double lambda_ = 0.0;
    static double edge_coefficient(const std::vector<double>& hessian,
                                   const Edge& edge, int row, int column) {
        return hessian[edge.coefficient_offset +
                       static_cast<std::size_t>(row) * edge.size_b +
                       static_cast<std::size_t>(column)];
    }

    static bool cholesky(const double* matrix, double* lower, int size) {
        std::fill(lower, lower + static_cast<std::size_t>(size) * size, 0.0);
        for (int row = 0; row < size; ++row) {
            for (int column = 0; column <= row; ++column) {
                double sum = matrix[static_cast<std::size_t>(row) * size + column];
                for (int inner = 0; inner < column; ++inner) {
                    sum -= lower[static_cast<std::size_t>(row) * size + inner] *
                           lower[static_cast<std::size_t>(column) * size + inner];
                }
                if (row == column) {
                    if (!(sum > 0.0) || !std::isfinite(sum)) {
                        return false;
                    }
                    lower[static_cast<std::size_t>(row) * size + column] =
                        std::sqrt(sum);
                } else {
                    const double diagonal =
                        lower[static_cast<std::size_t>(column) * size + column];
                    if (diagonal == 0.0) {
                        return false;
                    }
                    lower[static_cast<std::size_t>(row) * size + column] =
                        sum / diagonal;
                }
            }
        }
        return true;
    }

    static void solve_lower(const double* lower, int size, const double* rhs,
                            double* result) {
        for (int row = 0; row < size; ++row) {
            double sum = rhs[row];
            for (int column = 0; column < row; ++column) {
                sum -= lower[static_cast<std::size_t>(row) * size + column] *
                       result[column];
            }
            result[row] = sum / lower[static_cast<std::size_t>(row) * size + row];
        }
    }

    static void solve_lower_transpose(const double* lower, int size, const double* rhs,
                                      double* result) {
        for (int row = size - 1; row >= 0; --row) {
            double sum = rhs[row];
            for (int column = row + 1; column < size; ++column) {
                sum -= lower[static_cast<std::size_t>(column) * size + row] *
                       result[column];
            }
            result[row] = sum / lower[static_cast<std::size_t>(row) * size + row];
        }
    }
};

bool pcg_solve(const Model& model, const std::vector<double>& hessian,
               const std::vector<double>& inverse_scale, double lambda,
               const std::vector<double>& rhs, const Options& options,
               std::vector<double>& solution) {
    solution.assign(rhs.size(), 0.0);
    SymmetricGaussSeidelPreconditioner preconditioner;
    if (!preconditioner.build(model, hessian, inverse_scale, lambda)) {
        return false;
    }

    std::vector<double> residual = rhs;
    std::vector<double> preconditioned;
    preconditioner.apply(model, residual, preconditioned);
    std::vector<double> direction = preconditioned;
    double rz = dot(residual, preconditioned);
    const double rhs_norm = norm(rhs);
    if (rhs_norm == 0.0) {
        return true;
    }
    const double target =
        std::max(options.pcg_relative_tolerance * rhs_norm,
                 std::numeric_limits<double>::epsilon() * rhs_norm);

    std::vector<double> product;
    int breakdowns = 0;
    for (int iteration = 0; iteration < options.max_pcg_iterations; ++iteration) {
        if (iteration > 0 && iteration % 64 == 0) {
            apply_scaled_hessian(model, hessian, inverse_scale, lambda, solution,
                                 product);
            for (std::size_t i = 0; i < residual.size(); ++i) {
                residual[i] = rhs[i] - product[i];
            }
            if (norm(residual) <= target) {
                return true;
            }
            preconditioner.apply(model, residual, preconditioned);
            direction = preconditioned;
            rz = dot(residual, preconditioned);
        }
        apply_scaled_hessian(model, hessian, inverse_scale, lambda, direction,
                             product);
        const double denominator = dot(direction, product);
        if (!(denominator > 0.0) || !std::isfinite(denominator)) {
            ++breakdowns;
            if (breakdowns > 8) {
                return false;
            }
            apply_scaled_hessian(model, hessian, inverse_scale, lambda, solution,
                                 product);
            for (std::size_t i = 0; i < residual.size(); ++i) {
                residual[i] = rhs[i] - product[i];
            }
            if (norm(residual) <= target) {
                return true;
            }
            preconditioner.apply(model, residual, preconditioned);
            direction = preconditioned;
            rz = dot(residual, preconditioned);
            if (!(rz > 0.0) || !std::isfinite(rz)) {
                return false;
            }
            continue;
        }
        const double alpha = rz / denominator;
        for (std::size_t i = 0; i < solution.size(); ++i) {
            solution[i] += alpha * direction[i];
            residual[i] -= alpha * product[i];
        }
        if (norm(residual) <= target) {
            return true;
        }
        preconditioner.apply(model, residual, preconditioned);
        const double next_rz = dot(residual, preconditioned);
        if (!(next_rz > 0.0) || !std::isfinite(next_rz)) {
            ++breakdowns;
            if (breakdowns > 8) {
                return false;
            }
            apply_scaled_hessian(model, hessian, inverse_scale, lambda, solution,
                                 product);
            for (std::size_t i = 0; i < residual.size(); ++i) {
                residual[i] = rhs[i] - product[i];
            }
            if (norm(residual) <= target) {
                return true;
            }
            preconditioner.apply(model, residual, preconditioned);
            direction = preconditioned;
            rz = dot(residual, preconditioned);
            continue;
        }
        const double beta = next_rz / rz;
        for (std::size_t i = 0; i < direction.size(); ++i) {
            direction[i] = preconditioned[i] + beta * direction[i];
        }
        rz = next_rz;
    }
    return false;
}

struct ScaledSystem {
    std::vector<double> inverse_scale;
    std::vector<double> rhs;
    double scaled_gradient_inf = 0.0;
};

ScaledSystem make_scaled_system(const Model& model, const std::vector<double>& gradient,
                                const std::vector<double>& hessian) {
    ScaledSystem system;
    double max_diagonal = 0.0;
    for (int block = 0; block < static_cast<int>(model.block_sizes.size()); ++block) {
        const int size = model.block_sizes[static_cast<std::size_t>(block)];
        const Edge& edge =
            model.edges[static_cast<std::size_t>(model.diagonal_edges[
                static_cast<std::size_t>(block)])];
        for (int i = 0; i < size; ++i) {
            max_diagonal = std::max(
                max_diagonal,
                hessian[edge.coefficient_offset +
                        static_cast<std::size_t>(i) * edge.size_b +
                        static_cast<std::size_t>(i)]);
        }
    }
    const double minimum_scale =
        std::max(1e-150, std::sqrt(std::max(0.0, max_diagonal)) * 1e-12);
    system.inverse_scale.assign(static_cast<std::size_t>(model.parameter_count), 1.0);
    for (int block = 0; block < static_cast<int>(model.block_sizes.size()); ++block) {
        const int offset =
            model.block_offsets[static_cast<std::size_t>(block)];
        const int size = model.block_sizes[static_cast<std::size_t>(block)];
        const Edge& edge =
            model.edges[static_cast<std::size_t>(model.diagonal_edges[
                static_cast<std::size_t>(block)])];
        for (int i = 0; i < size; ++i) {
            const double diagonal =
                hessian[edge.coefficient_offset +
                        static_cast<std::size_t>(i) * edge.size_b +
                        static_cast<std::size_t>(i)];
            double scale = std::sqrt(std::max(0.0, diagonal));
            if (!std::isfinite(scale) || scale < minimum_scale) {
                scale = minimum_scale;
            }
            system.inverse_scale[static_cast<std::size_t>(offset + i)] = 1.0 / scale;
        }
    }
    system.rhs.resize(static_cast<std::size_t>(model.parameter_count));
    for (int i = 0; i < model.parameter_count; ++i) {
        const double scaled =
            gradient[static_cast<std::size_t>(i)] *
            system.inverse_scale[static_cast<std::size_t>(i)];
        system.rhs[static_cast<std::size_t>(i)] = -scaled;
        system.scaled_gradient_inf =
            std::max(system.scaled_gradient_inf, std::abs(scaled));
    }
    return system;
}

std::vector<double> unscale_step(const Model& model, const ScaledSystem& system,
                                 const std::vector<double>& scaled_step) {
    std::vector<double> step(scaled_step.size(), 0.0);
    for (int i = 0; i < model.parameter_count; ++i) {
        step[static_cast<std::size_t>(i)] =
            scaled_step[static_cast<std::size_t>(i)] *
            system.inverse_scale[static_cast<std::size_t>(i)];
    }
    return step;
}

double max_abs(const std::vector<double>& values) {
    double result = 0.0;
    for (double value : values) {
        result = std::max(result, std::abs(value));
    }
    return result;
}

double max_scaled_abs(const Model& model, const std::vector<double>& values,
                      const std::vector<double>& inverse_scale) {
    double result = 0.0;
    for (int i = 0; i < model.parameter_count; ++i) {
        result = std::max(result,
                          std::abs(values[static_cast<std::size_t>(i)] *
                                   inverse_scale[static_cast<std::size_t>(i)]));
    }
    return result;
}

bool all_finite(const std::vector<double>& values) {
    for (double value : values) {
        if (!std::isfinite(value)) {
            return false;
        }
    }
    return true;
}

std::string status_message(StatusCode status) {
    switch (status) {
        case StatusCode::Success:
            return "first-order convergence reached";
        case StatusCode::MaxIterations:
            return "maximum iterations reached";
        case StatusCode::InvalidArgument:
            return "invalid argument";
        case StatusCode::NonFiniteEvaluation:
            return "non-finite or failed evaluation";
        case StatusCode::NumericalFailure:
            return "numerical failure";
        case StatusCode::Stalled:
            return "no further objective decrease";
    }
    return "unknown status";
}

Result make_error(std::span<const double> initial, StatusCode status,
                  const std::string& message) {
    Result result;
    result.parameters.assign(initial.begin(), initial.end());
    result.status = status;
    result.message = message;
    return result;
}

}  // namespace

std::size_t Problem::parameter_count() const noexcept {
    std::size_t count = 0;
    for (int size : parameter_block_sizes) {
        if (size <= 0) {
            return 0;
        }
        count += static_cast<std::size_t>(size);
    }
    return count;
}

Result optimize(const Problem& problem, std::span<const double> initial_parameters,
                const Options& options) {
    try {
    Model model;
    if (!build_model(problem, options, model)) {
        return make_error(initial_parameters, StatusCode::InvalidArgument, model.error);
    }
    if (initial_parameters.size() !=
        static_cast<std::size_t>(model.parameter_count)) {
        return make_error(initial_parameters, StatusCode::InvalidArgument,
                          "initial parameter vector has the wrong size");
    }
    for (double value : initial_parameters) {
        if (!std::isfinite(value)) {
            return make_error(initial_parameters, StatusCode::InvalidArgument,
                              "initial parameter vector contains a non-finite value");
        }
    }
    if (model.coefficient_count >
        std::numeric_limits<std::size_t>::max() / sizeof(double)) {
        return make_error(initial_parameters, StatusCode::InvalidArgument,
                          "sparse coefficient storage overflows");
    }

    Result result;
    result.parameters.assign(initial_parameters.begin(), initial_parameters.end());
    Evaluator evaluator(model, options);
    Evaluation current = evaluator.evaluate(initial_parameters);
    if (!current.ok) {
        result.status = StatusCode::NonFiniteEvaluation;
        result.message = current.error;
        return result;
    }
    result.objective = current.objective;
    result.gradient_inf_norm =
        current.gradient.empty() ? 0.0 : max_abs(current.gradient);

    if (!all_finite(current.gradient) || !std::isfinite(current.objective)) {
        result.status = StatusCode::NonFiniteEvaluation;
        result.message = "objective or gradient is not finite";
        return result;
    }
    if (result.gradient_inf_norm == 0.0) {
        result.status = StatusCode::Success;
        result.message = status_message(result.status);
        result.relative_gradient_norm = 0.0;
        return result;
    }

    ScaledSystem system = make_scaled_system(model, current.gradient, current.hessian);
    const double initial_scaled_gradient = system.scaled_gradient_inf;
    const double gradient_target =
        options.gradient_tolerance +
        options.relative_gradient_tolerance * initial_scaled_gradient;
    if (system.scaled_gradient_inf <= gradient_target) {
        result.status = StatusCode::Success;
        result.message = status_message(result.status);
        result.relative_gradient_norm = system.scaled_gradient_inf;
        return result;
    }

    Ordering ordering;
    if (!compute_ordering(model, options.max_solver_memory_bytes, ordering)) {
        result.status = StatusCode::NumericalFailure;
        result.message = "sparse ordering failed";
        return result;
    }

    const std::size_t factor_storage_estimate =
        ordering.too_large
            ? std::numeric_limits<std::size_t>::max()
            : ordering.factor_coefficient_count * sizeof(double) +
                  static_cast<std::size_t>(model.parameter_count * 10) *
                      sizeof(std::size_t);
    if (ordering.too_large && !options.allow_iterative_fallback) {
        result.status = StatusCode::NumericalFailure;
        result.message = "sparse factor would exceed the memory limit";
        return result;
    }
    const bool use_direct =
        !ordering.too_large &&
        (factor_storage_estimate <= options.max_solver_memory_bytes ||
         !options.allow_iterative_fallback);

    DirectBlockFactor direct_factor(model, ordering);
    bool direct_ready = false;
    if (use_direct) {
        direct_ready = direct_factor.prepare();
        if (!direct_ready && !options.allow_iterative_fallback) {
            result.status = StatusCode::NumericalFailure;
            result.message = "could not allocate sparse block factor";
            return result;
        }
    }

    double lambda = options.initial_damping;
    double objective = current.objective;
    double scaled_gradient = system.scaled_gradient_inf;
    int rejected_steps = 0;

    for (int iteration = 1; iteration <= options.max_iterations; ++iteration) {
        result.iterations = iteration;
        std::vector<double> scaled_step(static_cast<std::size_t>(model.parameter_count),
                                        0.0);
        bool solved = false;
        if (direct_ready) {
            for (int attempt = 0; attempt < 8 && !solved; ++attempt) {
                if (direct_factor.factor(lambda, current.hessian,
                                         system.inverse_scale)) {
                    direct_factor.solve(system.rhs, scaled_step);
                    solved = all_finite(scaled_step);
                    if (solved) {
                        std::vector<double> applied;
                        std::vector<double> correction;
                        std::vector<double> linear_residual;
                        for (int refinement = 0; refinement < 2; ++refinement) {
                            apply_scaled_hessian(model, current.hessian,
                                                 system.inverse_scale, lambda,
                                                 scaled_step, applied);
                            linear_residual.resize(system.rhs.size());
                            long double residual_squared = 0.0L;
                            long double rhs_squared = 0.0L;
                            for (std::size_t index = 0;
                                 index < system.rhs.size(); ++index) {
                                linear_residual[index] =
                                    system.rhs[index] - applied[index];
                                residual_squared +=
                                    static_cast<long double>(linear_residual[index]) *
                                    static_cast<long double>(linear_residual[index]);
                                rhs_squared +=
                                    static_cast<long double>(system.rhs[index]) *
                                    static_cast<long double>(system.rhs[index]);
                            }
                            if (residual_squared <=
                                1e-24L * std::max(1.0L, rhs_squared)) {
                                break;
                            }
                            direct_factor.solve(linear_residual, correction);
                            if (!all_finite(correction)) {
                                solved = false;
                                break;
                            }
                            for (std::size_t index = 0;
                                 index < scaled_step.size(); ++index) {
                                scaled_step[index] += correction[index];
                            }
                        }
                    }
                    if (!solved) {
                        direct_ready = false;
                    }
                }
                if (!solved) {
                    lambda = std::min(options.max_damping,
                                      lambda * options.damping_increase);
                }
            }
        }
        if (!solved) {
            if (!options.allow_iterative_fallback) {
                result.status = StatusCode::NumericalFailure;
                result.message = "sparse block factorization failed";
                return result;
            }
            for (int attempt = 0; attempt < 8 && !solved; ++attempt) {
                solved =
                    pcg_solve(model, current.hessian, system.inverse_scale,
                              lambda, system.rhs, options, scaled_step);
                if (!solved) {
                    lambda =
                        std::min(options.max_damping,
                                 lambda * options.damping_increase);
                }
            }
        }
        if (!solved) {
            result.status = StatusCode::NumericalFailure;
            result.message = "linear system solve failed";
            return result;
        }
        const std::vector<double> step = unscale_step(model, system, scaled_step);
        if (!all_finite(step)) {
            result.status = StatusCode::NumericalFailure;
            result.message = "non-finite step";
            return result;
        }

        double step_inf = max_scaled_abs(model, step, system.inverse_scale);
        if (!std::isfinite(step_inf)) {
            result.status = StatusCode::NumericalFailure;
            result.message = "non-finite step norm";
            return result;
        }

        std::vector<double> candidate(result.parameters.size());
        double accepted_objective = objective;
        bool accepted = false;
        double alpha = 1.0;
        Evaluation candidate_evaluation;
        for (int trial = 0; trial < 12; ++trial) {
            for (std::size_t i = 0; i < candidate.size(); ++i) {
                candidate[i] = result.parameters[i] + alpha * step[i];
            }
            candidate_evaluation = evaluator.evaluate(candidate);
            if (!candidate_evaluation.ok) {
                result.status = StatusCode::NonFiniteEvaluation;
                result.message = candidate_evaluation.error;
                return result;
            }
            if (!std::isfinite(candidate_evaluation.objective)) {
                result.status = StatusCode::NonFiniteEvaluation;
                result.message = "trial objective is not finite";
                return result;
            }
            if (candidate_evaluation.objective < objective) {
                accepted = true;
                accepted_objective = candidate_evaluation.objective;
                break;
            }
            alpha *= 0.5;
        }

        if (!accepted) {
            ++rejected_steps;
            if (lambda < options.max_damping) {
                lambda = std::min(options.max_damping, lambda * options.damping_increase);
                if (rejected_steps < 12) {
                    continue;
                }
            }
            result.status =
                scaled_gradient <= gradient_target
                    ? StatusCode::Success
                    : StatusCode::Stalled;
            result.message = status_message(result.status);
            result.relative_gradient_norm = scaled_gradient;
            return result;
        }

        rejected_steps = 0;
        const double objective_decrease = objective - accepted_objective;
        std::vector<double> hessian_step;
        apply_scaled_hessian(model, current.hessian, system.inverse_scale, 0.0,
                             scaled_step, hessian_step);
        const double predicted_decrease =
            dot(system.rhs, scaled_step) -
            0.5 * dot(scaled_step, hessian_step);
        result.parameters = std::move(candidate);
        objective = accepted_objective;
        current = std::move(candidate_evaluation);
        ++result.accepted_steps;
        result.objective = objective;
        result.gradient_inf_norm = max_abs(current.gradient);
        system = make_scaled_system(model, current.gradient, current.hessian);
        scaled_gradient = system.scaled_gradient_inf;
        result.relative_gradient_norm = scaled_gradient;

        if (scaled_gradient <= gradient_target) {
            result.status = StatusCode::Success;
            result.message = status_message(result.status);
            return result;
        }
        double relative_step = 0.0;
        for (std::size_t i = 0; i < result.parameters.size(); ++i) {
            relative_step =
                std::max(relative_step,
                         std::abs(alpha * step[i]) /
                             (1.0 + std::abs(result.parameters[i])));
        }
        if (relative_step <= options.parameter_tolerance) {
            result.status =
                scaled_gradient <= gradient_target
                    ? StatusCode::Success
                    : StatusCode::Stalled;
            result.message = "parameter update became negligible";
            return result;
        }
        if (objective_decrease <=
            options.objective_tolerance * std::max(1.0, std::abs(objective))) {
            result.status =
                scaled_gradient <= gradient_target
                    ? StatusCode::Success
                    : StatusCode::Stalled;
            result.message = status_message(result.status);
            return result;
        }

        const double scaled_prediction = alpha * predicted_decrease;
        const double decrease_ratio =
            scaled_prediction > 0.0
                ? objective_decrease / scaled_prediction
                : 0.0;
        if (decrease_ratio > 0.75) {
            lambda = std::max(
                options.min_damping,
                lambda * std::max(0.1, std::min(options.damping_decrease,
                                                1.0 - (2.0 * decrease_ratio - 1.0) *
                                                          (2.0 * decrease_ratio - 1.0) *
                                                          (2.0 * decrease_ratio - 1.0))));
        } else if (decrease_ratio < 0.25 && lambda < options.max_damping) {
            lambda = std::min(options.max_damping, lambda * options.damping_increase);
        }
        if (options.verbose) {
            // Kept intentionally side-effect free: callers may redirect this
            // through their own logging when embedding the library.
        }
    }

    result.status = StatusCode::MaxIterations;
    result.message = status_message(result.status);
    return result;
    } catch (const std::bad_alloc&) {
        return make_error(initial_parameters, StatusCode::NumericalFailure,
                          "insufficient memory");
    }
}

Result optimize(const Problem& problem, const std::vector<double>& initial_parameters,
                const Options& options) {
    return optimize(problem,
                    std::span<const double>(initial_parameters.data(),
                                            initial_parameters.size()),
                    options);
}

Result optimize(const Problem& problem, std::span<const double> initial_parameters,
                double robust_threshold, const Options& options) {
    Options adjusted = options;
    adjusted.robust_threshold = robust_threshold;
    return optimize(problem, initial_parameters, adjusted);
}

Result optimize(const Problem& problem, const std::vector<double>& initial_parameters,
                double robust_threshold, const Options& options) {
    Options adjusted = options;
    adjusted.robust_threshold = robust_threshold;
    return optimize(problem, initial_parameters, adjusted);
}

}  // namespace sparse_ba

