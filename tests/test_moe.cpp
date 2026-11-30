#include <moe/moe.hpp>

#include <cmath>
#include <cstddef>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition,
           const char* expression,
           const char* file,
           int line) {
    if (!condition) {
        ++g_failures;
        std::cerr << file << ':' << line << ": CHECK failed: "
                  << expression << '\n';
    }
}

void check_near(double actual,
                double expected,
                double tolerance,
                const char* expression,
                const char* file,
                int line) {
    if (!(std::abs(actual - expected) <= tolerance)) {
        ++g_failures;
        std::cerr << file << ':' << line << ": CHECK_NEAR failed: "
                  << expression << " actual=" << actual
                  << " expected=" << expected
                  << " tolerance=" << tolerance << '\n';
    }
}

#define CHECK(expression) check((expression), #expression, __FILE__, __LINE__)
#define CHECK_NEAR(actual, expected, tolerance) \
    check_near((actual), (expected), (tolerance), #actual, __FILE__, __LINE__)

moe::RouterConfig base_config() {
    moe::RouterConfig config;
    config.num_experts = 4;
    config.top_k = 2;
    config.num_ranks = 2;
    config.experts_per_rank = 2;
    config.routing_mode = moe::RoutingMode::Greedy;
    config.softmax_mode = moe::SoftmaxMode::AfterTopK;
    config.dispatch_mode = moe::DispatchMode::Dropless;
    config.max_groups_per_token = 1;
    config.capacity_factor = 1.0;
    return config;
}

bool vector_close(const std::vector<double>& left,
                  const std::vector<double>& right,
                  double tolerance) {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (std::abs(left[index] - right[index]) > tolerance) {
            return false;
        }
    }
    return true;
}

void check_vector_near(const std::vector<double>& actual,
                       const std::vector<double>& expected,
                       double tolerance,
                       const char* expression,
                       const char* file,
                       int line) {
    if (!vector_close(actual, expected, tolerance)) {
        ++g_failures;
        std::cerr << file << ':' << line << ": vector mismatch: "
                  << expression << '\n';
    }
}

#define CHECK_VECTOR_NEAR(actual, expected, tolerance) \
    check_vector_near((actual), (expected), (tolerance), #actual, \
                      __FILE__, __LINE__)

void test_topk_determinism_and_softmax() {
    moe::RouterConfig config = base_config();
    const std::vector<double> logits = {
        1.0, 1.0, 2.0, 2.0,
        3.0, 2.0, 2.0, 1.0
    };
    const moe::RoutingResult routing = moe::route_topk(logits, 2, config);

    CHECK(routing.expert_ids[0] == 2);
    CHECK(routing.expert_ids[1] == 3);
    CHECK(routing.expert_ids[2] == 0);
    CHECK(routing.expert_ids[3] == 1);
    CHECK_NEAR(routing.weights[0] + routing.weights[1], 1.0, 1e-14);
    CHECK_NEAR(routing.weights[2] + routing.weights[3], 1.0, 1e-14);
    CHECK_NEAR(routing.probabilities[0] +
                   routing.probabilities[1] +
                   routing.probabilities[2] +
                   routing.probabilities[3],
               1.0, 1e-14);

    config.softmax_mode = moe::SoftmaxMode::BeforeTopK;
    const moe::RoutingResult before = moe::route_topk(logits, 2, config);
    CHECK_NEAR(before.weights[0], before.probabilities[2], 1e-15);
    CHECK_NEAR(before.weights[1], before.probabilities[3], 1e-15);

    config = base_config();
    config.top_k = 1;
    const moe::RoutingResult top_one = moe::route_topk(logits, 2, config);
    CHECK(top_one.expert_ids.size() == 2);
    CHECK(top_one.expert_ids[0] == 2);
    CHECK(top_one.expert_ids[1] == 0);
    CHECK_NEAR(top_one.weights[0], 1.0, 1e-14);
    CHECK_NEAR(top_one.weights[1], 1.0, 1e-14);

    config.top_k = 4;
    const moe::RoutingResult top_all = moe::route_topk(logits, 2, config);
    CHECK(top_all.expert_ids.size() == 8);
    CHECK(top_all.expert_ids[0] == 2);
    CHECK(top_all.expert_ids[3] == 1);
    CHECK_NEAR(top_all.weights[0] + top_all.weights[1] +
                   top_all.weights[2] + top_all.weights[3],
               1.0, 1e-14);
}

