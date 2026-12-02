#include "clockpro/clockpro.h"
#include "test_framework.h"

#include <algorithm>
#include <random>
#include <set>
#include <vector>

using clockpro::AccessResult;
using clockpro::ClockProEngine;
using clockpro::PageState;

namespace {

template <class E>
void assert_healthy(const E& e, const char* phase) {
    std::string err;
    if (!e.check_invariants(&err)) {
        throw std::runtime_error(std::string("invariant violation in ") +
                                 phase + ": " + err);
    }
}

// Deterministic xorshift so failures are reproducible across runs.
class Rng {
public:
    explicit Rng(uint64_t seed) : state_(seed | 1) {}
    uint64_t next() {
        uint64_t x = state_;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        state_ = x;
        return x;
    }
    uint64_t below(uint64_t bound) { return next() % bound; }

private:
    uint64_t state_;
};

} // namespace

CLOCKPRO_TEST(capacity_constraints_hold_under_churn) {
    constexpr size_t kM = 16;
    ClockProEngine<int> e(kM);
    Rng rng(0xC0FFEE);

    for (int step = 0; step < 20000; ++step) {
        int key = static_cast<int>(rng.below(120));
        e.touch(key);
        if (step % 7 == 0) e.expire_test_pages(1 + rng.below(3));

        if (e.resident_size() > kM) throw std::runtime_error("resident > M");
        if (e.test_count() > kM) throw std::runtime_error("test pages > M");
        if (e.cold_target() < 1 || e.cold_target() > kM) {
            throw std::runtime_error("m_c out of range");
        }
        if (step % 256 == 0) assert_healthy(e, "churn");
    }
    assert_healthy(e, "churn-final");
}

CLOCKPRO_TEST(full_invariant_check_on_every_operation_with_pins) {
    constexpr size_t kM = 12;
    ClockProEngine<int> e(kM);
    Rng rng(0xBADF00D);
    std::set<int> pinned;

    for (int step = 0; step < 4000; ++step) {
        int key = static_cast<int>(rng.below(60));
        auto r = e.touch(key);
        if (r == AccessResult::NoEvictablePage) {
            // Only possible when every resident page is pinned.
            CHECK_EQ(e.pinned_count(), e.resident_size());
        }

        uint64_t coin = rng.below(100);
        if (coin < 12 && e.is_resident(key) && !e.is_pinned(key)) {
            if (e.pin(key)) pinned.insert(key);
        } else if (coin < 20 && !pinned.empty()) {
            auto it = pinned.begin();
            int victim = *it;
            pinned.erase(it);
            CHECK(e.unpin(victim));
        } else if (coin < 30 && e.is_resident(key)) {
            e.mark_dirty(key);
        } else if (coin < 34) {
            e.evict(static_cast<int>(rng.below(60)));
        } else if (coin < 38) {
            e.expire_test_pages(1);
        }
        assert_healthy(e, "pinned-stress");
    }

    // Release everything and verify counters settle.
    for (int k : pinned) CHECK(e.unpin(k));
    assert_healthy(e, "pinned-stress-release");
    CHECK_EQ(e.pinned_count(), 0u);
}

CLOCKPRO_TEST(scan_resistance_hot_pages_survive_large_scan) {
    constexpr size_t kM = 32;
    ClockProEngine<int> e(kM);

    // Establish a hot working set of 8 pages with strong reuse.
    constexpr int kHotCount = 8;
    for (int round = 0; round < 6; ++round) {
        for (int h = 0; h < kHotCount; ++h) {
            e.touch(1000 + h);
        }
    }
    assert_healthy(e, "warmup");

    // Big one-shot scan of 256 distinct cold pages, far larger than M.
    for (int s = 0; s < 256; ++s) {
        e.touch(5000 + s);
        // Periodically re-touch the hot working set, as a real DB workload
        // interleaves index/root page accesses with a table scan.
        if (s % 4 == 0) {
            e.touch(1000 + (s % kHotCount));
        }
    }
    assert_healthy(e, "scan");

    int resident_hot = 0;
    for (int h = 0; h < kHotCount; ++h) {
        if (e.is_resident(1000 + h)) ++resident_hot;
    }
    // CLOCK-Pro must protect the reused working set from scan pollution.
    CHECK_GT(resident_hot, kHotCount / 2);

    // Re-accessing survivors must be hits without structural damage.
    for (int h = 0; h < kHotCount; ++h) {
        e.touch(1000 + h);
        assert_healthy(e, "post-scan");
    }
}

CLOCKPRO_TEST(three_hands_never_dangle_across_promotions_and_expiries) {
    constexpr size_t kM = 20;
    ClockProEngine<int> e(kM);
    Rng rng(0x5151AB1E);

    for (int step = 0; step < 30000; ++step) {
        // Mix hot reuse, scans, and test expiration to force every hand path.
        uint64_t mode = rng.below(100);
        if (mode < 45) {
            e.touch(static_cast<int>(rng.below(10))); // hot region
        } else if (mode < 90) {
            e.touch(100 + static_cast<int>(rng.below(400))); // scan pages
        } else {
            e.expire_test_pages(1 + rng.below(4));
        }
        if (step % 128 == 0) assert_healthy(e, "hands");
    }
    assert_healthy(e, "hands-final");
}

CLOCKPRO_TEST(reproducible_workload_gives_reproducible_state) {
    auto run = [](uint64_t seed) {
        ClockProEngine<int> e(10);
        Rng rng(seed);
        for (int i = 0; i < 3000; ++i) {
            e.touch(static_cast<int>(rng.below(80)));
            if (i % 5 == 0) e.expire_test_pages(1);
        }
        return e.stats();
    };
    auto a = run(12345);
    auto b = run(12345);
    CHECK_EQ(a.evictions, b.evictions);
    CHECK_EQ(a.test_hits, b.test_hits);
    CHECK_EQ(a.test_expiries, b.test_expiries);
    CHECK_EQ(a.hot_demotions, b.hot_demotions);
    CHECK_EQ(a.resident, b.resident);
}
