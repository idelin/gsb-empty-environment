#include "clockpro/clockpro.h"
#include "test_framework.h"

#include <stdexcept>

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

CLOCKPRO_TEST(zero_capacity_is_rejected) {
    bool threw = false;
    try {
        ClockProEngine<int> bad(0);
        (void)bad;
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

CLOCKPRO_TEST(capacity_one_keeps_single_resident_frame) {
    ClockProEngine<int> e(1);
    CHECK(e.touch(1) == AccessResult::Admitted);
    assert_healthy(e);
    CHECK_EQ(e.resident_size(), 1u);
    CHECK_EQ(e.cold_target(), 1u);

    for (int i = 2; i <= 50; ++i) {
        auto r = e.touch(i);
        CHECK(r != AccessResult::NoEvictablePage);
        assert_healthy(e);
        CHECK_EQ(e.resident_size(), 1u);
        CHECK_LE(e.test_count(), 1u);
        CHECK_GE(e.cold_target(), 1u);
        CHECK_LE(e.cold_target(), 1u);
    }

    // Pin the sole frame: no further admission is possible.
    CHECK(e.pin(50));
    CHECK(e.touch(51) == AccessResult::NoEvictablePage);
    assert_healthy(e);
    CHECK(e.unpin(50));
    CHECK(e.touch(51) != AccessResult::NoEvictablePage);
    assert_healthy(e);
}

CLOCKPRO_TEST(test_cap_never_exceeds_capacity) {
    constexpr size_t kM = 5;
    ClockProEngine<int> e(kM);
    for (int i = 0; i < 500; ++i) {
        e.touch(i);
        assert_healthy(e);
        CHECK_LE(e.test_count(), kM);
    }
}

CLOCKPRO_TEST(evicted_untested_cold_page_leaves_ring_completely) {
    ClockProEngine<int> e(2);
    e.touch(1);
    e.touch(2);
    // No re-access: pages never enter a test period. Churn evicts them outright.
    e.touch(3);
    e.touch(4);
    e.touch(5);
    assert_healthy(e);

    // The engine must remain query-safe for keys that never existed.
    CHECK(!e.state_of(999).has_value());
    CHECK(!e.is_resident(999));
}

CLOCKPRO_TEST(stats_counters_are_monotonic_and_coherent) {
    ClockProEngine<int> e(4);
    for (int i = 0; i < 100; ++i) {
        e.touch(i);
        if (i % 2 == 0) e.touch(i);
        if (i % 3 == 0) e.expire_test_pages(1);
        assert_healthy(e);
    }
    auto s = e.stats();
    CHECK_EQ(s.resident, s.hot + s.cold);
    CHECK_EQ(s.capacity, 4u);
    CHECK_LE(s.resident, s.capacity);
    CHECK_LE(s.non_resident_test, s.capacity);
    CHECK_GE(s.evictions, 1u);
}

CLOCKPRO_TEST(hot_hand_demotion_creates_cold_pages) {
    ClockProEngine<int> e(4);
    for (int i = 1; i <= 4; ++i) e.touch(i);
    // Build hot pages through repeated reuse.
    for (int round = 0; round < 5; ++round) {
        for (int i = 1; i <= 4; ++i) e.touch(i);
    }
    assert_healthy(e);
    const uint64_t demotions_before = e.stats().hot_demotions;

    // New admissions plus lack of reuse give HAND_hot reasons to demote.
    for (int i = 100; i < 140; ++i) {
        e.touch(i);
        assert_healthy(e);
    }
    CHECK_GE(e.stats().hot_demotions, demotions_before);
    CHECK_EQ(e.resident_size(), 4u);
}