void test_group_limited_greedy() {
    moe::RouterConfig config;
    config.num_experts = 8;
    config.top_k = 2;
    config.num_ranks = 4;
    config.experts_per_rank = 2;
    config.routing_mode = moe::RoutingMode::GroupLimitedGreedy;
    config.max_groups_per_token = 1;

    const std::vector<double> logits = {
        10.0, 9.0, 8.0, 8.0, 7.0, 6.0, 0.0, 0.0,
        0.0, 0.0, 10.0, 9.0, 8.0, 7.0, 1.0, 1.0,
        5.0, 0.0, 5.0, 0.0, 0.0, 0.0, 0.0, 0.0
    };
    const moe::RoutingResult routing = moe::route_topk(logits, 3, config);
    CHECK(routing.selected_group_ids[0] == 0);
    CHECK(routing.selected_group_ids[1] == 1);
    CHECK(routing.selected_group_ids[2] == 0);
    CHECK(routing.expert_ids[0] == 0);
    CHECK(routing.expert_ids[1] == 1);
    CHECK(routing.expert_ids[2] == 2);
    CHECK(routing.expert_ids[3] == 3);
    CHECK(routing.expert_ids[4] == 0);
    CHECK(routing.expert_ids[5] == 1);

    config.top_k = 3;
    config.max_groups_per_token = 2;
    const std::vector<double> sparse_logits = {
        8.0, 7.0, 6.0, 5.0, 4.0, 3.0, 2.0, 1.0
    };
    const moe::RoutingResult limited =
        moe::route_topk(sparse_logits, 1, config);
    CHECK(limited.selected_group_ids.size() == 2);
    for (std::size_t slot = 0; slot < 3; ++slot) {
        const moe::Index target_group =
            limited.expert_ids[slot] / config.experts_per_rank;
        CHECK(target_group == limited.selected_group_ids[0] ||
              target_group == limited.selected_group_ids[1]);
    }
}

void test_fixed_capacity_and_zero_padding() {
    moe::RouterConfig config;
    config.num_experts = 4;
    config.top_k = 2;
    config.num_ranks = 1;
    config.experts_per_rank = 4;
    config.dispatch_mode = moe::DispatchMode::FixedCapacity;
    config.capacity_factor = 0.5;

    const std::vector<double> logits = {
        10.0, 9.0, 8.0, 7.0,
        10.0, 9.0, 8.0, 7.0,
        10.0, 9.0, 8.0, 7.0,
        10.0, 9.0, 8.0, 7.0,
        10.0, 9.0, 8.0, 7.0,
        10.0, 9.0, 8.0, 7.0
    };
    const std::vector<std::vector<double>> inputs = {
        {
            0.1, 0.2,
            0.2, 0.1,
            0.3, 0.4,
            0.4, 0.3,
            0.5, 0.6,
            0.8, 0.7
        }
    };

    const moe::RoutingResult routing =
        moe::route_topk(logits, 6, config);
    CHECK(routing.capacity == 2);
    CHECK(routing.accepted_counts[0] == 2);
    CHECK(routing.accepted_counts[1] == 2);
    CHECK(routing.num_accepted[0] == 2);
    CHECK(routing.num_accepted[1] == 2);
    CHECK(routing.num_accepted[2] == 0);
    CHECK(routing.num_accepted[5] == 0);

    moe::AffineExpertBank bank(1, 4, 2);
    for (moe::Index expert = 0; expert < 4; ++expert) {
        std::vector<double>& bias = bank.bias(0, expert);
        bias[0] = 1.0;
        bias[1] = 1.0;
    }
    moe::EpMoE engine(config, 2);
    const moe::ForwardResult forward =
        engine.forward(inputs, {logits}, bank);
    const moe::ForwardResult reference =
        engine.reference_forward(inputs, {logits}, bank);

    CHECK(moe::all_close(forward.outputs, reference.outputs));
    CHECK_NEAR(forward.outputs[0][0], 1.0, 1e-13);
    CHECK_NEAR(forward.outputs[0][1], 1.0, 1e-13);
    CHECK_NEAR(forward.outputs[0][2], 1.0, 1e-13);
    CHECK_NEAR(forward.outputs[0][3], 1.0, 1e-13);
    for (std::size_t token = 2; token < 6; ++token) {
        CHECK_NEAR(forward.outputs[0][token * 2], 0.0, 0.0);
        CHECK_NEAR(forward.outputs[0][token * 2 + 1], 0.0, 0.0);
    }
    const moe::RankAllToAllState& rank_state =
        forward.dispatch.ranks[0];
    CHECK(rank_state.expert_counts[0] == 2);
    CHECK(rank_state.expert_counts[1] == 2);
    CHECK(rank_state.expert_counts[2] == 0);
}

