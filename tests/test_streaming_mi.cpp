#include "streaming_mi.hpp"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace {

int failures = 0;

void fail(const char* expression, const char* file, int line,
          const char* message = nullptr) {
    ++failures;
    std::cerr << file << ':' << line << ": check failed: " << expression;
    if (message != nullptr) {
        std::cerr << " (" << message << ')';
    }
    std::cerr << '\n';
}

#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            fail(#condition, __FILE__, __LINE__);                            \
        }                                                                    \
    } while (false)

#define CHECK_NEAR(actual, expected, tolerance)                              \
    do {                                                                     \
        const long double check_actual = (actual);                           \
        const long double check_expected = (expected);                       \
        const long double check_tolerance = (tolerance);                     \
        if (std::fabs(check_actual - check_expected) > check_tolerance) {    \
            std::cerr << __FILE__ << ':' << __LINE__                         \
                      << ": expected " << static_cast<double>(check_expected) \
                      << " but got " << static_cast<double>(check_actual)     \
                      << " (tolerance "                                       \
                      << static_cast<double>(check_tolerance) << ")\n";       \
            fail(#actual " ~= " #expected, __FILE__, __LINE__);              \
        }                                                                    \
    } while (false)

constexpr long double kEps = 1.0e-12L;

template <class X, class Y, class W>
void add_events(streaming_mi::MutualInformation<X, Y, W>& stats,
                const std::vector<std::tuple<X, Y, W>>& events) {
    for (const auto& [x, y, w] : events) {
        stats.add(x, y, w);
    }
}

template <class X, class Y, class Z, class W>
void add_events(streaming_mi::ConditionalMutualInformation<X, Y, Z, W>& stats,
                const std::vector<std::tuple<X, Y, Z, W>>& events) {
    for (const auto& [x, y, z, w] : events) {
        stats.add(x, y, z, w);
    }
}

template <class X, class Y, class W>
void check_results_equal(
    const streaming_mi::MutualInformation<X, Y, W>& a,
    const streaming_mi::MutualInformation<X, Y, W>& b,
    const char* message) {
    const auto left = a.result();
    const auto right = b.result();
    CHECK(left.mutual_information == right.mutual_information);
    CHECK(left.entropy_x == right.entropy_x);
    CHECK(left.entropy_y == right.entropy_y);
    CHECK(left.conditional_entropy_x_given_y ==
          right.conditional_entropy_x_given_y);
    CHECK(left.conditional_entropy_y_given_x ==
          right.conditional_entropy_y_given_x);
    CHECK(left.diagnostics.observations ==
          right.diagnostics.observations);
    CHECK(left.diagnostics.active_joint_buckets ==
          right.diagnostics.active_joint_buckets);
    CHECK(left.diagnostics.exactly_independent ==
          right.diagnostics.exactly_independent);
    CHECK(left.diagnostics.lower_bound_clamped ==
          right.diagnostics.lower_bound_clamped);
    CHECK(left.diagnostics.upper_bound_clamped ==
          right.diagnostics.upper_bound_clamped);
    CHECK(left.diagnostics.unclamped_value ==
          right.diagnostics.unclamped_value);
    CHECK(left.diagnostics.lower_bound == right.diagnostics.lower_bound);
    CHECK(left.diagnostics.upper_bound == right.diagnostics.upper_bound);
    CHECK(left.diagnostics.lower_clamp_amount ==
          right.diagnostics.lower_clamp_amount);
    CHECK(left.diagnostics.upper_clamp_amount ==
          right.diagnostics.upper_clamp_amount);
    if (left.mutual_information != right.mutual_information) {
        std::cerr << "  result mismatch: " << message << '\n';
    }
}

template <class X, class Y, class Z, class W>
void check_results_equal(
    const streaming_mi::ConditionalMutualInformation<X, Y, Z, W>& a,
    const streaming_mi::ConditionalMutualInformation<X, Y, Z, W>& b,
    const char* message) {
    const auto left = a.result();
    const auto right = b.result();
    CHECK(left.conditional_mutual_information ==
          right.conditional_mutual_information);
    CHECK(left.entropy_z == right.entropy_z);
    CHECK(left.conditional_entropy_x_given_z ==
          right.conditional_entropy_x_given_z);
    CHECK(left.conditional_entropy_y_given_z ==
          right.conditional_entropy_y_given_z);
    CHECK(left.diagnostics.active_joint_buckets ==
          right.diagnostics.active_joint_buckets);
    CHECK(left.diagnostics.exactly_independent ==
          right.diagnostics.exactly_independent);
    CHECK(left.diagnostics.lower_bound_clamped ==
          right.diagnostics.lower_bound_clamped);
    CHECK(left.diagnostics.upper_bound_clamped ==
          right.diagnostics.upper_bound_clamped);
    CHECK(left.diagnostics.unclamped_value ==
          right.diagnostics.unclamped_value);
    CHECK(left.diagnostics.upper_bound == right.diagnostics.upper_bound);
    if (left.conditional_mutual_information !=
        right.conditional_mutual_information) {
        std::cerr << "  result mismatch: " << message << '\n';
    }
}

void test_basic_mutual_information() {
    streaming_mi::MutualInformation<std::uint64_t, std::uint64_t, long double>
        independent;
    independent.add(0, 0, 1.0L);
    independent.add(0, 1, 1.0L);
    independent.add(1, 0, 1.0L);
    independent.add(1, 1, 1.0L);
    const auto independent_result = independent.result();
    CHECK(independent_result.mutual_information == 0.0L);
    CHECK(independent_result.diagnostics.exactly_independent);
    CHECK_NEAR(independent_result.entropy_x, 1.0L, kEps);
    CHECK_NEAR(independent_result.entropy_y, 1.0L, kEps);
    CHECK_NEAR(independent_result.conditional_entropy_x_given_y, 1.0L,
               kEps);

    streaming_mi::MutualInformation<std::uint64_t, std::uint64_t, long double>
        perfectly_dependent;
    perfectly_dependent.add(0, 0, 2.0L);
    perfectly_dependent.add(1, 1, 2.0L);
    const auto dependent_result = perfectly_dependent.result();
    CHECK_NEAR(dependent_result.mutual_information, 1.0L, kEps);
    CHECK_NEAR(dependent_result.conditional_entropy_x_given_y, 0.0L, kEps);
    CHECK(!dependent_result.diagnostics.exactly_independent);
    CHECK(dependent_result.mutual_information <=
          std::min(dependent_result.entropy_x, dependent_result.entropy_y) +
              kEps);

    streaming_mi::MutualInformation<std::uint64_t, std::uint64_t, long double>
        const_x;
    const_x.add(7, 0, 3.0L);
    const_x.add(7, 1, 1.0L);
    const auto const_result = const_x.result();
    CHECK(const_result.mutual_information == 0.0L);
    CHECK(const_result.entropy_x == 0.0L);
    CHECK_NEAR(const_result.entropy_y, 0.81127812445913283L, kEps);

    streaming_mi::MutualInformation<std::uint64_t, std::uint64_t, long double>
        self;
    self.add(0, 0, 1.0L);
    self.add(1, 1, 2.0L);
    self.add(2, 2, 3.0L);
    const auto self_result = self.result();
    CHECK_NEAR(self_result.mutual_information, self_result.entropy_x, kEps);
    CHECK_NEAR(self_result.entropy_x, self_result.entropy_y, kEps);
    CHECK_NEAR(self_result.mutual_information,
               1.4591479170272448L, kEps);
}

void test_symmetry_and_bounds() {
    streaming_mi::MutualInformation<std::uint64_t, std::uint64_t, long double>
        xy;
    streaming_mi::MutualInformation<std::uint64_t, std::uint64_t, long double>
        yx;
    const std::vector<std::tuple<std::uint64_t, std::uint64_t, long double>>
        events = {
            {0, 5, 1.0e-120L}, {0, 6, 3.0L},    {1, 5, 2.0L},
            {1, 6, 1.0e80L},   {2, 5, 4.0e-40L}, {2, 6, 7.0L},
            {3, 5, 9.0L},      {3, 6, 1.0L},
        };
    for (const auto& [x, y, w] : events) {
        xy.add(x, y, w);
        yx.add(y, x, w);
    }
    const auto a = xy.result();
    const auto b = yx.result();
    CHECK(a.mutual_information == b.mutual_information);
    CHECK(a.entropy_x == b.entropy_y);
    CHECK(a.entropy_y == b.entropy_x);
    CHECK(a.mutual_information >= 0.0L);
    CHECK(a.mutual_information <=
          std::min(a.entropy_x, a.entropy_y) + kEps);
    CHECK(std::isfinite(static_cast<double>(a.mutual_information)));
}

void test_scale_invariance() {
    const std::vector<std::tuple<std::uint64_t, std::uint64_t, long double>>
        base = {
            {0, 0, 1.0L}, {0, 1, 2.0L}, {1, 0, 3.0L},
            {1, 1, 5.0L}, {2, 1, 7.0L}, {2, 2, 11.0L},
        };
    streaming_mi::MutualInformation<std::uint64_t, std::uint64_t, long double>
        original;
    add_events(original, base);

    for (int exponent : {-900, -100, -40, 40, 100, 900}) {
        const long double factor = std::ldexp(1.0L, exponent);
        std::vector<std::tuple<std::uint64_t, std::uint64_t, long double>>
            scaled;
        scaled.reserve(base.size());
        for (const auto& [x, y, w] : base) {
            scaled.emplace_back(x, y, w * factor);
        }
        streaming_mi::MutualInformation<std::uint64_t, std::uint64_t,
                                        long double>
            other;
        add_events(other, scaled);
        check_results_equal(original, other,
                            "power-of-two weight scaling must be exact");
    }

    // Non-binary scaling cannot be exact for every rounded input weight, but
    // the estimator must remain numerically stable.
    std::vector<std::tuple<std::uint64_t, std::uint64_t, long double>> scaled;
    scaled.reserve(base.size());
    for (const auto& [x, y, w] : base) {
        scaled.emplace_back(x, y, w * 7.125L);
    }
    streaming_mi::MutualInformation<std::uint64_t, std::uint64_t, long double>
        other;
    add_events(other, scaled);
    CHECK_NEAR(original.mutual_information(), other.mutual_information(),
               1.0e-12L);
}

void test_merge_topologies() {
    std::vector<std::tuple<std::uint64_t, std::uint64_t, long double>> events;
    for (std::uint64_t i = 0; i < 97; ++i) {
        const std::uint64_t x = i % 7U;
        const std::uint64_t y = (i * 11U + 3U) % 5U;
        const long double weight =
            std::ldexp(1.0L, static_cast<int>(i % 31U) - 15) +
            0.25L * static_cast<long double>(i % 4U);
        events.emplace_back(x, y, weight);
        events.emplace_back(x, y, weight / 3.0L);
    }

    streaming_mi::MutualInformation<std::uint64_t, std::uint64_t, long double>
        single_pass;
    add_events(single_pass, events);

    streaming_mi::MutualInformation<std::uint64_t, std::uint64_t, long double>
        reverse_pass;
    for (auto it = events.rbegin(); it != events.rend(); ++it) {
        reverse_pass.add(std::get<0>(*it), std::get<1>(*it),
                         std::get<2>(*it));
    }
    check_results_equal(single_pass, reverse_pass,
                        "insertion order must not matter");
    CHECK(single_pass.joint_counts() == reverse_pass.joint_counts());

    std::vector<streaming_mi::MutualInformation<std::uint64_t, std::uint64_t,
                                                long double>>
        shards(4);
    for (std::size_t i = 0; i < events.size(); ++i) {
        const auto& [x, y, w] = events[i];
        shards[i % shards.size()].add(x, y, w);
    }

    auto left_fold = shards[0];
    for (std::size_t i = 1; i < shards.size(); ++i) {
        left_fold.merge(shards[i]);
    }

    auto tree = shards[0] + shards[1];
    auto tree_right = shards[2] + shards[3];
    tree.merge(tree_right);

    auto right_fold = shards[3];
    for (std::size_t i = shards.size() - 1; i != 0; --i) {
        right_fold.merge(shards[i - 1]);
    }

    check_results_equal(single_pass, left_fold,
                        "left-fold shard merge must match single pass");
    check_results_equal(single_pass, tree,
                        "binary-tree shard merge must match single pass");
    check_results_equal(single_pass, right_fold,
                        "right-fold shard merge must match single pass");
    CHECK(single_pass.joint_counts() == left_fold.joint_counts());
    CHECK(single_pass.joint_counts() == tree.joint_counts());
    CHECK(single_pass.joint_counts() == right_fold.joint_counts());
}

void test_conditional_mutual_information() {
    streaming_mi::ConditionalMutualInformation<std::uint64_t, std::uint64_t,
                                               std::uint64_t, long double>
        independent;
    for (std::uint64_t z = 0; z < 2; ++z) {
        for (std::uint64_t x = 0; x < 2; ++x) {
            for (std::uint64_t y = 0; y < 2; ++y) {
                const std::uint64_t ax = (x == 0) ? (1 + z) : 2;
                const std::uint64_t by = (y == 0) ? 2 : (1 + z);
                independent.add(x, y, z,
                                static_cast<long double>(ax * by));
            }
        }
    }
    const auto independent_result = independent.result();
    CHECK(independent_result.conditional_mutual_information == 0.0L);
    CHECK(independent_result.diagnostics.exactly_independent);
    CHECK(independent_result.conditional_entropy_x_given_z > 0.0L);
    CHECK(independent_result.conditional_entropy_y_given_z > 0.0L);

    streaming_mi::ConditionalMutualInformation<std::uint64_t, std::uint64_t,
                                               std::uint64_t, long double>
        dependent;
    for (std::uint64_t x = 0; x < 2; ++x) {
        dependent.add(x, x, 0, 1.0L);
        dependent.add(x, 1U - x, 1, 1.0L);
    }
    const auto dependent_result = dependent.result();
    CHECK_NEAR(dependent_result.conditional_mutual_information, 1.0L, kEps);
    CHECK(!dependent_result.diagnostics.exactly_independent);
    CHECK(dependent_result.conditional_mutual_information <=
          std::min(dependent_result.conditional_entropy_x_given_z,
                   dependent_result.conditional_entropy_y_given_z) +
              kEps);

    streaming_mi::ConditionalMutualInformation<std::uint64_t, std::uint64_t,
                                               std::uint64_t, long double>
        swapped;
    for (std::uint64_t x = 0; x < 2; ++x) {
        swapped.add(x, x, 0, 1.0L);
        swapped.add(1U - x, x, 1, 1.0L);
    }
    CHECK(dependent_result.conditional_mutual_information ==
          swapped.result().conditional_mutual_information);

    streaming_mi::ConditionalMutualInformation<std::uint64_t, std::uint64_t,
                                               std::uint64_t, long double>
        asymmetric_xy;
    streaming_mi::ConditionalMutualInformation<std::uint64_t, std::uint64_t,
                                               std::uint64_t, long double>
        asymmetric_yx;
    const std::vector<std::tuple<std::uint64_t, std::uint64_t, std::uint64_t,
                                 long double>>
        asymmetric = {
            {0, 0, 0, 1.0e-80L}, {0, 1, 0, 2.0L}, {1, 0, 0, 3.0L},
            {1, 1, 1, 5.0L},     {2, 0, 1, 7.0L}, {2, 1, 1, 11.0L},
        };
    for (const auto& [x, y, z, w] : asymmetric) {
        asymmetric_xy.add(x, y, z, w);
        asymmetric_yx.add(y, x, z, w);
    }
    CHECK(asymmetric_xy.result().conditional_mutual_information ==
          asymmetric_yx.result().conditional_mutual_information);
}

void test_conditional_merge_topologies() {
    std::vector<std::tuple<std::uint64_t, std::uint64_t, std::uint64_t,
                           long double>>
        events;
    for (std::uint64_t i = 0; i < 89; ++i) {
        events.emplace_back(i % 3U, (i / 3U) % 4U, i % 5U,
                            std::ldexp(1.0L, static_cast<int>(i % 23U) - 11) +
                                static_cast<long double>(i % 3U));
    }
    using Stats = streaming_mi::ConditionalMutualInformation<
        std::uint64_t, std::uint64_t, std::uint64_t, long double>;
    Stats full;
    add_events(full, events);

    std::vector<Stats> shards(5);
    for (std::size_t i = 0; i < events.size(); ++i) {
        const auto& [x, y, z, w] = events[i];
        shards[i % shards.size()].add(x, y, z, w);
    }
    Stats left = shards[0];
    for (std::size_t i = 1; i < shards.size(); ++i) {
        left.merge(shards[i]);
    }
    Stats tree = (shards[0] + shards[1]) + (shards[2] + shards[3] + shards[4]);
    check_results_equal(full, left, "CMI left-fold merge");
    check_results_equal(full, tree, "CMI arbitrary-tree merge");
    CHECK(full.joint_counts() == left.joint_counts());
    CHECK(full.joint_counts() == tree.joint_counts());
}

void test_random_conditional_invariants() {
    std::uint64_t random_state = 0xd1b54a32d192ed03ULL;
    auto next = [&random_state]() {
        random_state ^= random_state << 7;
        random_state ^= random_state >> 9;
        random_state ^= random_state << 8;
        return random_state;
    };
    using Stats = streaming_mi::ConditionalMutualInformation<
        std::uint64_t, std::uint64_t, std::uint64_t, long double>;
    std::vector<std::tuple<std::uint64_t, std::uint64_t, std::uint64_t,
                           long double>>
        events;
    for (int i = 0; i < 240; ++i) {
        const std::uint64_t x = next() % 7U;
        const std::uint64_t y = next() % 5U;
        const std::uint64_t z = next() % 4U;
        const int exponent = static_cast<int>(next() % 1201U) - 600;
        const long double weight =
            1.0L + static_cast<long double>(next() % 100U) / 100.0L;
        events.emplace_back(x, y, z, std::ldexp(weight, exponent));
    }
    Stats full;
    add_events(full, events);
    std::vector<Stats> shards(7);
    for (std::size_t i = 0; i < events.size(); ++i) {
        const auto& [x, y, z, w] = events[i];
        shards[i % shards.size()].add(x, y, z, w);
    }
    while (shards.size() > 1U) {
        const std::size_t a = next() % shards.size();
        Stats picked = std::move(shards[a]);
        shards.erase(shards.begin() + static_cast<std::ptrdiff_t>(a));
        const std::size_t b = next() % shards.size();
        shards[b].merge(picked);
    }
    check_results_equal(full, shards.front(),
                        "random CMI merge tree must equal single pass");
    CHECK(full.joint_counts() == shards.front().joint_counts());
    const auto result = full.result();
    CHECK(result.conditional_mutual_information >= 0.0L);
    CHECK(result.conditional_mutual_information <=
          std::min(result.conditional_entropy_x_given_z,
                   result.conditional_entropy_y_given_z) +
              kEps);
}

void test_sparse_state_and_zero_weights() {
    streaming_mi::MutualInformation<std::uint64_t, std::uint64_t, long double>
        stats;
    constexpr std::uint64_t n = 20000;
    for (std::uint64_t i = 0; i < n; ++i) {
        stats.add(i, i * 17U + 1U, 1.0L);
    }
    CHECK(stats.active_joint_buckets() == n);
    CHECK(stats.size() == n);
    stats.add(0, 1, 0.0L);
    CHECK(stats.active_joint_buckets() == n);
    CHECK(stats.zero_weight_observations() == 1);
    CHECK(stats.observations() == n);
    const auto sparse_result = stats.result();
    CHECK_NEAR(sparse_result.mutual_information,
               std::log2(static_cast<long double>(n)), 1.0e-10L);
    CHECK_NEAR(sparse_result.entropy_x,
               std::log2(static_cast<long double>(n)), 1.0e-10L);

    streaming_mi::MutualInformation<std::uint64_t, std::uint64_t, long double>
        repeated;
    for (int i = 0; i < 1000; ++i) {
        repeated.add(4, 9, 1.0L);
    }
    CHECK(repeated.active_joint_buckets() == 1);
    CHECK(repeated.observations() == 1000);
    CHECK(repeated.result().mutual_information == 0.0L);
}

void test_deterministic_diagnostics_and_extreme_weights() {
    streaming_mi::MutualInformation<std::uint64_t, std::uint64_t, long double>
        stats;
    stats.add(0, 0, std::ldexp(1.0L, -900));
    stats.add(0, 1, std::ldexp(1.0L, -200));
    stats.add(1, 0, std::ldexp(1.0L, 200));
    stats.add(1, 1, 1.0L);
    stats.add(2, 0, 3.0L);
    stats.add(2, 1, std::ldexp(1.0L, 700));

    const auto first = stats.result();
    const auto second = stats.result();
    CHECK(first.mutual_information == second.mutual_information);
    CHECK(first.entropy_x == second.entropy_x);
    CHECK(first.entropy_y == second.entropy_y);
    CHECK(first.diagnostics.unclamped_value ==
          second.diagnostics.unclamped_value);
    CHECK(first.mutual_information >= 0.0L);
    CHECK(first.mutual_information <=
          std::min(first.entropy_x, first.entropy_y) + kEps);
    CHECK(std::isfinite(static_cast<double>(first.mutual_information)));

    // An exact 2x2 product distribution with extreme but exactly
    // representable weights must report exactly zero.
    streaming_mi::MutualInformation<std::uint64_t, std::uint64_t, long double>
        exact;
    exact.add(0, 0, std::ldexp(3.0L, -500));
    exact.add(0, 1, std::ldexp(5.0L, -500));
    exact.add(1, 0, std::ldexp(7.0L, 500));
    exact.add(1, 1, std::ldexp(11.0L, 500));
    // This is not a product distribution; use a true product instead.
    streaming_mi::MutualInformation<std::uint64_t, std::uint64_t, long double>
        product;
    product.add(0, 0, 6.0L);
    product.add(0, 1, 10.0L);
    product.add(1, 0, 15.0L);
    product.add(1, 1, 25.0L);
    CHECK(product.result().mutual_information == 0.0L);
    CHECK(product.result().diagnostics.exactly_independent);
}

void test_random_merge_invariants() {
    std::uint64_t random_state = 0x9e3779b97f4a7c15ULL;
    auto next = [&random_state]() {
        random_state ^= random_state << 7;
        random_state ^= random_state >> 9;
        random_state ^= random_state << 8;
        return random_state;
    };
    std::vector<std::tuple<std::uint64_t, std::uint64_t, long double>> events;
    events.reserve(400);
    for (int i = 0; i < 400; ++i) {
        const std::uint64_t x = next() % 13U;
        const std::uint64_t y = next() % 11U;
        const int exponent = static_cast<int>(next() % 1601U) - 800;
        const long double fraction =
            1.0L + static_cast<long double>(next() % 1000U) / 1000.0L;
        events.emplace_back(x, y, std::ldexp(fraction, exponent));
    }
    using Stats = streaming_mi::MutualInformation<std::uint64_t, std::uint64_t,
                                                  long double>;
    Stats full;
    for (const auto& [x, y, w] : events) {
        full.add(x, y, w);
    }

    std::vector<Stats> shards(8);
    for (const auto& [x, y, w] : events) {
        shards[next() % shards.size()].add(x, y, w);
    }
    while (shards.size() > 1U) {
        const std::size_t a = next() % shards.size();
        Stats picked = std::move(shards[a]);
        shards.erase(shards.begin() + static_cast<std::ptrdiff_t>(a));
        const std::size_t b = next() % shards.size();
        shards[b].merge(picked);
    }
    check_results_equal(full, shards.front(),
                        "random merge tree must equal single pass");
    CHECK(full.joint_counts() == shards.front().joint_counts());
    const auto result = full.result();
    CHECK(result.mutual_information >= 0.0L);
    CHECK(result.mutual_information <=
          std::min(result.entropy_x, result.entropy_y) + kEps);
}

void test_integral_weights_are_exact() {
    using Stats = streaming_mi::MutualInformation<std::uint64_t,
                                                  std::uint64_t, std::uint64_t>;
    Stats a;
    Stats b;
    const std::uint64_t large = (std::uint64_t{1} << 63) + 12345U;
    a.add(0, 0, large);
    a.add(1, 1, large + 2U);
    a.add(0, 1, 7U);
    b.add(0, 1, 7U);
    b.add(1, 1, large + 2U);
    b.add(0, 0, large);
    CHECK(a.joint_counts() == b.joint_counts());
    check_results_equal(a, b, "integral weights must be associative");
    const auto result = a.result();
    CHECK(result.mutual_information >= 0.0L);
    CHECK(result.mutual_information <=
          std::min(result.entropy_x, result.entropy_y) + kEps);
}

void test_invalid_weights() {
    streaming_mi::MutualInformation<std::uint64_t, std::uint64_t, long double>
        stats;
    bool threw = false;
    try {
        stats.add(0, 0, -1.0L);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);

    threw = false;
    try {
        stats.add(0, 0, std::numeric_limits<long double>::infinity());
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

}  // namespace

int main() {
    test_basic_mutual_information();
    test_symmetry_and_bounds();
    test_scale_invariance();
    test_merge_topologies();
    test_conditional_mutual_information();
    test_conditional_merge_topologies();
    test_random_conditional_invariants();
    test_sparse_state_and_zero_weights();
    test_deterministic_diagnostics_and_extreme_weights();
    test_random_merge_invariants();
    test_integral_weights_are_exact();
    test_invalid_weights();

    if (failures != 0) {
        std::cerr << failures << " test check(s) failed\n";
        return 1;
    }
    std::cout << "all streaming_mi tests passed\n";
    return 0;
}
