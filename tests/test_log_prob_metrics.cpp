#include "gsb/log_prob_metrics.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace lpm = gsb::lpm;

namespace {

int g_failures = 0;

#define CHECK_TRUE(condition)                                                                   \
    do {                                                                                        \
        if (!(condition)) {                                                                     \
            std::printf("CHECK_TRUE failed at %s:%d: %s\n", __FILE__, __LINE__, #condition);    \
            ++g_failures;                                                                       \
        }                                                                                       \
    } while (0)

#define CHECK_NEAR(actual, expected, tolerance)                                                 \
    do {                                                                                        \
        const double check_actual_ = static_cast<double>(actual);                               \
        const double check_expected_ = static_cast<double>(expected);                           \
        const double check_delta_ = std::abs(check_actual_ - check_expected_);                  \
        if (!std::isfinite(check_actual_) || check_delta_ > static_cast<double>(tolerance)) {   \
            std::printf("CHECK_NEAR failed at %s:%d: %s = %.17g, expected %.17g, delta %.3g\n", \
                        __FILE__, __LINE__, #actual, check_actual_, check_expected_,           \
                        check_delta_);                                                          \
            ++g_failures;                                                                       \
        }                                                                                       \
    } while (0)

#define CHECK_THROWS(expression)                                                                \
    do {                                                                                        \
        bool threw_ = false;                                                                    \
        try {                                                                                   \
            (void)(expression);                                                                 \
        } catch (const std::exception&) {                                                       \
            threw_ = true;                                                                      \
        }                                                                                       \
        if (!threw_) {                                                                          \
            std::printf("CHECK_THROWS failed at %s:%d: %s\n", __FILE__, __LINE__, #expression);\
            ++g_failures;                                                                       \
        }                                                                                       \
    } while (0)

using Entry = lpm::LogEntry<std::int64_t>;
using Span = lpm::Span<const Entry>;

std::vector<Entry> shifted(const std::vector<Entry>& entries, double offset) {
    std::vector<Entry> result = entries;
    for (Entry& entry : result) entry.log_value += offset;
    return result;
}

const double* normalized_for(const lpm::RoutingResult<std::int64_t>& result,
                             std::int64_t key) {
    for (const Entry& entry : result.normalized_log_weights) {
        if (entry.key == key) return &entry.log_value;
    }
    return nullptr;
}

std::unordered_map<std::int64_t, double> normalized_map(
    const lpm::RoutingResult<std::int64_t>& result) {
    std::unordered_map<std::int64_t, double> map;
    map.reserve(result.normalized_log_weights.size() * 2);
    for (const Entry& entry : result.normalized_log_weights) {
        map.emplace(entry.key, entry.log_value);
    }
    return map;
}

double entropy_of_probabilities(const std::vector<double>& probabilities) {
    double result = 0.0;
    for (double probability : probabilities) {
        if (probability > 0.0) result -= probability * std::log(probability);
    }
    return result;
}

void test_extreme_log_range_and_offset_invariance() {
    const std::vector<double> extreme = {-1'000'000.0, 0.0, 1'000'000.0};
    const std::vector<double> shifted_up = {0.0, 1'000'000.0, 2'000'000.0};
    const std::vector<double> shifted_down = {-2'000'000.0, -1'000'000.0, 0.0};

    const std::vector<double> base_norm = lpm::normalized_log_weights(extreme);
    const std::vector<double> up_norm = lpm::normalized_log_weights(shifted_up);
    const std::vector<double> down_norm = lpm::normalized_log_weights(shifted_down);

    CHECK_TRUE(base_norm.size() == 3);
    CHECK_NEAR(base_norm[0], -2'000'000.0, 0.0);
    CHECK_NEAR(base_norm[1], -1'000'000.0, 0.0);
    CHECK_NEAR(base_norm[2], 0.0, 0.0);
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK_NEAR(up_norm[i], base_norm[i], 1e-9);
        CHECK_NEAR(down_norm[i], base_norm[i], 1e-9);
        CHECK_TRUE(std::isfinite(base_norm[i]));
    }
    CHECK_NEAR(lpm::entropy(extreme), 0.0, 1e-300);

    const std::vector<Entry> distribution = {
        {0, std::log(0.5)}, {1, std::log(0.3)}, {2, std::log(0.2)}};
    const double base_entropy = lpm::entropy(Span(distribution));
    for (double offset : {1'000'000.0, -1'000'000.0, 1'000'000'000.0}) {
        const std::vector<Entry> biased = shifted(distribution, offset);
        CHECK_NEAR(lpm::entropy(Span(biased)), base_entropy,
                   offset > 1e8 ? 1e-6 : 1e-10);
        const lpm::PairInformation same =
            lpm::compare_log_entries(Span(distribution), Span(biased));
        CHECK_TRUE(same.kl_divergence >= 0.0);
        CHECK_NEAR(same.kl_divergence, 0.0, offset > 1e8 ? 1e-10 : 1e-12);
        CHECK_NEAR(same.cross_entropy - same.entropy_p, same.kl_divergence, 1e-12);
    }
}

void test_known_entropy_and_pair_metrics() {
    const std::vector<double> logs = {std::log(0.5), std::log(0.25),
                                     std::log(0.25)};
    CHECK_NEAR(lpm::entropy(logs), 1.5 * lpm::kLn2, 1e-14);

    const std::vector<double> p = {std::log(0.9), std::log(0.1)};
    const std::vector<double> q = {std::log(0.8), std::log(0.2)};
    const lpm::PairInformation metrics = lpm::compare_aligned_log_distributions(
        p.data(), q.data(), p.size());
    const double expected_kl = 0.9 * std::log(0.9 / 0.8) +
                              0.1 * std::log(0.1 / 0.2);
    const double expected_cross = -0.9 * std::log(0.8) - 0.1 * std::log(0.2);
    CHECK_NEAR(metrics.entropy_p, entropy_of_probabilities({0.9, 0.1}), 1e-14);
    CHECK_NEAR(metrics.cross_entropy, expected_cross, 1e-14);
    CHECK_NEAR(metrics.kl_divergence, expected_kl, 1e-14);
    CHECK_TRUE(metrics.kl_divergence >= 0.0);
    CHECK_NEAR(metrics.cross_entropy - metrics.entropy_p,
               metrics.kl_divergence, 1e-14);

    const lpm::PairInformation self =
        lpm::compare_aligned_log_distributions(p.data(), p.data(), p.size());
    CHECK_NEAR(self.kl_divergence, 0.0, 0.0);
    CHECK_NEAR(self.cross_entropy, self.entropy_p, 1e-15);
}

void test_negative_infinity_limits_and_validation() {
    const std::vector<double> sparse_p = {0.0, lpm::kNegInfinity};
    const std::vector<double> uniform_q = {0.0, 0.0};

    CHECK_NEAR(lpm::entropy(sparse_p), 0.0, 0.0);
    const std::vector<double> normalized = lpm::normalized_log_weights(sparse_p);
    CHECK_NEAR(normalized[0], 0.0, 0.0);
    CHECK_TRUE(lpm::is_negative_infinity(normalized[1]));

    const lpm::PairInformation absorbed = lpm::compare_aligned_log_distributions(
        sparse_p.data(), uniform_q.data(), 2);
    CHECK_NEAR(absorbed.entropy_p, 0.0, 0.0);
    CHECK_NEAR(absorbed.cross_entropy, lpm::kLn2, 1e-15);
    CHECK_NEAR(absorbed.kl_divergence, lpm::kLn2, 1e-15);

    const std::vector<double> q_zero = {0.0, lpm::kNegInfinity};
    const lpm::PairInformation support_mismatch = lpm::compare_aligned_log_distributions(
        uniform_q.data(), q_zero.data(), 2);
    CHECK_TRUE(support_mismatch.infinite_divergence);
    CHECK_TRUE(std::isinf(support_mismatch.kl_divergence) &&
               support_mismatch.kl_divergence > 0.0);
    CHECK_TRUE(std::isfinite(lpm::log_add_exp(-1e6, 1e6)));

    CHECK_THROWS(lpm::entropy(std::vector<double>{0.0, std::nan("")}));
    CHECK_THROWS(lpm::entropy(std::vector<double>{0.0, lpm::kPosInfinity}));
    CHECK_THROWS(lpm::normalized_log_weights(
        std::vector<double>{lpm::kNegInfinity, lpm::kNegInfinity}));

    lpm::RoutingMerger<std::int64_t> merger;
    CHECK_THROWS(merger.add_expert_fragment(Span(std::vector<Entry>{
                                             {0, 0.0}, {1, std::nan("")}}),
                                         0.0));
    CHECK_THROWS(merger.add_expert_fragment(
        Span(std::vector<Entry>{{0, 0.0}}), lpm::kPosInfinity));
    CHECK_THROWS(merger.add_expert_fragment(
        Span(std::vector<Entry>{{0, 0.0}}), std::nan("")));
}

struct Fragment {
    double log_weight;
    std::vector<Entry> entries;
};

lpm::RoutingResult<std::int64_t> run_fragments(
    const std::vector<Fragment>& fragments, const std::vector<std::size_t>& order) {
    lpm::RoutingMerger<std::int64_t> merger;
    for (std::size_t index : order) {
        merger.add_expert_fragment(Span(fragments[index].entries),
                                   fragments[index].log_weight);
    }
    return merger.finish();
}

std::vector<std::size_t> identity_order(std::size_t n) {
    std::vector<std::size_t> order(n);
    for (std::size_t i = 0; i < n; ++i) order[i] = i;
    return order;
}

void test_routing_mixture_known_values_and_conditional_inequality() {
    std::vector<Fragment> fragments(2);
    fragments[0].log_weight = 0.0;
    fragments[0].entries = {{0, 0.0}, {1, 0.0}};  // uniform expert over 0,1
    fragments[1].log_weight = 0.0;
    fragments[1].entries = {{0, 0.0}};            // deterministic expert at 0

    const lpm::RoutingResult<std::int64_t> result =
        run_fragments(fragments, identity_order(fragments.size()));

    const double expected_key0 = std::log(0.75);
    const double expected_key1 = std::log(0.25);
    CHECK_NEAR(*normalized_for(result, 0), expected_key0, 1e-14);
    CHECK_NEAR(*normalized_for(result, 1), expected_key1, 1e-14);
    double probability_sum = 0.0;
    for (const Entry& entry : result.normalized_log_weights) {
        probability_sum += std::exp(entry.log_value);
    }
    CHECK_NEAR(probability_sum, 1.0, 1e-14);
    CHECK_NEAR(result.entropy, entropy_of_probabilities({0.75, 0.25}), 1e-14);
    CHECK_NEAR(result.conditional_entropy, 0.5 * lpm::kLn2, 1e-14);
    CHECK_TRUE(result.conditional_entropy <= result.entropy + 1e-15);
    CHECK_NEAR(result.routing_information,
               result.entropy - result.conditional_entropy, 1e-14);
    CHECK_NEAR(result.expert_weight_entropy, lpm::kLn2, 1e-14);
    CHECK_NEAR(result.conditional_expert_given_token,
               lpm::kLn2 + 0.5 * lpm::kLn2 -
                   entropy_of_probabilities({0.75, 0.25}),
               1e-14);

    // Two identical deterministic experts with huge different constant biases.
    std::vector<Fragment> identical(2);
    identical[0].log_weight = 1'000'000.0;
    identical[0].entries = {{7, 1'000'000.0 + 0.25}};
    identical[1].log_weight = -1'000'000.0;
    identical[1].entries = {{7, -1'000'000.0 - 0.25}};
    const lpm::RoutingResult<std::int64_t> same =
        run_fragments(identical, identity_order(2));
    CHECK_TRUE(same.normalized_log_weights.size() == 1);
    CHECK_NEAR(*normalized_for(same, 7), 0.0, 1e-12);
    CHECK_NEAR(std::exp(same.normalized_log_weights.front().log_value), 1.0, 1e-12);
    CHECK_NEAR(same.entropy, 0.0, 1e-12);
    CHECK_NEAR(same.conditional_entropy, 0.0, 1e-12);
}

void test_permutation_and_tree_merge_invariance() {
    std::mt19937_64 rng(20261210);
    std::uniform_int_distribution<int> key_distribution(0, 31);
    std::uniform_real_distribution<double> score_distribution(-30.0, 30.0);
    std::uniform_real_distribution<double> weight_distribution(-8.0, 8.0);

    std::vector<Fragment> fragments(28);
    for (Fragment& fragment : fragments) {
        fragment.log_weight = weight_distribution(rng);
        const int entry_count = 8 + static_cast<int>(rng() % 12);
        fragment.entries.reserve(static_cast<std::size_t>(entry_count));
        for (int i = 0; i < entry_count; ++i) {
            fragment.entries.push_back(
                {key_distribution(rng), score_distribution(rng)});
        }
    }

    const lpm::RoutingResult<std::int64_t> ordered =
        run_fragments(fragments, identity_order(fragments.size()));
    const auto ordered_map = normalized_map(ordered);

    std::vector<std::size_t> reverse_order = identity_order(fragments.size());
    std::reverse(reverse_order.begin(), reverse_order.end());
    const lpm::RoutingResult<std::int64_t> reversed =
        run_fragments(fragments, reverse_order);
    const auto reversed_map = normalized_map(reversed);

    std::vector<std::size_t> shuffled_order = identity_order(fragments.size());
    std::shuffle(shuffled_order.begin(), shuffled_order.end(), rng);
    const lpm::RoutingResult<std::int64_t> shuffled =
        run_fragments(fragments, shuffled_order);
    const auto shuffled_map = normalized_map(shuffled);

    std::vector<lpm::RoutingMerger<std::int64_t>> shards;
    for (std::size_t begin = 0; begin < fragments.size(); begin += 4) {
        lpm::RoutingMerger<std::int64_t> shard;
        for (std::size_t i = begin; i < std::min(begin + 4, fragments.size()); ++i) {
            shard.add_expert_fragment(Span(fragments[i].entries),
                                      fragments[i].log_weight);
        }
        shards.push_back(std::move(shard));
    }
    while (shards.size() > 1) {
        std::vector<lpm::RoutingMerger<std::int64_t>> next;
        next.reserve((shards.size() + 1) / 2);
        for (std::size_t i = 0; i < shards.size(); i += 2) {
            lpm::RoutingMerger<std::int64_t> merged = std::move(shards[i]);
            if (i + 1 < shards.size()) merged.merge(shards[i + 1]);
            next.push_back(std::move(merged));
        }
        shards = std::move(next);
    }
    const lpm::RoutingResult<std::int64_t> tree = shards.front().finish();
    const auto tree_map = normalized_map(tree);

    const std::vector<std::pair<const char*, const std::unordered_map<std::int64_t, double>*>>
        candidates = {{"reverse", &reversed_map},
                      {"shuffle", &shuffled_map},
                      {"tree", &tree_map}};
    for (const auto& candidate : candidates) {
        const auto& other = *candidate.second;
        CHECK_TRUE(other.size() == ordered_map.size());
        for (const auto& [key, value] : ordered_map) {
            auto it = other.find(key);
            CHECK_TRUE(it != other.end());
            if (it != other.end()) CHECK_NEAR(it->second, value, 1e-10);
        }
    }
    CHECK_NEAR(reversed.entropy, ordered.entropy, 1e-11);
    CHECK_NEAR(shuffled.entropy, ordered.entropy, 1e-11);
    CHECK_NEAR(tree.entropy, ordered.entropy, 1e-11);
    CHECK_NEAR(reversed.conditional_entropy, ordered.conditional_entropy, 1e-11);
    CHECK_NEAR(tree.conditional_entropy, ordered.conditional_entropy, 1e-11);
    CHECK_NEAR(reversed.expert_weight_entropy, ordered.expert_weight_entropy, 1e-11);
    CHECK_NEAR(tree.expert_weight_entropy, ordered.expert_weight_entropy, 1e-11);
    CHECK_NEAR(tree.conditional_expert_given_token,
               ordered.conditional_expert_given_token, 1e-11);
    CHECK_TRUE(ordered.conditional_entropy <= ordered.entropy + 1e-12);

    // Uniform huge common offset to every log score and every log weight.
    std::vector<Fragment> shifted_fragments = fragments;
    constexpr double kOffset = 1'000'000.0;
    for (Fragment& fragment : shifted_fragments) {
        fragment.log_weight += kOffset;
        for (Entry& entry : fragment.entries) entry.log_value += kOffset;
    }
    const lpm::RoutingResult<std::int64_t> shifted =
        run_fragments(shifted_fragments, identity_order(shifted_fragments.size()));
    const auto shifted_map = normalized_map(shifted);
    CHECK_TRUE(shifted_map.size() == ordered_map.size());
    for (const auto& [key, value] : ordered_map) {
        auto it = shifted_map.find(key);
        CHECK_TRUE(it != shifted_map.end());
        if (it != shifted_map.end()) CHECK_NEAR(it->second, value, 1e-8);
    }
    CHECK_NEAR(shifted.entropy, ordered.entropy, 1e-8);
    CHECK_NEAR(shifted.conditional_entropy, ordered.conditional_entropy, 1e-8);
    CHECK_NEAR(shifted.expert_weight_entropy, ordered.expert_weight_entropy, 1e-8);
}

void test_raw_shard_associativity() {
    std::mt19937_64 rng(77);
    std::vector<std::vector<Entry>> shards(16);
    for (auto& shard : shards) {
        for (int key = 0; key < 64; ++key) {
            shard.push_back({key, std::uniform_real_distribution<double>(-1e6, 1e6)(rng)});
        }
    }

    lpm::LogWeightAccumulator<std::int64_t> sequential;
    for (const auto& shard : shards) sequential.add_entries(Span(shard));
    const lpm::MergedDistribution<std::int64_t> sequential_result = sequential.finish();

    lpm::DenseLogAccumulator dense_sequential(64);
    for (const auto& shard : shards) {
        for (const Entry& entry : shard) {
            dense_sequential.add(static_cast<std::size_t>(entry.key),
                                 entry.log_value);
        }
    }
    const lpm::MergedDistribution<std::size_t> dense_result = dense_sequential.finish();
    CHECK_NEAR(dense_result.entropy, sequential_result.entropy, 1e-10);
    for (std::size_t i = 0; i < 64; ++i) {
        CHECK_NEAR(dense_result.log_weights[i].log_value,
                   sequential_result.log_weights[i].log_value, 1e-10);
    }

    std::vector<lpm::LogWeightAccumulator<std::int64_t>> parts;
    for (const auto& shard : shards) {
        lpm::LogWeightAccumulator<std::int64_t> part;
        part.add_entries(Span(shard));
        parts.push_back(std::move(part));
    }
    lpm::LogWeightAccumulator<std::int64_t> merged;
    for (auto& part : parts) merged.merge(part);
    const lpm::MergedDistribution<std::int64_t> merged_result = merged.finish();

    CHECK_TRUE(sequential_result.log_weights.size() == 64);
    CHECK_NEAR(sequential_result.entropy, merged_result.entropy, 1e-10);
    for (std::size_t i = 0; i < 64; ++i) {
        CHECK_TRUE(sequential_result.log_weights[i].key == merged_result.log_weights[i].key);
        CHECK_NEAR(sequential_result.log_weights[i].log_value,
                   merged_result.log_weights[i].log_value, 1e-10);
    }
}

void test_joint_conditional_entropy() {
    using JointEntry = lpm::JointLogEntry<int, int>;
    const std::vector<JointEntry> joint = {
        {0, 0, std::log(0.4)}, {0, 1, std::log(0.1)},
        {1, 0, std::log(0.2)}, {1, 1, std::log(0.3)}};
    const lpm::JointMetrics metrics = lpm::analyze_joint_log_distribution(
        lpm::Span<const JointEntry>(joint));

    const double expected_joint = entropy_of_probabilities({0.4, 0.1, 0.2, 0.3});
    const double expected_hx = entropy_of_probabilities({0.5, 0.5});
    const double expected_hy = entropy_of_probabilities({0.6, 0.4});
    const double expected_h_y_given_x =
        0.5 * entropy_of_probabilities({0.8, 0.2}) +
        0.5 * entropy_of_probabilities({0.4, 0.6});
    const double expected_h_x_given_y =
        0.6 * entropy_of_probabilities({2.0 / 3.0, 1.0 / 3.0}) +
        0.4 * entropy_of_probabilities({0.25, 0.75});

    CHECK_NEAR(metrics.joint_entropy, expected_joint, 1e-14);
    CHECK_NEAR(metrics.marginal_x_entropy, expected_hx, 1e-14);
    CHECK_NEAR(metrics.marginal_y_entropy, expected_hy, 1e-14);
    CHECK_NEAR(metrics.conditional_y_given_x, expected_h_y_given_x, 1e-13);
    CHECK_NEAR(metrics.conditional_x_given_y, expected_h_x_given_y, 1e-13);
    CHECK_TRUE(metrics.conditional_y_given_x <= metrics.marginal_y_entropy + 1e-15);
    CHECK_TRUE(metrics.conditional_x_given_y <= metrics.marginal_x_entropy + 1e-15);
    CHECK_NEAR(metrics.joint_entropy - metrics.marginal_x_entropy,
               metrics.conditional_y_given_x, 1e-12);
}

void test_random_pair_invariants() {
    std::mt19937_64 rng(424242);
    std::uniform_real_distribution<double> logits(-25.0, 25.0);
    for (int trial = 0; trial < 200; ++trial) {
        const int size = 1 + static_cast<int>(rng() % 40);
        std::vector<Entry> p;
        std::vector<Entry> q;
        p.reserve(static_cast<std::size_t>(size));
        q.reserve(static_cast<std::size_t>(size));
        for (int key = 0; key < size; ++key) {
            p.push_back({key, logits(rng)});
            q.push_back({key, logits(rng) + (trial % 7 == 0 ? 1'000'000.0 : 0.0)});
        }
        const lpm::PairInformation metrics =
            lpm::compare_log_entries(Span(p), Span(q));
        CHECK_TRUE(metrics.kl_divergence >= 0.0);
        CHECK_TRUE(std::isfinite(metrics.entropy_p));
        CHECK_TRUE(std::isfinite(metrics.cross_entropy));
        CHECK_NEAR(metrics.cross_entropy - metrics.entropy_p,
                   metrics.kl_divergence, 1e-10);

        // Independent straightforward reference for moderate logits.
        std::vector<double> p_logs;
        std::vector<double> q_logs;
        for (const Entry& entry : p) p_logs.push_back(entry.log_value);
        for (const Entry& entry : q) q_logs.push_back(entry.log_value);
        const std::vector<double> p_norm = lpm::normalized_log_weights(p_logs);
        const std::vector<double> q_norm = lpm::normalized_log_weights(q_logs);
        double expected_kl = 0.0;
        for (int i = 0; i < size; ++i) {
            const std::size_t index = static_cast<std::size_t>(i);
            const double probability = std::exp(p_norm[index]);
            expected_kl += probability * (p_norm[index] - q_norm[index]);
        }
        if (expected_kl < 0.0 && expected_kl > -1e-12) expected_kl = 0.0;
        CHECK_NEAR(metrics.kl_divergence, expected_kl, 1e-10);
    }
}

}  // namespace

int main() {
    test_extreme_log_range_and_offset_invariance();
    test_known_entropy_and_pair_metrics();
    test_negative_infinity_limits_and_validation();
    test_routing_mixture_known_values_and_conditional_inequality();
    test_permutation_and_tree_merge_invariance();
    test_raw_shard_associativity();
    test_joint_conditional_entropy();
    test_random_pair_invariants();

    if (g_failures == 0) {
        std::printf("All log_prob_metrics tests passed.\n");
        return 0;
    }
    std::printf("%d test check(s) failed.\n", g_failures);
    return 1;
}