void test_global_capacity_across_ranks() {
    moe::RouterConfig config;
    config.num_experts = 4;
    config.top_k = 2;
    config.num_ranks = 2;
    config.experts_per_rank = 2;
    config.dispatch_mode = moe::DispatchMode::FixedCapacity;
    config.capacity_factor = 0.5;

    const std::vector<std::vector<double>> inputs = {
        {1.0, 2.0, 3.0, 4.0, 5.0, 6.0},
        {6.0, 5.0, 4.0, 3.0, 2.0, 1.0}
    };
    const std::vector<double> rank_logits = {
        10.0, 9.0, 8.0, 7.0,
        10.0, 9.0, 8.0, 7.0,
        10.0, 9.0, 8.0, 7.0
    };
    const std::vector<std::vector<double>> logits = {
        rank_logits, rank_logits
    };

    moe::AffineExpertBank bank(2, 2, 2);
    for (moe::Index rank = 0; rank < 2; ++rank) {
        for (moe::Index expert = 0; expert < 2; ++expert) {
            bank.bias(rank, expert)[0] = 1.0;
            bank.bias(rank, expert)[1] = 1.0;
        }
    }
    moe::EpMoE engine(config, 2);
    const moe::ForwardResult forward =
        engine.forward(inputs, logits, bank);
    CHECK(forward.routings[0].capacity == 2);
    CHECK(forward.routings[0].accepted_counts[0] == 2);
    CHECK(forward.routings[0].accepted_counts[1] == 2);
    CHECK(forward.routings[1].accepted_counts[0] == 0);
    CHECK(forward.routings[1].num_accepted[0] == 0);
    CHECK_NEAR(forward.outputs[0][0], 1.0, 1e-13);
    CHECK_NEAR(forward.outputs[0][2], 1.0, 1e-13);
    CHECK_NEAR(forward.outputs[1][0], 0.0, 0.0);
    CHECK_NEAR(forward.outputs[1][5], 0.0, 0.0);
    CHECK(forward.dispatch.ranks[0].expert_counts[0] == 2);
    CHECK(forward.dispatch.ranks[0].expert_counts[1] == 2);
}

void test_partial_capacity_drop() {
    moe::RouterConfig config;
    config.num_experts = 4;
    config.top_k = 2;
    config.num_ranks = 1;
    config.experts_per_rank = 4;
    config.dispatch_mode = moe::DispatchMode::FixedCapacity;
    config.capacity_factor = 0.5;

    const std::vector<double> logits = {
        10.0, 9.0, 0.0, 0.0,
        10.0, 9.0, 0.0, 0.0,
        10.0, 0.0, 9.0, 0.0,
        10.0, 0.0, 9.0, 0.0,
        10.0, 0.0, 0.0, 9.0,
        10.0, 0.0, 0.0, 9.0
    };
    const std::vector<std::vector<double>> inputs = {
        {
            0.1, 0.2, 0.2, 0.1, 0.3, 0.4,
            0.4, 0.3, 0.5, 0.6, 0.8, 0.7
        }
    };
    moe::AffineExpertBank bank(1, 4, 2);
    for (moe::Index expert = 0; expert < 4; ++expert) {
        bank.bias(0, expert)[0] = 1.0;
        bank.bias(0, expert)[1] = 1.0;
    }
    moe::EpMoE engine(config, 2);
    const moe::ForwardResult forward =
        engine.forward(inputs, {logits}, bank);
    CHECK(forward.routings[0].num_accepted[0] == 2);
    CHECK(forward.routings[0].num_accepted[1] == 2);
    CHECK(forward.routings[0].num_accepted[2] == 1);
    CHECK(forward.routings[0].num_accepted[5] == 1);
    CHECK_NEAR(forward.outputs[0][4],
               forward.routings[0].weights[5], 1e-13);
    CHECK_NEAR(forward.outputs[0][5],
               forward.routings[0].weights[5], 1e-13);
    CHECK(forward.outputs[0][6] > 0.0);
    CHECK_NEAR(forward.outputs[0][6],
               forward.routings[0].weights[5], 1e-13);
    CHECK_NEAR(forward.outputs[0][7],
               forward.routings[0].weights[5], 1e-13);
}

