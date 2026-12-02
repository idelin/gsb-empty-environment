#include "clockpro/clockpro.h"
#include "test_framework.h"

#include <set>
#include <vector>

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

CLOCKPRO_TEST(pinned_pages_are_never_evicted) {
    ClockProEngine<int> e(3);
    e.touch(1);
    e.touch(2);
    e.touch(3);
    CHECK(e.pin(1));
    CHECK(e.is_pinned(1));

    for (int i = 4; i <= 10; ++i) {
        auto r = e.touch(i);
        CHECK(r != AccessResult::NoEvictablePage);
        assert_healthy(e);
        CHECK(e.is_resident(1));
    }
    CHECK(e.unpin(1));
    CHECK(!e.is_pinned(1));
    assert_healthy(e);
}

CLOCKPRO_TEST(all_pinned_pool_rejects_new_admission_without_mutation) {
    ClockProEngine<int> e(2);
    e.touch(1);
    e.touch(2);
    CHECK(e.pin(1));
    CHECK(e.pin(2));

    auto r = e.touch(3);
    CHECK(r == AccessResult::NoEvictablePage);
    assert_healthy(e);
    CHECK_EQ(e.resident_size(), 2u);
    CHECK(!e.is_resident(3));

    CHECK(e.unpin(1));
    CHECK(e.touch(3) != AccessResult::NoEvictablePage);
    assert_healthy(e);
    CHECK_EQ(e.resident_size(), 2u);
}

CLOCKPRO_TEST(balanced_pin_unpin_keeps_counter_consistent) {
    ClockProEngine<int> e(4);
    for (int i = 1; i <= 4; ++i) e.touch(i);
    CHECK(e.pin(2));
    CHECK(e.pin(2));
    CHECK_EQ(e.pinned_count(), 1u);
    CHECK(!e.pin(99));        // unknown key
    CHECK(!e.unpin(99));      // unknown key
    CHECK(e.unpin(2));
    CHECK(e.is_pinned(2));    // one reference remains
    CHECK(e.unpin(2));
    CHECK(!e.is_pinned(2));
    CHECK(!e.unpin(2));       // underflow guarded
    assert_healthy(e);
}

CLOCKPRO_TEST(explicit_evict_refuses_pinned_and_nonresident) {
    ClockProEngine<int> e(2);
    e.touch(1);
    e.touch(2);
    CHECK(e.pin(1));
    CHECK(!e.evict(1));
    CHECK(e.evict(2));
    assert_healthy(e);
    CHECK(!e.is_resident(2));
    CHECK(!e.evict(42));
}

CLOCKPRO_TEST(dirty_pages_trigger_writeback_before_eviction) {
    ClockProEngine<int> e(3);
    std::vector<int> flushed;
    e.set_writeback_callback([&](const int& k) { flushed.push_back(k); });

    e.touch(1);
    e.touch(2);
    e.touch(3);
    CHECK(e.mark_dirty(1));
    CHECK(e.mark_dirty(3));

    // Churn until both dirty pages are evicted.
    for (int i = 4; i <= 30 && (e.is_resident(1) || e.is_resident(3)); ++i) {
        e.touch(i);
        assert_healthy(e);
    }
    CHECK(!e.is_resident(1) || e.state_of(1) == PageState::NonResidentTest);
    std::set<int> flushed_set(flushed.begin(), flushed.end());
    CHECK(flushed_set.count(1) == 1);
    CHECK(flushed_set.count(3) == 1);

    // Non-resident nodes must never carry dirty state.
    for (int k : e.keys_in_state(PageState::NonResidentTest)) {
        CHECK(!e.is_dirty(k));
    }
}

CLOCKPRO_TEST(writeback_fires_for_dirty_explicit_eviction) {
    ClockProEngine<int> e(2);
    int calls = 0;
    int last = -1;
    e.set_writeback_callback([&](const int& k) { ++calls; last = k; });
    e.touch(7);
    e.touch(8);
    e.mark_dirty(7);
    CHECK(e.evict(7));
    CHECK_EQ(calls, 1);
    CHECK_EQ(last, 7);
    assert_healthy(e);
}

CLOCKPRO_TEST(cannot_pin_or_dirty_non_resident_pages) {
    ClockProEngine<int> e(1);
    e.touch(1);
    e.touch(2); // page 1 leaves (either deleted or non-resident test)
    if (e.state_of(1) == PageState::NonResidentTest) {
        CHECK(!e.pin(1));
        CHECK(!e.mark_dirty(1));
    }
    assert_healthy(e);
}
