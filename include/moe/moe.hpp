#ifndef MOE_MOE_HPP
#define MOE_MOE_HPP

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <numeric>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace moe {

using Index = std::int32_t;

inline const char* version() noexcept { return "1.0.0"; }

void library_anchor() noexcept;

enum class RoutingMode {
    Greedy,
    GroupLimitedGreedy,
    greedy = Greedy,
    group_limited_greedy = GroupLimitedGreedy
};

enum class SoftmaxMode {
    BeforeTopK,
    AfterTopK,
    PreTopK = BeforeTopK,
    PostTopK = AfterTopK,
    before_topk = BeforeTopK,
    after_topk = AfterTopK
};

enum class DispatchMode {
    FixedCapacity,
    Dropless,
    fixed_capacity = FixedCapacity,
    dropless = Dropless
};

struct RouterConfig {
    Index num_experts = 0;
    Index top_k = 1;
    Index num_ranks = 1;
    Index experts_per_rank = 1;
    RoutingMode routing_mode = RoutingMode::Greedy;
    SoftmaxMode softmax_mode = SoftmaxMode::AfterTopK;
    DispatchMode dispatch_mode = DispatchMode::Dropless;
    Index max_groups_per_token = 1;
    Index capacity_num_tokens = 0;
    double capacity_factor = 1.0;
    double aux_loss_coeff = 0.0;
};

struct RoutingResult {
    Index num_tokens = 0;
    Index num_experts = 0;
    Index top_k = 0;
    Index num_ranks = 0;
    Index experts_per_rank = 0;
    Index capacity = 0;
    Index group_limit = 0;
    DispatchMode dispatch_mode = DispatchMode::Dropless;
    SoftmaxMode softmax_mode = SoftmaxMode::AfterTopK;

    std::vector<Index> expert_ids;
    std::vector<double> probabilities;
    std::vector<double> weights;
    std::vector<unsigned char> accepted;
    std::vector<Index> selected_group_ids;
    std::vector<Index> selected_counts;
    std::vector<Index> accepted_counts;
    std::vector<Index> num_accepted;
};

struct AffineGradient {
    std::vector<double> weight;
    std::vector<double> bias;
};

class ExpertExecutor {
public:
    virtual ~ExpertExecutor() = default;

    virtual std::size_t hidden_size() const noexcept = 0;

    virtual void forward(Index rank,
                         Index local_expert,
                         std::size_t count,
                         const double* inputs,
                         double* outputs) = 0;

    virtual void backward(Index rank,
                          Index local_expert,
                          std::size_t count,
                          const double* inputs,
                          const double* output_grads,
                          double* input_grads,
                          AffineGradient* parameter_grads) = 0;
};

class AffineExpertBank final : public ExpertExecutor {
public:
    AffineExpertBank(Index num_ranks,
                     Index experts_per_rank,
                     std::size_t hidden_size)
        : num_ranks_(num_ranks),
          experts_per_rank_(experts_per_rank),
          hidden_size_(hidden_size),
          weights_(),
          biases_() {
        if (num_ranks <= 0 || experts_per_rank <= 0 || hidden_size == 0) {
            throw std::invalid_argument("AffineExpertBank dimensions must be positive");
        }
        const std::size_t matrix_size = checked_mul(hidden_size_, hidden_size_, "expert matrix");
        const std::size_t expert_count = checked_mul(static_cast<std::size_t>(num_ranks),
                                                     static_cast<std::size_t>(experts_per_rank_),
                                                     "expert count");
        weights_.resize(expert_count);
        biases_.resize(expert_count);
        for (std::size_t expert = 0; expert < expert_count; ++expert) {
            weights_[expert].assign(matrix_size, 0.0);
            biases_[expert].assign(hidden_size_, 0.0);
        }
    }

    std::size_t hidden_size() const noexcept override { return hidden_size_; }

    Index num_ranks() const noexcept { return num_ranks_; }
    Index experts_per_rank() const noexcept { return experts_per_rank_; }

    std::vector<double>& weight(Index rank, Index local_expert) {
        return weights_[expert_offset(rank, local_expert)];
    }

    const std::vector<double>& weight(Index rank, Index local_expert) const {
        return weights_[expert_offset(rank, local_expert)];
    }

    std::vector<double>& bias(Index rank, Index local_expert) {
        return biases_[bias_offset(rank, local_expert)];
    }

    const std::vector<double>& bias(Index rank, Index local_expert) const {
        return biases_[bias_offset(rank, local_expert)];
    }

    void initialize_random(std::uint32_t seed, double bound = 0.25) {
        if (!(bound > 0.0) || !std::isfinite(bound)) {
            throw std::invalid_argument("random initialization bound must be finite and positive");
        }
        std::mt19937 generator(seed);
        std::uniform_real_distribution<double> distribution(-bound, bound);
        for (std::vector<double>& matrix : weights_) {
            for (double& value : matrix) {
                value = distribution(generator);
            }
        }
        for (std::vector<double>& offset : biases_) {
            for (double& value : offset) {
                value = distribution(generator);
            }
        }
    }

    void forward(Index rank,
                 Index local_expert,
                 std::size_t count,
                 const double* inputs,
                 double* outputs) override {
        validate_expert(rank, local_expert);
        if (count != 0 && (inputs == nullptr || outputs == nullptr)) {
            throw std::invalid_argument("AffineExpertBank::forward received a null buffer");
        }
        const std::vector<double>& matrix = weight(rank, local_expert);
        const std::vector<double>& offset = bias(rank, local_expert);
        for (std::size_t row = 0; row < count; ++row) {
            const double* input_row = inputs + checked_mul(row, hidden_size_, "input row");
            double* output_row = outputs + checked_mul(row, hidden_size_, "output row");
            for (std::size_t out = 0; out < hidden_size_; ++out) {
                double value = offset[out];
                const std::size_t matrix_row = checked_mul(out, hidden_size_, "weight row");
                for (std::size_t in = 0; in < hidden_size_; ++in) {
                    value += matrix[matrix_row + in] * input_row[in];
                }
                output_row[out] = value;
            }
        }
    }

    void backward(Index rank,
                  Index local_expert,
                  std::size_t count,
                  const double* inputs,
                  const double* output_grads,
                  double* input_grads,
                  AffineGradient* parameter_grads) override {
        validate_expert(rank, local_expert);
        if (count != 0 &&
            (inputs == nullptr || output_grads == nullptr || input_grads == nullptr)) {
            throw std::invalid_argument("AffineExpertBank::backward received a null buffer");
        }
        if (parameter_grads != nullptr) {
            prepare_parameter_gradient(*parameter_grads);
        }

        const std::vector<double>& matrix = weight(rank, local_expert);
        for (std::size_t row = 0; row < count; ++row) {
            const double* input_row = inputs + checked_mul(row, hidden_size_, "input row");
            const double* grad_row =
                output_grads + checked_mul(row, hidden_size_, "output-gradient row");
            double* input_grad_row =
                input_grads + checked_mul(row, hidden_size_, "input-gradient row");

            std::fill(input_grad_row, input_grad_row + hidden_size_, 0.0);
            for (std::size_t out = 0; out < hidden_size_; ++out) {
                const double grad = grad_row[out];
                const std::size_t matrix_row = checked_mul(out, hidden_size_, "weight row");
                for (std::size_t in = 0; in < hidden_size_; ++in) {
                    input_grad_row[in] += matrix[matrix_row + in] * grad;
                }
                if (parameter_grads != nullptr) {
                    parameter_grads->bias[out] += grad;
                    for (std::size_t in = 0; in < hidden_size_; ++in) {
                        parameter_grads->weight[matrix_row + in] += grad * input_row[in];
                    }
                }
            }
        }
    }

private:
    static std::size_t checked_mul(std::size_t left,
                                   std::size_t right,
                                   const char* description) {
        if (left != 0 && right > std::numeric_limits<std::size_t>::max() / left) {
            throw std::length_error(std::string(description) + " size overflow");
        }
        return left * right;
    }

    std::size_t expert_offset(Index rank, Index local_expert) const {
        validate_expert(rank, local_expert);
        const std::size_t expert_index =
            static_cast<std::size_t>(rank) *
                static_cast<std::size_t>(experts_per_rank_) +
            static_cast<std::size_t>(local_expert);
        return expert_index;
    }

    std::size_t bias_offset(Index rank, Index local_expert) const {
        validate_expert(rank, local_expert);
        const std::size_t expert_index =
            static_cast<std::size_t>(rank) *
                static_cast<std::size_t>(experts_per_rank_) +
            static_cast<std::size_t>(local_expert);
        return expert_index;
    }

    void validate_expert(Index rank, Index local_expert) const {
        if (rank < 0 || rank >= num_ranks_ || local_expert < 0 ||
            local_expert >= experts_per_rank_) {
            throw std::out_of_range("invalid expert identifier");
        }
    }

    void prepare_parameter_gradient(AffineGradient& gradient) const {
        const std::size_t matrix_size =
            checked_mul(hidden_size_, hidden_size_, "gradient matrix");
        if (gradient.weight.empty()) {
            gradient.weight.assign(matrix_size, 0.0);
        } else if (gradient.weight.size() != matrix_size) {
            throw std::invalid_argument("affine weight-gradient shape mismatch");
        }
        if (gradient.bias.empty()) {
            gradient.bias.assign(hidden_size_, 0.0);
        } else if (gradient.bias.size() != hidden_size_) {
            throw std::invalid_argument("affine bias-gradient shape mismatch");
        }
    }

    Index num_ranks_;
    Index experts_per_rank_;
    std::size_t hidden_size_;
    std::vector<std::vector<double>> weights_;
    std::vector<std::vector<double>> biases_;
};

using AffineExperts = AffineExpertBank;

class CallbackExpertExecutor final : public ExpertExecutor {
public:
    using ForwardCallback = std::function<void(Index,
                                               Index,
                                               std::size_t,
                                               const double*,
                                               double*)>;
    using BackwardCallback = std::function<void(Index,
                                                Index,
                                                std::size_t,
                                                const double*,
                                                const double*,
                                                double*)>;

    CallbackExpertExecutor(std::size_t hidden_size,
                           ForwardCallback forward_callback,
                           BackwardCallback backward_callback = BackwardCallback())
        : hidden_size_(hidden_size),
          forward_callback_(std::move(forward_callback)),
          backward_callback_(std::move(backward_callback)) {
        if (hidden_size_ == 0) {
            throw std::invalid_argument("CallbackExpertExecutor hidden size must be positive");
        }
        if (!forward_callback_) {
            throw std::invalid_argument("CallbackExpertExecutor requires a forward callback");
        }
    }

    std::size_t hidden_size() const noexcept override { return hidden_size_; }

    void forward(Index rank,
                 Index local_expert,
                 std::size_t count,
                 const double* inputs,
                 double* outputs) override {
        forward_callback_(rank, local_expert, count, inputs, outputs);
    }

    void backward(Index rank,
                  Index local_expert,
                  std::size_t count,
                  const double* inputs,
                  const double* output_grads,
                  double* input_grads,
                  AffineGradient* parameter_grads) override {
        if (!backward_callback_) {
            throw std::logic_error("CallbackExpertExecutor has no backward callback");
        }
        backward_callback_(rank, local_expert, count, inputs, output_grads, input_grads);
        if (parameter_grads != nullptr) {
            parameter_grads->weight.clear();
            parameter_grads->bias.clear();
        }
    }

private:
    std::size_t hidden_size_;
    ForwardCallback forward_callback_;
    BackwardCallback backward_callback_;
};

struct AuxLossResult {
    double loss = 0.0;
    std::vector<double> probability_gradients;
    std::vector<double> logit_gradients;
};

inline std::size_t checked_mul(std::size_t left,
                               std::size_t right,
                               const char* description) {
    if (left != 0 && right > std::numeric_limits<std::size_t>::max() / left) {
        throw std::length_error(std::string(description) + " size overflow");
    }
    return left * right;
}

inline std::size_t as_size(Index value) {
    if (value < 0) {
        throw std::invalid_argument("negative dimension");
    }
    return static_cast<std::size_t>(value);
}

inline void validate_config(const RouterConfig& config) {
    if (config.num_experts <= 0) {
        throw std::invalid_argument("num_experts must be positive");
    }
    if (config.top_k < 1 || config.top_k > config.num_experts) {
        throw std::invalid_argument("top_k must be in [1, num_experts]");
    }
    if (config.num_ranks <= 0) {
        throw std::invalid_argument("num_ranks must be positive");
    }
    if (config.experts_per_rank <= 0) {
        throw std::invalid_argument("experts_per_rank must be positive");
    }
    const std::int64_t expert_product =
        static_cast<std::int64_t>(config.num_ranks) *
        static_cast<std::int64_t>(config.experts_per_rank);
    if (expert_product != static_cast<std::int64_t>(config.num_experts)) {
        throw std::invalid_argument(
            "num_experts must equal num_ranks * experts_per_rank");
    }
    if (config.max_groups_per_token < 1 ||
        config.max_groups_per_token > config.num_ranks) {
        throw std::invalid_argument(
            "max_groups_per_token must be in [1, num_ranks]");
    }
    if (config.routing_mode == RoutingMode::GroupLimitedGreedy) {
        const std::int64_t reachable =
            static_cast<std::int64_t>(config.max_groups_per_token) *
            static_cast<std::int64_t>(config.experts_per_rank);
        if (static_cast<std::int64_t>(config.top_k) > reachable) {
            throw std::invalid_argument(
                "top_k exceeds the experts reachable under the group limit");
        }
    }
    if (!std::isfinite(config.capacity_factor) || config.capacity_factor < 0.0) {
        throw std::invalid_argument("capacity_factor must be finite and non-negative");
    }
    if (config.capacity_num_tokens < 0) {
        throw std::invalid_argument("capacity_num_tokens must be non-negative");
    }
    if (!std::isfinite(config.aux_loss_coeff)) {
        throw std::invalid_argument("aux_loss_coeff must be finite");
    }
}

inline Index compute_capacity(Index num_tokens, const RouterConfig& config) {
    validate_config(config);
    if (num_tokens < 0) {
        throw std::invalid_argument("num_tokens must be non-negative");
    }
    const Index capacity_tokens =
        config.capacity_num_tokens == 0 ? num_tokens : config.capacity_num_tokens;
    if (capacity_tokens == 0 || config.capacity_factor == 0.0) {
        return 0;
    }
    const double numerator =
        config.capacity_factor * static_cast<double>(capacity_tokens) *
        static_cast<double>(config.top_k);
    const double raw_capacity =
        std::ceil(numerator / static_cast<double>(config.num_experts));
    if (raw_capacity > static_cast<double>(std::numeric_limits<Index>::max())) {
        throw std::overflow_error("capacity exceeds the Index range");
    }
    return static_cast<Index>(raw_capacity);
}

namespace detail {

inline std::vector<double> softmax_values(const std::vector<double>& logits,
                                          std::size_t begin,
                                          std::size_t end) {
    if (end <= begin) {
        return {};
    }
    double maximum = logits[begin];
    for (std::size_t position = begin + 1; position < end; ++position) {
        maximum = std::max(maximum, logits[position]);
    }
    std::vector<double> values(end - begin, 0.0);
    double sum = 0.0;
    for (std::size_t position = begin; position < end; ++position) {
        const double exponential = std::exp(logits[position] - maximum);
        values[position - begin] = exponential;
        sum += exponential;
    }
    if (!(sum > 0.0) || !std::isfinite(sum)) {
        throw std::overflow_error("softmax normalization failed");
    }
    for (double& value : values) {
        value /= sum;
    }
    return values;
}

struct GroupCandidate {
    Index group_id = 0;
    double score = 0.0;
};

inline std::vector<Index> select_groups(const std::vector<double>& logits,
                                        const RouterConfig& config,
                                        std::size_t token) {
    const std::size_t token_offset =
        checked_mul(token, static_cast<std::size_t>(config.num_experts),
                    "token logits offset");
    const std::size_t experts_per_rank =
        static_cast<std::size_t>(config.experts_per_rank);
    const std::size_t score_width = std::min<std::size_t>(
        static_cast<std::size_t>(config.top_k), experts_per_rank);
    const std::size_t num_ranks = static_cast<std::size_t>(config.num_ranks);

    std::vector<GroupCandidate> groups(num_ranks);
    for (std::size_t group = 0; group < num_ranks; ++group) {
        std::vector<double> values;
        values.reserve(experts_per_rank);
        const std::size_t group_offset = token_offset + group * experts_per_rank;
        for (std::size_t local = 0; local < experts_per_rank; ++local) {
            values.push_back(logits[group_offset + local]);
        }
        std::sort(values.begin(), values.end(), std::greater<double>());
        double score = 0.0;
        for (std::size_t position = 0; position < score_width; ++position) {
            score += values[position];
        }
        groups[group].group_id = static_cast<Index>(group);
        groups[group].score = score;
    }

    std::sort(groups.begin(), groups.end(),
              [](const GroupCandidate& left, const GroupCandidate& right) {
                  if (left.score != right.score) {
                      return left.score > right.score;
                  }
                  return left.group_id < right.group_id;
              });

    const std::size_t selected_count =
        std::min<std::size_t>(static_cast<std::size_t>(config.max_groups_per_token),
                              num_ranks);
    std::vector<Index> selected(selected_count);
    for (std::size_t position = 0; position < selected_count; ++position) {
        selected[position] = groups[position].group_id;
    }
    return selected;
}

inline std::vector<Index> rank_experts(const std::vector<double>& logits,
                                       const RouterConfig& config,
                                       std::size_t token,
                                       const std::vector<Index>& selected_groups) {
    const std::size_t token_offset =
        checked_mul(token, static_cast<std::size_t>(config.num_experts),
                    "token logits offset");
    std::vector<Index> candidates;
    if (selected_groups.empty()) {
        candidates.resize(static_cast<std::size_t>(config.num_experts));
        std::iota(candidates.begin(), candidates.end(), static_cast<Index>(0));
    } else {
        const std::size_t experts_per_rank =
            static_cast<std::size_t>(config.experts_per_rank);
        candidates.reserve(selected_groups.size() * experts_per_rank);
        for (const Index group : selected_groups) {
            for (std::size_t local = 0; local < experts_per_rank; ++local) {
                candidates.push_back(static_cast<Index>(
                    static_cast<std::size_t>(group) * experts_per_rank + local));
            }
        }
    }

    std::sort(candidates.begin(), candidates.end(),
              [&logits, token_offset](Index left, Index right) {
                  const double left_logit =
                      logits[token_offset + static_cast<std::size_t>(left)];
                  const double right_logit =
                      logits[token_offset + static_cast<std::size_t>(right)];
                  if (left_logit != right_logit) {
                      return left_logit > right_logit;
                  }
                  return left < right;
              });
    const std::size_t keep = static_cast<std::size_t>(config.top_k);
    if (candidates.size() < keep) {
        throw std::logic_error("group limit leaves fewer than top_k experts");
    }
    candidates.resize(keep);
    return candidates;
}

inline void validate_routing(const RoutingResult& routing,
                             const RouterConfig& config) {
    validate_config(config);
    if (routing.num_experts != config.num_experts ||
        routing.top_k != config.top_k ||
        routing.num_ranks != config.num_ranks ||
        routing.experts_per_rank != config.experts_per_rank ||
        routing.dispatch_mode != config.dispatch_mode ||
        routing.softmax_mode != config.softmax_mode) {
        throw std::invalid_argument("routing result does not match router configuration");
    }
    const std::size_t tokens = as_size(routing.num_tokens);
    const std::size_t experts = as_size(routing.num_experts);
    const std::size_t top_k = as_size(routing.top_k);
    if (routing.expert_ids.size() != checked_mul(tokens, top_k, "routing ids") ||
        routing.weights.size() != checked_mul(tokens, top_k, "routing weights") ||
        routing.accepted.size() != checked_mul(tokens, top_k, "routing mask") ||
        routing.probabilities.size() !=
            checked_mul(tokens, experts, "routing probabilities") ||
        routing.selected_counts.size() != experts ||
        routing.accepted_counts.size() != experts ||
        routing.num_accepted.size() != tokens) {
        throw std::invalid_argument("routing result has inconsistent buffer sizes");
    }

    std::vector<Index> selected_counts(experts, 0);
    std::vector<Index> accepted_counts(experts, 0);
    std::vector<Index> token_accepted(tokens, 0);
    for (std::size_t token = 0; token < tokens; ++token) {
        for (std::size_t slot = 0; slot < top_k; ++slot) {
            const std::size_t route_index = token * top_k + slot;
            const Index expert_id = routing.expert_ids[route_index];
            if (expert_id < 0 || expert_id >= routing.num_experts) {
                throw std::invalid_argument("routing contains an invalid expert id");
            }
            if (!std::isfinite(routing.weights[route_index]) ||
                routing.weights[route_index] < 0.0) {
                throw std::invalid_argument("routing weights must be finite and non-negative");
            }
            const unsigned char accepted = routing.accepted[route_index];
            if (accepted > 1U) {
                throw std::invalid_argument("routing acceptance mask must be binary");
            }
            ++selected_counts[static_cast<std::size_t>(expert_id)];
            if (accepted != 0U) {
                ++accepted_counts[static_cast<std::size_t>(expert_id)];
                ++token_accepted[token];
            }
        }
    }
    for (std::size_t expert = 0; expert < experts; ++expert) {
        if (routing.selected_counts[expert] != selected_counts[expert] ||
            routing.accepted_counts[expert] != accepted_counts[expert]) {
            throw std::invalid_argument(
                "routing expert counts do not match the route table");
        }
    }
    for (std::size_t token = 0; token < tokens; ++token) {
        if (routing.num_accepted[token] != token_accepted[token]) {
            throw std::invalid_argument(
                "routing per-token counts do not match the route table");
        }
    }
}

}  // namespace detail

inline RoutingResult route_topk(const std::vector<double>& logits,
                                Index num_tokens,
                                const RouterConfig& config) {
    validate_config(config);
    if (num_tokens < 0) {
        throw std::invalid_argument("num_tokens must be non-negative");
    }
    const std::size_t tokens = as_size(num_tokens);
    const std::size_t experts = as_size(config.num_experts);
    const std::size_t top_k = as_size(config.top_k);
    const std::size_t logit_count = checked_mul(tokens, experts, "logit count");
    if (logits.size() != logit_count) {
        throw std::invalid_argument("logit buffer size does not match [T, E]");
    }
    for (const double logit : logits) {
        if (!std::isfinite(logit)) {
            throw std::invalid_argument("logits must be finite");
        }
    }

    RoutingResult result;
    result.num_tokens = num_tokens;
    result.num_experts = config.num_experts;
    result.top_k = config.top_k;
    result.num_ranks = config.num_ranks;
    result.experts_per_rank = config.experts_per_rank;
    result.capacity = compute_capacity(num_tokens, config);
    result.dispatch_mode = config.dispatch_mode;
    result.softmax_mode = config.softmax_mode;
    result.group_limit =
        config.routing_mode == RoutingMode::GroupLimitedGreedy
            ? std::min(config.max_groups_per_token, config.num_ranks)
            : 0;
    result.expert_ids.resize(checked_mul(tokens, top_k, "routing ids"));
    result.probabilities.resize(logit_count);
    result.weights.resize(checked_mul(tokens, top_k, "routing weights"));
    result.accepted.assign(checked_mul(tokens, top_k, "routing mask"), 0U);
    result.selected_counts.assign(experts, 0);
    result.accepted_counts.assign(experts, 0);
    result.num_accepted.assign(tokens, 0);
    if (config.routing_mode == RoutingMode::GroupLimitedGreedy) {
        result.selected_group_ids.resize(
            checked_mul(tokens, as_size(result.group_limit), "group ids"));
    }

    for (std::size_t token = 0; token < tokens; ++token) {
        const std::size_t token_offset = token * experts;
        const std::vector<double> probabilities =
            detail::softmax_values(logits, token_offset, token_offset + experts);
        std::copy(probabilities.begin(), probabilities.end(),
                  result.probabilities.begin() +
                      static_cast<std::ptrdiff_t>(token_offset));

        std::vector<Index> selected_groups;
        if (config.routing_mode == RoutingMode::GroupLimitedGreedy) {
            selected_groups = detail::select_groups(logits, config, token);
            std::copy(selected_groups.begin(), selected_groups.end(),
                      result.selected_group_ids.begin() +
                          static_cast<std::ptrdiff_t>(
                              token * as_size(result.group_limit)));
        }
        const std::vector<Index> selected_experts =
            detail::rank_experts(logits, config, token, selected_groups);

        double selected_probability_sum = 0.0;
        for (std::size_t slot = 0; slot < top_k; ++slot) {
            selected_probability_sum +=
                probabilities[static_cast<std::size_t>(selected_experts[slot])];
        }

        for (std::size_t slot = 0; slot < top_k; ++slot) {
            const std::size_t route_index = token * top_k + slot;
            const Index expert_id = selected_experts[slot];
            result.expert_ids[route_index] = expert_id;
            double weight = probabilities[static_cast<std::size_t>(expert_id)];
            if (config.softmax_mode == SoftmaxMode::AfterTopK) {
                weight /= selected_probability_sum;
            }
            result.weights[route_index] = weight;
            ++result.selected_counts[static_cast<std::size_t>(expert_id)];
        }
    }

    if (config.dispatch_mode == DispatchMode::Dropless) {
        for (std::size_t token = 0; token < tokens; ++token) {
            for (std::size_t slot = 0; slot < top_k; ++slot) {
                const std::size_t route_index = token * top_k + slot;
                result.accepted[route_index] = 1U;
                const Index expert_id = result.expert_ids[route_index];
                ++result.accepted_counts[static_cast<std::size_t>(expert_id)];
                ++result.num_accepted[token];
            }
        }
    } else {
        for (std::size_t token = 0; token < tokens; ++token) {
            for (std::size_t slot = 0; slot < top_k; ++slot) {
                const std::size_t route_index = token * top_k + slot;
                const Index expert_id = result.expert_ids[route_index];
                Index& count = result.accepted_counts[static_cast<std::size_t>(expert_id)];
                if (count < result.capacity) {
                    result.accepted[route_index] = 1U;
                    ++count;
                    ++result.num_accepted[token];
                }
            }
        }
    }

    return result;
}

inline RoutingResult compute_routing(const std::vector<double>& logits,
                                     Index num_tokens,
                                     const RouterConfig& config) {
    return route_topk(logits, num_tokens, config);
}

inline RoutingResult topk_routing(const std::vector<double>& logits,
                                  Index num_tokens,
                                  const RouterConfig& config) {
    return route_topk(logits, num_tokens, config);
}

inline AuxLossResult switch_aux_loss(const RoutingResult& routing,
                                     bool use_accepted_counts = false) {
    const std::size_t tokens = as_size(routing.num_tokens);
    const std::size_t experts = as_size(routing.num_experts);
    if (routing.selected_counts.size() != experts ||
        routing.accepted_counts.size() != experts ||
        routing.probabilities.size() != checked_mul(tokens, experts, "aux probabilities")) {
        throw std::invalid_argument("routing buffers are inconsistent for aux loss");
    }

    AuxLossResult result;
    result.probability_gradients.assign(tokens * experts, 0.0);
    result.logit_gradients.assign(tokens * experts, 0.0);
    if (tokens == 0) {
        return result;
    }

    const std::vector<Index>& counts =
        use_accepted_counts ? routing.accepted_counts : routing.selected_counts;
    std::int64_t total_assignments = 0;
    for (const Index count : counts) {
        if (count < 0) {
            throw std::invalid_argument("aux routing counts must be non-negative");
        }
        total_assignments += static_cast<std::int64_t>(count);
    }
    if (total_assignments == 0) {
        return result;
    }

    std::vector<double> mean_probability(experts, 0.0);
    for (std::size_t token = 0; token < tokens; ++token) {
        for (std::size_t expert = 0; expert < experts; ++expert) {
            mean_probability[expert] +=
                routing.probabilities[token * experts + expert];
        }
    }
    for (double& value : mean_probability) {
        value /= static_cast<double>(tokens);
    }

    const double assignment_count = static_cast<double>(total_assignments);
    for (std::size_t expert = 0; expert < experts; ++expert) {
        const double fraction =
            static_cast<double>(counts[expert]) / assignment_count;
        result.loss +=
            static_cast<double>(experts) * fraction * mean_probability[expert];
    }

    for (std::size_t expert = 0; expert < experts; ++expert) {
        const double probability_derivative =
            static_cast<double>(experts) *
            (static_cast<double>(counts[expert]) / assignment_count) /
            static_cast<double>(tokens);
        for (std::size_t token = 0; token < tokens; ++token) {
            result.probability_gradients[token * experts + expert] =
                probability_derivative;
        }
    }

    for (std::size_t token = 0; token < tokens; ++token) {
        double weighted_derivative = 0.0;
        for (std::size_t expert = 0; expert < experts; ++expert) {
            const std::size_t index = token * experts + expert;
            weighted_derivative +=
                routing.probabilities[index] *
                result.probability_gradients[index];
        }
        for (std::size_t expert = 0; expert < experts; ++expert) {
            const std::size_t index = token * experts + expert;
            result.logit_gradients[index] =
                routing.probabilities[index] *
                (result.probability_gradients[index] - weighted_derivative);
        }
    }

    return result;
}

inline double auxiliary_loss(const RoutingResult& routing,
                             bool use_accepted_counts = false) {
    return switch_aux_loss(routing, use_accepted_counts).loss;
}

inline void topk_weight_backward(const RoutingResult& routing,
                                 const std::vector<double>& weight_gradients,
                                 std::vector<double>& logit_gradients) {
    const std::size_t tokens = as_size(routing.num_tokens);
    const std::size_t experts = as_size(routing.num_experts);
    const std::size_t top_k = as_size(routing.top_k);
    if (weight_gradients.size() != checked_mul(tokens, top_k, "weight gradients") ||
        routing.expert_ids.size() != tokens * top_k ||
        routing.weights.size() != tokens * top_k ||
        routing.probabilities.size() != tokens * experts) {
        throw std::invalid_argument("routing buffers are inconsistent for gating backward");
    }

    logit_gradients.assign(tokens * experts, 0.0);
    for (std::size_t token = 0; token < tokens; ++token) {
        const std::size_t route_base = token * top_k;
        const std::size_t logit_base = token * experts;

        if (routing.softmax_mode == SoftmaxMode::AfterTopK) {
            double selected_dot = 0.0;
            for (std::size_t slot = 0; slot < top_k; ++slot) {
                selected_dot +=
                    routing.weights[route_base + slot] *
                    weight_gradients[route_base + slot];
            }
            for (std::size_t slot = 0; slot < top_k; ++slot) {
                const std::size_t expert =
                    static_cast<std::size_t>(routing.expert_ids[route_base + slot]);
                logit_gradients[logit_base + expert] =
                    routing.weights[route_base + slot] *
                    (weight_gradients[route_base + slot] - selected_dot);
            }
        } else {
            std::vector<double> direct_gradient(experts, 0.0);
            double dot = 0.0;
            for (std::size_t slot = 0; slot < top_k; ++slot) {
                const std::size_t expert =
                    static_cast<std::size_t>(routing.expert_ids[route_base + slot]);
                direct_gradient[expert] += weight_gradients[route_base + slot];
                dot += routing.probabilities[logit_base + expert] *
                       weight_gradients[route_base + slot];
            }
            for (std::size_t expert = 0; expert < experts; ++expert) {
                logit_gradients[logit_base + expert] =
                    routing.probabilities[logit_base + expert] *
                    (direct_gradient[expert] - dot);
            }
        }
    }
}

struct RouteRecord {
    Index source_rank = 0;
    Index target_rank = 0;
    Index source_token = 0;
    Index slot = 0;
    Index expert_id = 0;
    Index local_expert = 0;
    double weight = 0.0;
};

struct RankAllToAllState {
    Index rank = 0;
    Index num_tokens = 0;
    Index capacity = 0;

    std::vector<Index> send_counts;
    std::vector<Index> send_displs;
    std::vector<Index> recv_counts;
    std::vector<Index> recv_displs;

    std::vector<RouteRecord> send_routes;
    std::vector<RouteRecord> recv_routes;
    std::vector<RouteRecord> expert_routes;
    std::vector<Index> expert_to_recv;
    std::vector<Index> recv_to_expert;
    std::vector<Index> expert_counts;
    std::vector<Index> expert_offsets;

    std::vector<double> send_buffer;
    std::vector<double> recv_buffer;
    std::vector<double> expert_buffer;
};

struct DispatchState {
    Index num_ranks = 0;
    Index experts_per_rank = 0;
    std::size_t hidden_size = 0;
    std::vector<RankAllToAllState> ranks;
};

inline void apply_global_capacity(std::vector<RoutingResult>& routings,
                                  const RouterConfig& config) {
    validate_config(config);
    if (routings.size() != static_cast<std::size_t>(config.num_ranks)) {
        throw std::invalid_argument("routing count does not match num_ranks");
    }
    if (config.dispatch_mode == DispatchMode::Dropless) {
        return;
    }
    if (routings.empty()) {
        return;
    }

    const Index capacity = routings.front().capacity;
    const std::size_t experts = as_size(config.num_experts);
    const std::size_t top_k = as_size(config.top_k);
    for (RoutingResult& routing : routings) {
        detail::validate_routing(routing, config);
        if (routing.capacity != capacity) {
            throw std::invalid_argument(
                "all ranks must use the same fixed expert capacity");
        }
        std::fill(routing.accepted.begin(), routing.accepted.end(),
                  static_cast<unsigned char>(0));
    }

    std::vector<Index> accepted_counts(experts, 0);
    std::vector<std::vector<Index>> per_rank_counts(routings.size());
    std::vector<std::vector<Index>> per_rank_accepted(routings.size());
    for (std::size_t rank = 0; rank < routings.size(); ++rank) {
        const std::size_t tokens = as_size(routings[rank].num_tokens);
        per_rank_counts[rank].assign(experts, 0);
        per_rank_accepted[rank].assign(tokens, 0);
        for (std::size_t token = 0; token < tokens; ++token) {
            for (std::size_t slot = 0; slot < top_k; ++slot) {
                const std::size_t route_index = token * top_k + slot;
                const Index expert_id =
                    routings[rank].expert_ids[route_index];
                Index& count = accepted_counts[static_cast<std::size_t>(expert_id)];
                if (count < capacity) {
                    routings[rank].accepted[route_index] = 1U;
                    ++count;
                    ++per_rank_counts[rank][
                        static_cast<std::size_t>(expert_id)];
                    ++per_rank_accepted[rank][token];
                }
            }
        }
    }

    for (std::size_t rank = 0; rank < routings.size(); ++rank) {
        routings[rank].accepted_counts = per_rank_counts[rank];
        routings[rank].num_accepted = per_rank_accepted[rank];
    }
}

namespace detail {

inline std::size_t total_routes(const std::vector<Index>& counts) {
    std::int64_t total = 0;
    for (const Index count : counts) {
        if (count < 0) {
            throw std::invalid_argument("AllToAll counts must be non-negative");
        }
        total += static_cast<std::int64_t>(count);
        if (total > static_cast<std::int64_t>(std::numeric_limits<Index>::max())) {
            throw std::overflow_error("AllToAll route count exceeds Index range");
        }
    }
    return static_cast<std::size_t>(total);
}

inline void fill_displacements(const std::vector<Index>& counts,
                               std::vector<Index>& displacements) {
    displacements.assign(counts.size(), 0);
    std::int64_t cursor = 0;
    for (std::size_t position = 0; position < counts.size(); ++position) {
        if (cursor > static_cast<std::int64_t>(std::numeric_limits<Index>::max())) {
            throw std::overflow_error("AllToAll displacement exceeds Index range");
        }
        displacements[position] = static_cast<Index>(cursor);
        cursor += static_cast<std::int64_t>(counts[position]);
    }
}

inline bool route_order(const RouteRecord& left, const RouteRecord& right) {
    if (left.target_rank != right.target_rank) {
        return left.target_rank < right.target_rank;
    }
    if (left.local_expert != right.local_expert) {
        return left.local_expert < right.local_expert;
    }
    if (left.source_token != right.source_token) {
        return left.source_token < right.source_token;
    }
    return left.slot < right.slot;
}

inline bool expert_order(const RouteRecord& left, const RouteRecord& right) {
    if (left.local_expert != right.local_expert) {
        return left.local_expert < right.local_expert;
    }
    if (left.source_rank != right.source_rank) {
        return left.source_rank < right.source_rank;
    }
    if (left.source_token != right.source_token) {
        return left.source_token < right.source_token;
    }
    return left.slot < right.slot;
}

}  // namespace detail

inline DispatchState all_to_all_dispatch(
    const std::vector<std::vector<double>>& inputs,
    const std::vector<RoutingResult>& routings,
    const RouterConfig& config,
    std::size_t hidden_size) {
    validate_config(config);
    if (hidden_size == 0) {
        throw std::invalid_argument("hidden_size must be positive");
    }
    if (inputs.size() != static_cast<std::size_t>(config.num_ranks) ||
        routings.size() != static_cast<std::size_t>(config.num_ranks)) {
        throw std::invalid_argument("input/routing rank count mismatch");
    }

    DispatchState state;
    state.num_ranks = config.num_ranks;
    state.experts_per_rank = config.experts_per_rank;
    state.hidden_size = hidden_size;
    state.ranks.resize(static_cast<std::size_t>(config.num_ranks));

    const std::size_t rank_count = static_cast<std::size_t>(config.num_ranks);
    const std::size_t top_k = as_size(config.top_k);

    for (std::size_t rank = 0; rank < rank_count; ++rank) {
        detail::validate_routing(routings[rank], config);
        const std::size_t tokens = as_size(routings[rank].num_tokens);
        const std::size_t expected_input =
            checked_mul(tokens, hidden_size, "rank input size");
        if (inputs[rank].size() != expected_input) {
            throw std::invalid_argument("rank input shape does not match token count");
        }

        RankAllToAllState& rank_state = state.ranks[rank];
        rank_state.rank = static_cast<Index>(rank);
        rank_state.num_tokens = routings[rank].num_tokens;
        rank_state.capacity = routings[rank].capacity;
        rank_state.send_counts.assign(rank_count, 0);

        for (std::size_t token = 0; token < tokens; ++token) {
            for (std::size_t slot = 0; slot < top_k; ++slot) {
                const std::size_t route_index = token * top_k + slot;
                if (routings[rank].accepted[route_index] == 0U) {
                    continue;
                }
                const Index expert_id = routings[rank].expert_ids[route_index];
                if (expert_id < 0 || expert_id >= config.num_experts) {
                    throw std::invalid_argument("routing produced an invalid expert id");
                }
                const Index target_rank =
                    expert_id / config.experts_per_rank;
                const Index local_expert =
                    expert_id - target_rank * config.experts_per_rank;
                RouteRecord record;
                record.source_rank = static_cast<Index>(rank);
                record.target_rank = target_rank;
                record.source_token = static_cast<Index>(token);
                record.slot = static_cast<Index>(slot);
                record.expert_id = expert_id;
                record.local_expert = local_expert;
                record.weight = routings[rank].weights[route_index];
                rank_state.send_routes.push_back(record);
                ++rank_state.send_counts[static_cast<std::size_t>(target_rank)];
            }
        }

        std::sort(rank_state.send_routes.begin(), rank_state.send_routes.end(),
                  detail::route_order);
        detail::fill_displacements(rank_state.send_counts,
                                   rank_state.send_displs);
        const std::size_t route_count = rank_state.send_routes.size();
        rank_state.send_buffer.resize(
            checked_mul(route_count, hidden_size, "send buffer size"));
        for (std::size_t position = 0; position < route_count; ++position) {
            const RouteRecord& record = rank_state.send_routes[position];
            const std::size_t input_offset = checked_mul(
                static_cast<std::size_t>(record.source_token), hidden_size,
                "input offset");
            const std::size_t output_offset =
                checked_mul(position, hidden_size, "send-buffer offset");
            std::copy(inputs[rank].begin() +
                          static_cast<std::ptrdiff_t>(input_offset),
                      inputs[rank].begin() +
                          static_cast<std::ptrdiff_t>(input_offset + hidden_size),
                      rank_state.send_buffer.begin() +
                          static_cast<std::ptrdiff_t>(output_offset));
        }
    }

    for (std::size_t target = 0; target < rank_count; ++target) {
        RankAllToAllState& target_state = state.ranks[target];
        target_state.recv_counts.assign(rank_count, 0);
        for (std::size_t source = 0; source < rank_count; ++source) {
            target_state.recv_counts[source] =
                state.ranks[source].send_counts[target];
        }
        detail::fill_displacements(target_state.recv_counts,
                                   target_state.recv_displs);

        const std::size_t received_routes =
            detail::total_routes(target_state.recv_counts);
        target_state.recv_routes.reserve(received_routes);
        target_state.recv_buffer.resize(
            checked_mul(received_routes, hidden_size, "recv buffer size"));

        std::size_t received_position = 0;
        for (std::size_t source = 0; source < rank_count; ++source) {
            const RankAllToAllState& source_state = state.ranks[source];
            const std::size_t send_begin = as_size(
                source_state.send_displs[target]);
            const std::size_t send_end = send_begin + as_size(
                source_state.send_counts[target]);
            for (std::size_t position = send_begin; position < send_end;
                 ++position) {
                target_state.recv_routes.push_back(
                    source_state.send_routes[position]);
                const std::size_t source_offset =
                    checked_mul(position, hidden_size, "source-buffer offset");
                const std::size_t target_offset = checked_mul(
                    received_position, hidden_size, "recv-buffer offset");
                std::copy(
                    source_state.send_buffer.begin() +
                        static_cast<std::ptrdiff_t>(source_offset),
                    source_state.send_buffer.begin() +
                        static_cast<std::ptrdiff_t>(source_offset + hidden_size),
                    target_state.recv_buffer.begin() +
                        static_cast<std::ptrdiff_t>(target_offset));
                ++received_position;
            }
        }
        if (received_position != received_routes) {
            throw std::logic_error("received route count does not match recv_counts");
        }
    }

    for (std::size_t rank = 0; rank < rank_count; ++rank) {
        RankAllToAllState& rank_state = state.ranks[rank];
        const std::size_t received_routes = rank_state.recv_routes.size();
        std::vector<std::size_t> order(received_routes);
        std::iota(order.begin(), order.end(), std::size_t{0});
        std::sort(order.begin(), order.end(),
                  [&rank_state](std::size_t left, std::size_t right) {
                      return detail::expert_order(rank_state.recv_routes[left],
                                                  rank_state.recv_routes[right]);
                  });

        rank_state.expert_to_recv.resize(received_routes);
        rank_state.recv_to_expert.resize(received_routes);
        rank_state.expert_routes.resize(received_routes);
        rank_state.expert_buffer.resize(
            checked_mul(received_routes, hidden_size, "expert buffer size"));
        for (std::size_t position = 0; position < received_routes; ++position) {
            const std::size_t recv_position = order[position];
            if (recv_position >
                static_cast<std::size_t>(std::numeric_limits<Index>::max())) {
                throw std::overflow_error("route permutation exceeds Index range");
            }
            rank_state.expert_to_recv[position] =
                static_cast<Index>(recv_position);
            rank_state.recv_to_expert[recv_position] =
                static_cast<Index>(position);
            rank_state.expert_routes[position] =
                rank_state.recv_routes[recv_position];
            const std::size_t recv_offset =
                checked_mul(recv_position, hidden_size, "recv permutation offset");
            const std::size_t expert_offset =
                checked_mul(position, hidden_size, "expert permutation offset");
            std::copy(
                rank_state.recv_buffer.begin() +
                    static_cast<std::ptrdiff_t>(recv_offset),
                rank_state.recv_buffer.begin() +
                    static_cast<std::ptrdiff_t>(recv_offset + hidden_size),
                rank_state.expert_buffer.begin() +
                    static_cast<std::ptrdiff_t>(expert_offset));
        }

        const std::size_t local_experts =
            as_size(config.experts_per_rank);
        rank_state.expert_counts.assign(local_experts, 0);
        rank_state.expert_offsets.assign(local_experts + 1, 0);
        for (const RouteRecord& record : rank_state.expert_routes) {
            ++rank_state.expert_counts[static_cast<std::size_t>(
                record.local_expert)];
        }
        std::int64_t cursor = 0;
        for (std::size_t expert = 0; expert < local_experts; ++expert) {
            rank_state.expert_offsets[expert] =
                static_cast<Index>(cursor);
            if (config.dispatch_mode == DispatchMode::FixedCapacity &&
                rank_state.expert_counts[expert] > rank_state.capacity) {
                throw std::logic_error(
                    "fixed-capacity expert overflow after dispatch");
            }
            cursor += static_cast<std::int64_t>(
                rank_state.expert_counts[expert]);
        }
        if (cursor >
            static_cast<std::int64_t>(std::numeric_limits<Index>::max())) {
            throw std::overflow_error("expert offset exceeds Index range");
        }
        rank_state.expert_offsets[local_experts] =
            static_cast<Index>(cursor);
    }

    return state;
}

inline std::vector<std::vector<double>> all_to_all_combine(
    const DispatchState& state,
    const std::vector<std::vector<double>>& expert_outputs) {
    if (expert_outputs.size() !=
        static_cast<std::size_t>(state.num_ranks)) {
        throw std::invalid_argument("expert-output rank count mismatch");
    }
    const std::size_t rank_count = static_cast<std::size_t>(state.num_ranks);
    std::vector<std::vector<double>> outputs(rank_count);
    std::vector<std::vector<double>> received_scaled(rank_count);

    for (std::size_t rank = 0; rank < rank_count; ++rank) {
        const RankAllToAllState& rank_state = state.ranks[rank];
        const std::size_t route_count = rank_state.expert_routes.size();
        const std::size_t expected =
            checked_mul(route_count, state.hidden_size, "expert output size");
        if (expert_outputs[rank].size() != expected) {
            throw std::invalid_argument("expert output shape mismatch");
        }
        received_scaled[rank].assign(expected, 0.0);
        for (std::size_t position = 0; position < route_count; ++position) {
            const std::size_t recv_position = as_size(
                rank_state.expert_to_recv[position]);
            const std::size_t source_offset =
                checked_mul(position, state.hidden_size, "expert-output offset");
            const std::size_t recv_offset =
                checked_mul(recv_position, state.hidden_size,
                            "received-scaled offset");
            const double weight = rank_state.expert_routes[position].weight;
            for (std::size_t element = 0; element < state.hidden_size;
                 ++element) {
                received_scaled[rank][recv_offset + element] =
                    weight * expert_outputs[rank][source_offset + element];
            }
        }
    }

    for (std::size_t source = 0; source < rank_count; ++source) {
        const RankAllToAllState& source_state = state.ranks[source];
        outputs[source].assign(
            checked_mul(as_size(source_state.num_tokens), state.hidden_size,
                        "combine output size"),
            0.0);
        for (std::size_t target = 0; target < rank_count; ++target) {
            const RankAllToAllState& target_state = state.ranks[target];
            const std::size_t begin =
                as_size(target_state.recv_displs[source]);
            const std::size_t count =
                as_size(target_state.recv_counts[source]);
            for (std::size_t offset = 0; offset < count; ++offset) {
                const std::size_t recv_position = begin + offset;
                const RouteRecord& record =
                    target_state.recv_routes[recv_position];
                if (record.source_rank != static_cast<Index>(source)) {
                    throw std::logic_error("invalid reverse-route source rank");
                }
                const std::size_t output_offset = checked_mul(
                    as_size(record.source_token), state.hidden_size,
                    "combine token offset");
                const std::size_t input_offset = checked_mul(
                    recv_position, state.hidden_size, "combine input offset");
                for (std::size_t element = 0; element < state.hidden_size;
                     ++element) {
                    outputs[source][output_offset + element] +=
                        received_scaled[target][input_offset + element];
                }
            }
        }
    }
    return outputs;
}

inline std::vector<std::vector<double>> all_to_all_unpermute_grad(
    const DispatchState& state,
    const std::vector<std::vector<double>>& expert_gradients) {
    if (expert_gradients.size() !=
        static_cast<std::size_t>(state.num_ranks)) {
        throw std::invalid_argument("expert-gradient rank count mismatch");
    }
    const std::size_t rank_count = static_cast<std::size_t>(state.num_ranks);
    std::vector<std::vector<double>> input_gradients(rank_count);
    std::vector<std::vector<double>> received_gradients(rank_count);

    for (std::size_t rank = 0; rank < rank_count; ++rank) {
        const RankAllToAllState& rank_state = state.ranks[rank];
        const std::size_t route_count = rank_state.expert_routes.size();
        const std::size_t expected =
            checked_mul(route_count, state.hidden_size,
                        "expert-gradient size");
        if (expert_gradients[rank].size() != expected) {
            throw std::invalid_argument("expert gradient shape mismatch");
        }
        received_gradients[rank].assign(expected, 0.0);
        for (std::size_t position = 0; position < route_count; ++position) {
            const std::size_t recv_position = as_size(
                rank_state.expert_to_recv[position]);
            const std::size_t expert_offset =
                checked_mul(position, state.hidden_size,
                            "expert-gradient offset");
            const std::size_t recv_offset =
                checked_mul(recv_position, state.hidden_size,
                            "received-gradient offset");
            std::copy(
                expert_gradients[rank].begin() +
                    static_cast<std::ptrdiff_t>(expert_offset),
                expert_gradients[rank].begin() +
                    static_cast<std::ptrdiff_t>(expert_offset +
                                                state.hidden_size),
                received_gradients[rank].begin() +
                    static_cast<std::ptrdiff_t>(recv_offset));
        }
    }

    for (std::size_t source = 0; source < rank_count; ++source) {
        const RankAllToAllState& source_state = state.ranks[source];
        input_gradients[source].assign(
            checked_mul(as_size(source_state.num_tokens), state.hidden_size,
                        "input-gradient size"),
            0.0);
        for (std::size_t target = 0; target < rank_count; ++target) {
            const RankAllToAllState& target_state = state.ranks[target];
            const std::size_t begin =
                as_size(target_state.recv_displs[source]);
            const std::size_t count =
                as_size(target_state.recv_counts[source]);
            for (std::size_t offset = 0; offset < count; ++offset) {
                const std::size_t recv_position = begin + offset;
                const RouteRecord& record =
                    target_state.recv_routes[recv_position];
                if (record.source_rank != static_cast<Index>(source)) {
                    throw std::logic_error("invalid reverse-route source rank");
                }
                const std::size_t input_offset = checked_mul(
                    as_size(record.source_token), state.hidden_size,
                    "input-gradient token offset");
                const std::size_t gradient_offset = checked_mul(
                    recv_position, state.hidden_size,
                    "input-gradient receive offset");
                for (std::size_t element = 0; element < state.hidden_size;
                     ++element) {
                    input_gradients[source][input_offset + element] +=
                        received_gradients[target][gradient_offset + element];
                }
            }
        }
    }
    return input_gradients;
}

inline std::vector<std::vector<double>> all_to_all_combine_backward(
    const DispatchState& state,
    const std::vector<std::vector<double>>& expert_gradients) {
    return all_to_all_unpermute_grad(state, expert_gradients);
}

inline DispatchState dispatch_tokens(
    const std::vector<std::vector<double>>& inputs,
    const std::vector<RoutingResult>& routings,
    const RouterConfig& config,
    std::size_t hidden_size) {
    return all_to_all_dispatch(inputs, routings, config, hidden_size);
}

inline std::vector<std::vector<double>> combine_tokens(
    const DispatchState& state,
    const std::vector<std::vector<double>>& expert_outputs) {
    return all_to_all_combine(state, expert_outputs);
}

inline std::vector<std::vector<double>> unpermute_backward(
    const DispatchState& state,
    const std::vector<std::vector<double>>& expert_gradients) {
    return all_to_all_unpermute_grad(state, expert_gradients);
}

struct BackwardOptions {
    bool include_aux_loss_gradient = true;
    bool aux_use_accepted_counts = false;
};

struct ForwardResult {
    DispatchState dispatch;
    std::vector<RoutingResult> routings;
    std::vector<std::vector<double>> outputs;
    std::vector<std::vector<double>> expert_outputs;
};

struct BackwardResult {
    std::vector<std::vector<double>> input_grads;
    std::vector<std::vector<double>> logit_grads;
    std::vector<std::vector<double>> route_weight_grads;
    std::vector<std::vector<double>> aux_logit_grads;
    std::vector<std::vector<AffineGradient>> expert_grads;
    std::vector<double> aux_losses;
    double aux_loss = 0.0;
};

struct ComparisonResult {
    double max_abs_error = 0.0;
    bool all_close = true;
};

inline double max_abs_difference(
    const std::vector<std::vector<double>>& left,
    const std::vector<std::vector<double>>& right) {
    if (left.size() != right.size()) {
        return std::numeric_limits<double>::infinity();
    }
    double maximum = 0.0;
    for (std::size_t rank = 0; rank < left.size(); ++rank) {
        if (left[rank].size() != right[rank].size()) {
            return std::numeric_limits<double>::infinity();
        }
        for (std::size_t element = 0; element < left[rank].size(); ++element) {
            const double difference =
                std::abs(left[rank][element] - right[rank][element]);
            if (!std::isfinite(difference)) {
                return std::numeric_limits<double>::infinity();
            }
            maximum = std::max(maximum, difference);
        }
    }
    return maximum;
}

inline bool all_close(const std::vector<std::vector<double>>& left,
                      const std::vector<std::vector<double>>& right,
                      double relative_tolerance = 1e-12,
                      double absolute_tolerance = 1e-12) {
    if (left.size() != right.size()) {
        return false;
    }
    if (!(relative_tolerance >= 0.0) || !(absolute_tolerance >= 0.0)) {
        throw std::invalid_argument("tolerances must be non-negative");
    }
    for (std::size_t rank = 0; rank < left.size(); ++rank) {
        if (left[rank].size() != right[rank].size()) {
            return false;
        }
        for (std::size_t element = 0; element < left[rank].size(); ++element) {
            const double difference =
                std::abs(left[rank][element] - right[rank][element]);
            const double scale =
                std::max(std::abs(left[rank][element]),
                         std::abs(right[rank][element]));
            const double threshold =
                absolute_tolerance + relative_tolerance * scale;
            if (!(difference <= threshold)) {
                return false;
            }
        }
    }
    return true;
}

inline std::vector<std::vector<AffineGradient>> make_expert_gradients(
    Index num_ranks,
    Index experts_per_rank,
    std::size_t hidden_size) {
    if (num_ranks <= 0 || experts_per_rank <= 0 || hidden_size == 0) {
        throw std::invalid_argument("expert-gradient dimensions must be positive");
    }
    const std::size_t matrix_size = checked_mul(hidden_size, hidden_size,
                                                "expert gradient matrix");
    std::vector<std::vector<AffineGradient>> gradients(
        static_cast<std::size_t>(num_ranks),
        std::vector<AffineGradient>(
            static_cast<std::size_t>(experts_per_rank)));
    for (std::vector<AffineGradient>& rank_gradients : gradients) {
        for (AffineGradient& gradient : rank_gradients) {
            gradient.weight.assign(matrix_size, 0.0);
            gradient.bias.assign(hidden_size, 0.0);
        }
    }
    return gradients;
}

class EpMoE {
public:
    EpMoE(RouterConfig config, std::size_t hidden_size)
        : config_(config), hidden_size_(hidden_size) {
        validate_config(config_);
        if (hidden_size_ == 0) {
            throw std::invalid_argument("hidden size must be positive");
        }
    }

    const RouterConfig& config() const noexcept { return config_; }
    std::size_t hidden_size() const noexcept { return hidden_size_; }

    RoutingResult route(const std::vector<double>& logits,
                        Index num_tokens) const {
        return route_topk(logits, num_tokens, config_);
    }

    ForwardResult forward(const std::vector<std::vector<double>>& inputs,
                          const std::vector<std::vector<double>>& logits,
                          ExpertExecutor& executor) const {
        require_executor_shape(executor);
        const RouterConfig effective = effective_config(inputs);
        std::vector<RoutingResult> routings =
            route_all(inputs, logits, effective);

        ForwardResult result;
        result.routings = std::move(routings);
        result.dispatch = all_to_all_dispatch(
            inputs, result.routings, effective, hidden_size_);

        result.expert_outputs.resize(
            static_cast<std::size_t>(config_.num_ranks));
        for (std::size_t rank = 0; rank < result.dispatch.ranks.size(); ++rank) {
            const RankAllToAllState& rank_state =
                result.dispatch.ranks[rank];
            result.expert_outputs[rank].assign(
                checked_mul(rank_state.expert_routes.size(), hidden_size_,
                            "expert output buffer"),
                0.0);
            for (std::size_t local_expert = 0;
                 local_expert <
                 static_cast<std::size_t>(config_.experts_per_rank);
                 ++local_expert) {
                const std::size_t begin = as_size(
                    rank_state.expert_offsets[local_expert]);
                const std::size_t end = as_size(
                    rank_state.expert_offsets[local_expert + 1]);
                const std::size_t count = end - begin;
                if (count == 0) {
                    continue;
                }
                const std::size_t offset =
                    checked_mul(begin, hidden_size_, "expert forward offset");
                executor.forward(
                    static_cast<Index>(rank),
                    static_cast<Index>(local_expert),
                    count,
                    rank_state.expert_buffer.data() + offset,
                    result.expert_outputs[rank].data() + offset);
            }
        }

        result.outputs = all_to_all_combine(
            result.dispatch, result.expert_outputs);
        return result;
    }

    BackwardResult backward(const ForwardResult& forward_result,
                            const std::vector<std::vector<double>>& output_grads,
                            ExpertExecutor& executor,
                            const BackwardOptions& options = BackwardOptions()) const {
        require_executor_shape(executor);
        validate_forward_result(forward_result);
        validate_output_grads(forward_result, output_grads);

        const std::size_t rank_count =
            static_cast<std::size_t>(config_.num_ranks);
        const std::size_t top_k = as_size(config_.top_k);
        BackwardResult result;
        result.route_weight_grads.resize(rank_count);
        for (std::size_t rank = 0; rank < rank_count; ++rank) {
            const std::size_t tokens =
                as_size(forward_result.routings[rank].num_tokens);
            result.route_weight_grads[rank].assign(
                checked_mul(tokens, top_k, "route weight gradients"), 0.0);
        }

        std::vector<std::vector<double>> scaled_expert_grads(rank_count);
        for (std::size_t target = 0; target < rank_count; ++target) {
            const RankAllToAllState& rank_state =
                forward_result.dispatch.ranks[target];
            const std::size_t route_count = rank_state.expert_routes.size();
            scaled_expert_grads[target].assign(
                checked_mul(route_count, hidden_size_,
                            "scaled expert gradient buffer"),
                0.0);
            for (std::size_t position = 0; position < route_count; ++position) {
                const RouteRecord& record =
                    rank_state.expert_routes[position];
                if (record.source_rank < 0 ||
                    record.source_rank >= config_.num_ranks ||
                    record.source_token < 0) {
                    throw std::logic_error("forward route contains an invalid source");
                }
                const std::size_t source =
                    static_cast<std::size_t>(record.source_rank);
                const std::size_t token =
                    static_cast<std::size_t>(record.source_token);
                const std::size_t slot =
                    static_cast<std::size_t>(record.slot);
                const std::size_t source_offset = checked_mul(
                    token, hidden_size_, "output-gradient token offset");
                const std::size_t target_offset = checked_mul(
                    position, hidden_size_, "scaled-gradient offset");
                const std::size_t expert_output_offset = checked_mul(
                    position, hidden_size_, "expert-output offset");
                for (std::size_t element = 0; element < hidden_size_;
                     ++element) {
                    const double output_grad =
                        output_grads[source][source_offset + element];
                    result.route_weight_grads[source][token * top_k + slot] +=
                        output_grad *
                        forward_result.expert_outputs[target]
                                                   [expert_output_offset +
                                                    element];
                    scaled_expert_grads[target][target_offset + element] =
                        record.weight * output_grad;
                }
            }
        }

        result.expert_grads = make_expert_gradients(
            config_.num_ranks, config_.experts_per_rank, hidden_size_);
        std::vector<std::vector<double>> expert_input_grads(rank_count);
        for (std::size_t target = 0; target < rank_count; ++target) {
            const RankAllToAllState& rank_state =
                forward_result.dispatch.ranks[target];
            expert_input_grads[target].assign(
                checked_mul(rank_state.expert_routes.size(), hidden_size_,
                            "expert input-gradient buffer"),
                0.0);
            for (std::size_t local_expert = 0;
                 local_expert <
                 static_cast<std::size_t>(config_.experts_per_rank);
                 ++local_expert) {
                const std::size_t begin = as_size(
                    rank_state.expert_offsets[local_expert]);
                const std::size_t end = as_size(
                    rank_state.expert_offsets[local_expert + 1]);
                const std::size_t count = end - begin;
                if (count == 0) {
                    continue;
                }
                const std::size_t offset =
                    checked_mul(begin, hidden_size_, "expert backward offset");
                executor.backward(
                    static_cast<Index>(target),
                    static_cast<Index>(local_expert),
                    count,
                    rank_state.expert_buffer.data() + offset,
                    scaled_expert_grads[target].data() + offset,
                    expert_input_grads[target].data() + offset,
                    &result.expert_grads[target][local_expert]);
            }
        }

        result.input_grads = all_to_all_unpermute_grad(
            forward_result.dispatch, expert_input_grads);
        result.logit_grads.resize(rank_count);
        result.aux_logit_grads.resize(rank_count);
        result.aux_losses.resize(rank_count, 0.0);
        for (std::size_t rank = 0; rank < rank_count; ++rank) {
            topk_weight_backward(forward_result.routings[rank],
                                 result.route_weight_grads[rank],
                                 result.logit_grads[rank]);
            AuxLossResult aux = switch_aux_loss(
                forward_result.routings[rank],
                options.aux_use_accepted_counts);
            result.aux_losses[rank] = aux.loss;
            result.aux_loss += aux.loss;
            result.aux_logit_grads[rank] = aux.logit_gradients;
            if (options.include_aux_loss_gradient &&
                config_.aux_loss_coeff != 0.0) {
                for (std::size_t element = 0;
                     element < result.logit_grads[rank].size(); ++element) {
                    result.logit_grads[rank][element] +=
                        config_.aux_loss_coeff *
                        aux.logit_gradients[element];
                }
            }
        }
        if (rank_count != 0) {
            result.aux_loss /= static_cast<double>(rank_count);
        }
        return result;
    }

    ForwardResult reference_forward(
        const std::vector<std::vector<double>>& inputs,
        const std::vector<std::vector<double>>& logits,
        ExpertExecutor& executor) const {
        require_executor_shape(executor);
        const RouterConfig effective = effective_config(inputs);
        std::vector<RoutingResult> routings =
            route_all(inputs, logits, effective);

        ForwardResult result;
        result.routings = std::move(routings);
        result.outputs.resize(
            static_cast<std::size_t>(config_.num_ranks));
        const std::size_t top_k = as_size(config_.top_k);
        for (std::size_t rank = 0; rank < result.routings.size(); ++rank) {
            const RoutingResult& routing = result.routings[rank];
            const std::size_t tokens = as_size(routing.num_tokens);
            result.outputs[rank].assign(
                checked_mul(tokens, hidden_size_, "reference output size"),
                0.0);
            for (std::size_t token = 0; token < tokens; ++token) {
                const std::size_t input_offset = checked_mul(
                    token, hidden_size_, "reference input offset");
                const std::size_t output_offset = checked_mul(
                    token, hidden_size_, "reference output offset");
                for (std::size_t slot = 0; slot < top_k; ++slot) {
                    const std::size_t route_index = token * top_k + slot;
                    if (routing.accepted[route_index] == 0U) {
                        continue;
                    }
                    const Index expert_id = routing.expert_ids[route_index];
                    const Index target_rank =
                        expert_id / config_.experts_per_rank;
                    const Index local_expert =
                        expert_id - target_rank * config_.experts_per_rank;
                    std::vector<double> expert_output(hidden_size_, 0.0);
                    executor.forward(
                        target_rank,
                        local_expert,
                        1,
                        inputs[rank].data() + input_offset,
                        expert_output.data());
                    const double weight = routing.weights[route_index];
                    for (std::size_t element = 0; element < hidden_size_;
                         ++element) {
                        result.outputs[rank][output_offset + element] +=
                            weight * expert_output[element];
                    }
                }
            }
        }
        return result;
    }

    BackwardResult reference_backward(
        const std::vector<std::vector<double>>& inputs,
        const std::vector<std::vector<double>>& logits,
        const std::vector<std::vector<double>>& output_grads,
        ExpertExecutor& executor,
        const BackwardOptions& options = BackwardOptions()) const {
        require_executor_shape(executor);
        const RouterConfig effective = effective_config(inputs);
        std::vector<RoutingResult> routings =
            route_all(inputs, logits, effective);
        validate_reference_grads(inputs, output_grads);

        const std::size_t rank_count =
            static_cast<std::size_t>(config_.num_ranks);
        const std::size_t top_k = as_size(config_.top_k);
        BackwardResult result;
        result.input_grads.resize(rank_count);
        result.route_weight_grads.resize(rank_count);
        result.logit_grads.resize(rank_count);
        result.aux_logit_grads.resize(rank_count);
        result.aux_losses.resize(rank_count, 0.0);
        result.expert_grads = make_expert_gradients(
            config_.num_ranks, config_.experts_per_rank, hidden_size_);

        for (std::size_t rank = 0; rank < rank_count; ++rank) {
            const RoutingResult& routing = routings[rank];
            const std::size_t tokens = as_size(routing.num_tokens);
            result.input_grads[rank].assign(
                checked_mul(tokens, hidden_size_, "reference input gradients"),
                0.0);
            result.route_weight_grads[rank].assign(
                checked_mul(tokens, top_k, "reference weight gradients"), 0.0);
            for (std::size_t token = 0; token < tokens; ++token) {
                const std::size_t input_offset = checked_mul(
                    token, hidden_size_, "reference input offset");
                const std::size_t output_offset = checked_mul(
                    token, hidden_size_, "reference output offset");
                for (std::size_t slot = 0; slot < top_k; ++slot) {
                    const std::size_t route_index = token * top_k + slot;
                    if (routing.accepted[route_index] == 0U) {
                        continue;
                    }
                    const Index expert_id = routing.expert_ids[route_index];
                    const Index target_rank =
                        expert_id / config_.experts_per_rank;
                    const Index local_expert =
                        expert_id - target_rank * config_.experts_per_rank;
                    std::vector<double> expert_output(hidden_size_, 0.0);
                    std::vector<double> expert_output_grad(hidden_size_, 0.0);
                    std::vector<double> expert_input_grad(hidden_size_, 0.0);
                    executor.forward(
                        target_rank,
                        local_expert,
                        1,
                        inputs[rank].data() + input_offset,
                        expert_output.data());
                    const double weight = routing.weights[route_index];
                    for (std::size_t element = 0; element < hidden_size_;
                         ++element) {
                        const double grad =
                            output_grads[rank][output_offset + element];
                        result.route_weight_grads[rank][route_index] +=
                            grad * expert_output[element];
                        expert_output_grad[element] = weight * grad;
                    }
                    executor.backward(
                        target_rank,
                        local_expert,
                        1,
                        inputs[rank].data() + input_offset,
                        expert_output_grad.data(),
                        expert_input_grad.data(),
                        &result.expert_grads[target_rank][local_expert]);
                    for (std::size_t element = 0; element < hidden_size_;
                         ++element) {
                        result.input_grads[rank][output_offset + element] +=
                            expert_input_grad[element];
                    }
                }
            }
        }

        for (std::size_t rank = 0; rank < rank_count; ++rank) {
            topk_weight_backward(routings[rank],
                                 result.route_weight_grads[rank],
                                 result.logit_grads[rank]);
            AuxLossResult aux = switch_aux_loss(
                routings[rank], options.aux_use_accepted_counts);
            result.aux_losses[rank] = aux.loss;
            result.aux_loss += aux.loss;
            result.aux_logit_grads[rank] = aux.logit_gradients;
            if (options.include_aux_loss_gradient &&
                config_.aux_loss_coeff != 0.0) {
                for (std::size_t element = 0;
                     element < result.logit_grads[rank].size(); ++element) {
                    result.logit_grads[rank][element] +=
                        config_.aux_loss_coeff *
                        aux.logit_gradients[element];
                }
            }
        }
        if (rank_count != 0) {
            result.aux_loss /= static_cast<double>(rank_count);
        }
        return result;
    }

    ComparisonResult compare_with_reference(
        const std::vector<std::vector<double>>& inputs,
        const std::vector<std::vector<double>>& logits,
        ExpertExecutor& executor,
        double relative_tolerance = 1e-12,
        double absolute_tolerance = 1e-12) const {
        const ForwardResult parallel = forward(inputs, logits, executor);
        const ForwardResult reference =
            reference_forward(inputs, logits, executor);
        ComparisonResult comparison;
        comparison.max_abs_error =
            max_abs_difference(parallel.outputs, reference.outputs);
        comparison.all_close =
            all_close(parallel.outputs, reference.outputs,
                      relative_tolerance, absolute_tolerance);
        return comparison;
    }

private:
    RouterConfig effective_config(
        const std::vector<std::vector<double>>& inputs) const {
        if (inputs.size() != static_cast<std::size_t>(config_.num_ranks)) {
            throw std::invalid_argument("input rank count mismatch");
        }
        std::int64_t total_tokens = 0;
        for (const std::vector<double>& rank_input : inputs) {
            if (rank_input.size() % hidden_size_ != 0) {
                throw std::invalid_argument(
                    "each rank input must be a whole number of token rows");
            }
            const std::int64_t tokens = static_cast<std::int64_t>(
                rank_input.size() / hidden_size_);
            total_tokens += tokens;
            if (total_tokens >
                static_cast<std::int64_t>(
                    std::numeric_limits<Index>::max())) {
                throw std::overflow_error("total token count exceeds Index range");
            }
        }
        RouterConfig effective = config_;
        if (effective.capacity_num_tokens == 0) {
            effective.capacity_num_tokens =
                static_cast<Index>(total_tokens);
        }
        validate_config(effective);
        return effective;
    }

    std::vector<RoutingResult> route_all(
        const std::vector<std::vector<double>>& inputs,
        const std::vector<std::vector<double>>& logits,
        const RouterConfig& effective) const {
        if (logits.size() != inputs.size()) {
            throw std::invalid_argument("logit rank count mismatch");
        }
        std::vector<RoutingResult> routings(
            static_cast<std::size_t>(config_.num_ranks));
        for (std::size_t rank = 0; rank < routings.size(); ++rank) {
            const std::size_t tokens = inputs[rank].size() / hidden_size_;
            if (tokens >
                static_cast<std::size_t>(
                    std::numeric_limits<Index>::max())) {
                throw std::overflow_error("token count exceeds Index range");
            }
            routings[rank] = route_topk(
                logits[rank], static_cast<Index>(tokens), effective);
        }
        apply_global_capacity(routings, effective);
        return routings;
    }

    void require_executor_shape(const ExpertExecutor& executor) const {
        if (executor.hidden_size() != hidden_size_) {
            throw std::invalid_argument(
                "expert executor hidden size does not match the engine");
        }
    }

    void validate_forward_result(const ForwardResult& result) const {
        if (result.routings.size() !=
                static_cast<std::size_t>(config_.num_ranks) ||
            result.dispatch.ranks.size() !=
                static_cast<std::size_t>(config_.num_ranks) ||
            result.expert_outputs.size() !=
                static_cast<std::size_t>(config_.num_ranks) ||
            result.outputs.size() !=
                static_cast<std::size_t>(config_.num_ranks)) {
            throw std::invalid_argument("forward result rank count mismatch");
        }
        for (const RoutingResult& routing : result.routings) {
            detail::validate_routing(routing, config_);
        }
    }

    void validate_output_grads(
        const ForwardResult& result,
        const std::vector<std::vector<double>>& output_grads) const {
        if (output_grads.size() !=
            static_cast<std::size_t>(config_.num_ranks)) {
            throw std::invalid_argument("output-gradient rank count mismatch");
        }
        for (std::size_t rank = 0; rank < output_grads.size(); ++rank) {
            const std::size_t expected = checked_mul(
                as_size(result.routings[rank].num_tokens), hidden_size_,
                "output-gradient size");
            if (output_grads[rank].size() != expected) {
                throw std::invalid_argument("output-gradient shape mismatch");
            }
        }
    }

    void validate_reference_grads(
        const std::vector<std::vector<double>>& inputs,
        const std::vector<std::vector<double>>& output_grads) const {
        if (output_grads.size() != inputs.size()) {
            throw std::invalid_argument("output-gradient rank count mismatch");
        }
        for (std::size_t rank = 0; rank < inputs.size(); ++rank) {
            if (inputs[rank].size() != output_grads[rank].size()) {
                throw std::invalid_argument("output-gradient shape mismatch");
            }
        }
    }

    RouterConfig config_;
    std::size_t hidden_size_;
};

}  // namespace moe

#endif  // MOE_MOE_HPP