std::vector<std::vector<double>> make_variable_logits() {
    return {
        {
            5.0, 4.0, 3.0, 2.0, 1.0, 0.0,
            0.0, 5.0, 4.0, 3.0, 2.0, 1.0
        },
        {
            1.0, 2.0, 6.0, 3.0, 0.0, 4.0,
            6.0, 1.0, 2.0, 0.0, 5.0, 3.0,
            0.0, 3.0, 5.0, 2.0, 1.0, 6.0
        },
        {
            2.0, 4.0, 3.0, 6.0, 1.0, 5.0
        }
    };
}

void test_variable_rank_all_to_all_and_backward() {
    moe::RouterConfig config;
    config.num_experts = 6;
    config.top_k = 2;
    config.num_ranks = 3;
    config.experts_per_rank = 2;
    config.dispatch_mode = moe::DispatchMode::Dropless;
    config.softmax_mode = moe::SoftmaxMode::AfterTopK;

    const std::vector<std::vector<double>> inputs = {
        {0.1, 0.2, 0.3, 0.4, 0.5, 0.6},
        {0.6, 0.5, 0.4, 0.3, 0.2, 0.1, 1.0, 0.9, 0.8},
        {1.1, 1.2, 1.3}
    };
    const std::vector<std::vector<double>> logits = make_variable_logits();
    const std::vector<std::vector<double>> output_grads = {
        {0.5, -0.2, 0.1, 0.3, -0.4, 0.6},
        {0.2, 0.7, -0.3, 0.4, 0.1, -0.5, 0.8, -0.1, 0.2},
        {-0.6, 0.9, 0.3}
    };

    moe::AffineExpertBank bank_a(3, 2, 3);
    moe::AffineExpertBank bank_b(3, 2, 3);
    bank_a.initialize_random(42U);
    bank_b.initialize_random(42U);
    moe::EpMoE engine(config, 3);

    const moe::ForwardResult forward =
        engine.forward(inputs, logits, bank_a);
    const moe::ForwardResult reference =
        engine.reference_forward(inputs, logits, bank_a);
    CHECK(moe::all_close(forward.outputs, reference.outputs, 1e-12, 1e-12));
    CHECK(moe::max_abs_difference(forward.outputs, reference.outputs) < 1e-12);

    for (std::size_t source = 0; source < 3; ++source) {
        const moe::RankAllToAllState& source_state =
            forward.dispatch.ranks[source];
        moe::Index send_total = 0;
        for (const moe::Index count : source_state.send_counts) {
            send_total += count;
        }
        CHECK(send_total ==
              static_cast<moe::Index>(source_state.send_routes.size()));
        const std::size_t accepted_total = static_cast<std::size_t>(
            std::count(forward.routings[source].accepted.begin(),
                       forward.routings[source].accepted.end(),
                       static_cast<unsigned char>(1)));
        CHECK(static_cast<std::size_t>(send_total) == accepted_total);
        moe::Index displacement = 0;
        for (std::size_t target = 0; target < 3; ++target) {
            CHECK(source_state.send_displs[target] == displacement);
            displacement += source_state.send_counts[target];
            CHECK(forward.dispatch.ranks[target].recv_counts[source] ==
                  source_state.send_counts[target]);
        }
    }

    for (std::size_t rank = 0; rank < 3; ++rank) {
        const moe::RankAllToAllState& rank_state =
            forward.dispatch.ranks[rank];
        moe::Index recv_total = 0;
        moe::Index displacement = 0;
        for (std::size_t source = 0; source < 3; ++source) {
            CHECK(rank_state.recv_displs[source] == displacement);
            displacement += rank_state.recv_counts[source];
            recv_total += rank_state.recv_counts[source];
        }
        CHECK(recv_total ==
              static_cast<moe::Index>(rank_state.recv_routes.size()));
        CHECK(rank_state.expert_offsets[0] == 0);
        CHECK(rank_state.expert_offsets.back() == recv_total);
        for (std::size_t position = 1;
             position < rank_state.expert_routes.size(); ++position) {
            CHECK(rank_state.expert_routes[position - 1].local_expert <=
                  rank_state.expert_routes[position].local_expert);
        }
        for (std::size_t position = 0;
             position < rank_state.expert_routes.size(); ++position) {
            const std::size_t recv_position =
                static_cast<std::size_t>(
                    rank_state.expert_to_recv[position]);
            CHECK(rank_state.recv_to_expert[recv_position] ==
                  static_cast<moe::Index>(position));
        }
    }

    const moe::BackwardResult backward =
        engine.backward(forward, output_grads, bank_a);
    const moe::BackwardResult reference_backward =
        engine.reference_backward(inputs, logits, output_grads, bank_b);
    CHECK(moe::all_close(backward.input_grads,
                         reference_backward.input_grads, 1e-11, 1e-11));
    CHECK(moe::all_close(backward.logit_grads,
                         reference_backward.logit_grads, 1e-11, 1e-11));
    CHECK(moe::all_close(backward.route_weight_grads,
                         reference_backward.route_weight_grads, 1e-11, 1e-11));
    CHECK(backward.expert_grads.size() == 3);
    for (std::size_t rank = 0; rank < 3; ++rank) {
        for (std::size_t expert = 0; expert < 2; ++expert) {
            CHECK_VECTOR_NEAR(backward.expert_grads[rank][expert].weight,
                              reference_backward.expert_grads[rank][expert].weight,
                              1e-11);
            CHECK_VECTOR_NEAR(backward.expert_grads[rank][expert].bias,
                              reference_backward.expert_grads[rank][expert].bias,
                              1e-11);
        }
    }
}

