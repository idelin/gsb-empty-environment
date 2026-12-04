#include "test_framework.hpp"

#include "isa100/replay_window.hpp"

using namespace isa100;
using namespace isa100_test;

TEST_CASE(replay_window_accepts_first_and_rejects_exact_duplicate) {
    ReplayWindow window(64);
    CHECK(!window.initialized());
    CHECK(window.accept(100));
    CHECK(window.initialized());
    CHECK(!window.accept(100));
    CHECK_EQ(window.high_water(), 100u);
}

TEST_CASE(replay_window_allows_out_of_order_within_window) {
    ReplayWindow window(16);
    CHECK(window.accept(100));
    CHECK(window.accept(99));
    CHECK(window.accept(98));
    CHECK(!window.accept(99));
    CHECK(!window.accept(98));
    CHECK(window.accept(101));
    CHECK(!window.accept(100));
}

TEST_CASE(replay_window_slides_and_evicts_old_sequences) {
    ReplayWindow window(4);
    CHECK(window.accept(10));
    CHECK(window.accept(11));
    CHECK(window.accept(12));
    CHECK(window.accept(13));

    CHECK_EQ(window.check(10), ReplayWindow::Decision::Duplicate);
    CHECK_EQ(window.check(9), ReplayWindow::Decision::TooOld);
    CHECK(!window.accept(9));
    CHECK(!window.accept(10));

    CHECK(window.accept(14));
    CHECK_EQ(window.check(10), ReplayWindow::Decision::TooOld);
    CHECK_EQ(window.check(11), ReplayWindow::Decision::Duplicate);
    CHECK(!window.accept(12));
}

TEST_CASE(replay_window_large_jump_resets_bitmap) {
    ReplayWindow window(8);
    CHECK(window.accept(0));
    CHECK(window.accept(1000));
    CHECK_EQ(window.check(990), ReplayWindow::Decision::TooOld);
    CHECK(window.accept(1001));
    CHECK_EQ(window.check(1000), ReplayWindow::Decision::Duplicate);
}

TEST_CASE(replay_window_reset_seeds_high_water) {
    ReplayWindow window(32);
    window.reset(5000);
    CHECK(window.initialized());
    CHECK(!window.accept(5000)); // the seeded high-water mark is already seen
    CHECK(!window.accept(5000));
    CHECK(window.accept(4999));
    CHECK(!window.accept(4999));
    CHECK_EQ(window.check(4900), ReplayWindow::Decision::TooOld);
}

TEST_CASE(nonce_cache_dedup_and_lru_eviction) {
    NonceCache cache(2);
    const NonceCache::Nonce a = hex_array<13>("00000000000000000000000001");
    const NonceCache::Nonce b = hex_array<13>("00000000000000000000000002");
    const NonceCache::Nonce c = hex_array<13>("00000000000000000000000003");

    CHECK(cache.insert(a));
    CHECK(!cache.insert(a));
    CHECK(cache.seen(a));
    CHECK(cache.insert(b));
    CHECK_EQ(cache.size(), 2u);
    CHECK(cache.insert(c)); // evicts oldest (a)
    CHECK_EQ(cache.size(), 2u);
    CHECK(!cache.seen(a));
    CHECK(cache.seen(b));
    CHECK(cache.seen(c));
    cache.clear();
    CHECK_EQ(cache.size(), 0u);
    CHECK(!cache.seen(c));
}
