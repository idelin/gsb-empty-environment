#include "clockpro/clockpro.h"
#include "test_framework.h"

#include <set>
#include <string>

using clockpro::AccessResult;
using clockpro::ClockProEngine;
using clockpro::PageState;

namespace {

template <class E>
void assert_healthy(const E& e) {
    std::string err;
    if (!e.check_invariants(&err)) {
        throw std::runtime_error("invariant violation: " + err);
    }
}

} // namespace

CLOCKPRO_TEST(constructor_starts_empty_with_quota_equal_to_capacity) {
    ClockProEngine<int> e(8);
    assert_healthy(e);
    CHECK_EQ(e.capacity(), 8u);
    CHECK_EQ(e.resident_size(), 0u);
    CHECK_EQ(e.hot_count(), 0u);
    CHECK_EQ(e.cold_count(), 0u);
    CHECK_EQ(e.test_count(), 0u);
    CHECK_EQ(e.cold_target(), 8u);
}

CLOCKPRO_TEST(admission_fills_cold_region_up_to_capacity) {
    ClockProEngine<int> e(4);
    for (int i = 1; i <= 4; ++i) {
        CHECK(e.touch(i) == AccessResult::Admitted);
        assert_healthy(e);
        CHECK(e.is_resident(i));
        CHECK(e.state_of(i) == PageState::Cold);
    }
    CHECK_EQ(e.resident_size(), 4u);
    CHECK_EQ(e.cold_count(), 4u);

    // Fifth admission must evict a frame; resident size stays at M.
    CHECK(e.touch(5) != AccessResult::NoEvictablePage);
    assert_healthy(e);
    CHECK_EQ(e.resident_size(), 4u);
    CHECK_LE(e.test_count(), 4u);
}

CLOCKPRO_TEST(ring_contains_exactly_three_node_classes) {
    ClockProEngine<int> e(3);
    e.touch(1);
    e.touch(2);
    e.touch(3);
    e.touch(4); // forces an eviction, likely producing a test node
    assert_healthy(e);

    auto hot = e.keys_in_state(PageState::Hot);
    auto cold = e.keys_in_state(PageState::Cold);
    auto test = e.keys_in_state(PageState::NonResidentTest);
    CHECK_EQ(hot.size() + cold.size(), e.resident_size());
    CHECK_EQ(test.size(), e.test_count());

    std::set<int> all;
    for (int k : hot) all.insert(k);
    for (int k : cold) all.insert(k);
    for (int k : test) all.insert(k);
    CHECK_EQ(all.size(), hot.size() + cold.size() + test.size());
}

CLOCKPRO_TEST(repeated_access_promotes_cold_to_hot_via_test_period) {
    ClockProEngine<int> e(4);
    for (int i = 1; i <= 4; ++i) e.touch(i);
    assert_healthy(e);

    // Re-access every cold page: first sweep starts test periods, a second
    // re-access while on test promotes to hot.
    for (int round = 0; round < 3; ++round) {
        for (int i = 1; i <= 4; ++i) {
            if (e.is_resident(i)) e.touch(i);
            assert_healthy(e);
        }
    }
    CHECK_GT(e.hot_count(), 0u);
    CHECK_EQ(e.hot_count() + e.cold_count(), 4u);
}

CLOCKPRO_TEST(non_resident_test_hit_promotes_back_to_hot) {
    ClockProEngine<int> e(2);
    e.touch(1);
    e.touch(2);
    // Give page 1 a reuse signal so it enters its test period before eviction.
    e.touch(1);
    e.touch(3); // eviction pressure; page 1 or 2 becomes non-resident test.
    assert_healthy(e);

    const size_t mc_before = e.cold_target();
    auto state1 = e.state_of(1);
    if (state1 == PageState::NonResidentTest) {
        auto r = e.touch(1);
        CHECK(r == AccessResult::PromotedFromTest);
        assert_healthy(e);
        CHECK(e.state_of(1) == PageState::Hot);
        CHECK_GE(e.cold_target(), mc_before);
        CHECK_EQ(e.stats().test_hits, 1u);
    } else {
        // Page 2 was the victim; exercise the same path deterministically by
        // forcing page 1 into test state through repeated churn.
        e.touch(1);
        e.touch(4);
        assert_healthy(e);
        if (e.state_of(1) == PageState::NonResidentTest) {
            CHECK(e.touch(1) == AccessResult::PromotedFromTest);
            assert_healthy(e);
            CHECK(e.state_of(1) == PageState::Hot);
        }
    }
}

CLOCKPRO_TEST(test_hand_expiry_decrements_cold_target) {
    ClockProEngine<int> e(3);
    for (int i = 1; i <= 3; ++i) e.touch(i);
    for (int i = 1; i <= 3; ++i) e.touch(i); // start test periods

    // Churn until at least one non-resident test node exists.
    for (int i = 4; i <= 12 && e.test_count() == 0; ++i) {
        e.touch(i);
        assert_healthy(e);
    }
    if (e.test_count() > 0) {
        const size_t mc = e.cold_target();
        const size_t removed = e.expire_test_pages(1);
        CHECK_EQ(removed, 1u);
        assert_healthy(e);
        CHECK_EQ(e.stats().test_expiries, 1u);
        if (mc > 1) CHECK_EQ(e.cold_target(), mc - 1);
    }
}

CLOCKPRO_TEST(cold_target_always_bounded_by_one_and_capacity) {
    ClockProEngine<int> e(2);
    for (int i = 0; i < 200; ++i) {
        e.touch(i);
        if (i % 3 == 0) e.expire_test_pages(2);
        assert_healthy(e);
        CHECK_GE(e.cold_target(), 1u);
        CHECK_LE(e.cold_target(), e.capacity());
        CHECK_LE(e.test_count(), e.capacity());
    }
}

CLOCKPRO_TEST(string_keys_work_header_only) {
    ClockProEngine<std::string> e(2);
    CHECK(e.touch(std::string("page-a")) == AccessResult::Admitted);
    CHECK(e.touch(std::string("page-b")) == AccessResult::Admitted);
    CHECK(e.touch(std::string("page-a")) == AccessResult::Hit);
    e.touch(std::string("page-c"));
    assert_healthy(e);
    CHECK_EQ(e.resident_size(), 2u);
}