void test_empty_rank_shard() {
    moe::RouterConfig config;
    config.num_experts = 4;
    config.top_k = 2;
    config.num_ranks = 2;
    config.experts_per_rank = 2;
    config.dispatch_mode = moe::DispatchMode::Dropless;

    const std::vector<std::vector<double>> inputs = {
        {0.1, 0.2, 0.3, 0.4},
        {}
    };
    const std::vector<std::vector<double>> logits = {
        {3.0, 2.0, 1.0, 0.0, 0.0, 1.0, 2.0, 3.0},
        {}
    };
    const std::vector<std::vector<double>> output_grads = {
        {0.5, -0.5, 0.25, -0.25},
        {}
    };
    moe::AffineExpertBank bank_a(2, 2, 2);
    moe::AffineExpertBank bank_b(2, 2, 2);
    bank_a.initialize_random(99U);
    bank_b.initialize_random(99U);
    moe::EpMoE engine(config, 2);
    const moe::ForwardResult forward =
        engine.forward(inputs, logits, bank_a);
    const moe::ForwardResult reference =
        engine.reference_forward(inputs, logits, bank_a);
    CHECK(moe::all_close(forward.outputs, reference.outputs));
    CHECK(forward.outputs[1].empty());
    CHECK(forward.routings[1].num_tokens == 0);
    CHECK(forward.dispatch.ranks[1].send_routes.empty());
    CHECK(!forward.dispatch.ranks[1].recv_routes.empty());
    const moe::BackwardResult backward =
        engine.backward(forward, output_grads, bank_a);
    const moe::BackwardResult reference_backward =
        engine.reference_backward(inputs, logits, output_grads, bank_b);
    CHECK(moe::all_close(backward.input_grads,
                         reference_backward.input_grads, 1e-12, 1e-12));
    CHECK(backward.input_grads[1].empty());
}

void test_gate_gradient_finite_difference() {
    moe::RouterConfig config = base_config();
    const std::vector<double> logits = {
        3.0, 1.0, 0.0, -1.0,
        -0.5, 2.5, 1.0, 0.2
    };
    const std::vector<double> weight_gradients = {
        0.3, -0.2, 0.7, 0.4
    };

    for (const moe::SoftmaxMode mode :
         {moe::SoftmaxMode::AfterTopK, moe::SoftmaxMode::BeforeTopK}) {
        config.softmax_mode = mode;
        const moe::RoutingResult routing =
            moe::route_topk(logits, 2, config);
        std::vector<double> analytic;
        moe::topk_weight_backward(routing, weight_gradients, analytic);

        const double epsilon = 1e-6;
        for (std::size_t element = 0; element < logits.size(); ++element) {
            std::vector<double> plus = logits;
            std::vector<double> minus = logits;
            plus[element] += epsilon;
            minus[element] -= epsilon;
            const moe::RoutingResult plus_routing =
                moe::route_topk(plus, 2, config);
            const moe::RoutingResult minus_routing =
                moe::route_topk(minus, 2, config);
            CHECK(plus_routing.expert_ids == routing.expert_ids);
            CHECK(minus_routing.expert_ids == routing.expert_ids);
            double plus_loss = 0.0;
            double minus_loss = 0.0;
            for (std::size_t route = 0; route < weight_gradients.size();
                 ++route) {
                plus_loss += weight_gradients[route] *
                             plus_routing.weights[route];
                minus_loss += weight_gradients[route] *
                              minus_routing.weights[route];
            }
            const double numerical =
                (plus_loss - minus_loss) / (2.0 * epsilon);
            CHECK_NEAR(analytic[element], numerical, 2e-7);
        }
    }
}

void test_aux_loss_gradient_finite_difference() {
    moe::RouterConfig config = base_config();
    const std::vector<double> logits = {
        2.5, 1.0, 0.2, -0.7,
        -0.3, 2.1, 0.8, 0.1
    };
    const moe::RoutingResult routing =
        moe::route_topk(logits, 2, config);
    const moe::AuxLossResult auxiliary = moe::switch_aux_loss(routing);
    CHECK(auxiliary.loss > 0.0);

    const double epsilon = 1e-6;
    for (std::size_t element = 0; element < logits.size(); ++element) {
        std::vector<double> plus = logits;
        std::vector<double> minus = logits;
        plus[element] += epsilon;
        minus[element] -= epsilon;
        const moe::RoutingResult plus_routing =
            moe::route_topk(plus, 2, config);
        const moe::RoutingResult minus_routing =
            moe::route_topk(minus, 2, config);
        CHECK(plus_routing.expert_ids == routing.expert_ids);
        CHECK(minus_routing.expert_ids == routing.expert_ids);
        const double plus_loss = moe::switch_aux_loss(plus_routing).loss;
        const double minus_loss = moe::switch_aux_loss(minus_routing).loss;
        const double numerical =
            (plus_loss - minus_loss) / (2.0 * epsilon);
        CHECK_NEAR(auxiliary.logit_gradients[element], numerical, 2e-7);
    }
}

void test_callback_executor() {
    moe::RouterConfig config;
    config.num_experts = 2;
    config.top_k = 2;
    config.num_ranks = 1;
    config.experts_per_rank = 2;
    config.dispatch_mode = moe::DispatchMode::Dropless;

    const std::vector<std::vector<double>> inputs = {
        {0.25, -0.5, 0.75, 0.1}
    };
    const std::vector<std::vector<double>> logits = {
        {1.5, 0.2, 0.4, 1.0}
    };
    const std::vector<std::vector<double>> output_grads = {
        {0.4, -0.6, 0.2, 0.9}
    };
    auto forward_callback = [](moe::Index,
                               moe::Index,
                               std::size_t count,
                               const double* source,
                               double* destination) {
        std::copy(source, source + count * 2, destination);
    };
    auto backward_callback = [](moe::Index,
                                moe::Index,
                                std::size_t count,
                                const double*,
                                const double* output_gradient,
                                double* input_gradient) {
        std::copy(output_gradient, output_gradient + count * 2,
                  input_gradient);
    };
    moe::CallbackExpertExecutor executor(
        2, forward_callback, backward_callback);
    moe::EpMoE engine(config, 2);
    const moe::ForwardResult forward =
        engine.forward(inputs, logits, executor);
    const moe::ForwardResult reference =
        engine.reference_forward(inputs, logits, executor);
    CHECK(moe::all_close(forward.outputs, reference.outputs));
    const moe::BackwardResult backward =
        engine.backward(forward, output_grads, executor);
    CHECK_VECTOR_NEAR(backward.input_grads[0], output_grads[0], 1e-13);
}

void test_input_and_parameter_gradients_finite_difference() {
    moe::RouterConfig config;
    config.num_experts = 2;
    config.top_k = 2;
    config.num_ranks = 1;
    config.experts_per_rank = 2;
    config.dispatch_mode = moe::DispatchMode::Dropless;

    const std::vector<std::vector<double>> inputs = {
        {0.2, -0.3, 0.7, 0.1}
    };
    const std::vector<std::vector<double>> logits = {
        {2.0, 0.5, -0.2, 1.8}
    };
    const std::vector<std::vector<double>> output_grads = {
        {0.5, -1.0, 0.2, 0.8}
    };

    moe::AffineExpertBank bank(1, 2, 2);
    bank.initialize_random(7U);
    moe::EpMoE engine(config, 2);
    const moe::ForwardResult forward =
        engine.forward(inputs, logits, bank);
    const moe::BackwardResult backward =
        engine.backward(forward, output_grads, bank);

    auto loss_for = [&engine, &logits, &output_grads, &bank](
                        const std::vector<std::vector<double>>& candidate) {
        const moe::ForwardResult result =
            engine.forward(candidate, logits, bank);
        double loss = 0.0;
        for (std::size_t rank = 0; rank < result.outputs.size(); ++rank) {
            for (std::size_t element = 0;
                 element < result.outputs[rank].size(); ++element) {
                loss += result.outputs[rank][element] *
                        output_grads[rank][element];
            }
        }
        return loss;
    };

    const double epsilon = 1e-6;
    for (std::size_t element = 0; element < inputs[0].size(); ++element) {
        std::vector<std::vector<double>> plus = inputs;
        std::vector<std::vector<double>> minus = inputs;
        plus[0][element] += epsilon;
        minus[0][element] -= epsilon;
        const double numerical =
            (loss_for(plus) - loss_for(minus)) / (2.0 * epsilon);
        CHECK_NEAR(backward.input_grads[0][element], numerical, 3e-7);
    }

    for (moe::Index expert = 0; expert < 2; ++expert) {
        std::vector<double>& weight = bank.weight(0, expert);
        for (std::size_t element = 0; element < weight.size(); ++element) {
            const double original = weight[element];
            weight[element] = original + epsilon;
            const double plus_loss = loss_for(inputs);
            weight[element] = original - epsilon;
            const double minus_loss = loss_for(inputs);
            weight[element] = original;
            const double numerical =
                (plus_loss - minus_loss) / (2.0 * epsilon);
            CHECK_NEAR(backward.expert_grads[0][expert].weight[element],
                       numerical, 3e-7);
        }
        std::vector<double>& offset = bank.bias(0, expert);
        for (std::size_t element = 0; element < offset.size(); ++element) {
            const double original = offset[element];
            offset[element] = original + epsilon;
            const double plus_loss = loss_for(inputs);
            offset[element] = original - epsilon;
            const double minus_loss = loss_for(inputs);
            offset[element] = original;
            const double numerical =
                (plus_loss - minus_loss) / (2.0 * epsilon);
            CHECK_NEAR(backward.expert_grads[0][expert].bias[element],
                       numerical, 3e-7);
        }
    }
}

}  // namespace

int main() {
    test_topk_determinism_and_softmax();
    test_group_limited_greedy();
    test_fixed_capacity_and_zero_padding();
    test_global_capacity_across_ranks();
    test_partial_capacity_drop();
    test_variable_rank_all_to_all_and_backward();
    test_empty_rank_shard();
    test_gate_gradient_finite_difference();
    test_aux_loss_gradient_finite_difference();
    test_callback_executor();
    test_input_and_parameter_gradients_finite_difference();

    if (g_failures != 0) {
        std::cerr << g_failures << " test checks failed\n";
        return 1;
    }
    std::cout << "All MoE tests passed\n";
    return 0;
}
