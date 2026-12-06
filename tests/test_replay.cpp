#include <limits>

#include "bacnet/clause24/replay.hpp"

#include "test_framework.hpp"

using namespace bacnet::clause24;

namespace {
constexpr std::uint32_t U32_MAX = std::numeric_limits<std::uint32_t>::max();
}

TEST_CASE("replay window accepts sequential ids and rejects duplicates") {
    ReplayWindow window;
    for (std::uint32_t id = 1; id <= 20; ++id) {
        CHECK_EQ(window.check(id), Error::Ok);
    }
    CHECK_EQ(window.top(), 20u);
    // Every sequential id is recorded; repeating any of them is a duplicate.
    CHECK_EQ(window.check(1), Error::MessageIdDuplicate);
    CHECK_EQ(window.check(7), Error::MessageIdDuplicate);
    CHECK_EQ(window.check(20), Error::MessageIdDuplicate);
    CHECK_EQ(window.check(0), Error::MessageIdZero);
}

TEST_CASE("replay window handles out-of-order delivery inside the bitmap") {
    ReplayWindow window;
    CHECK_EQ(window.check(10), Error::Ok);
    CHECK_EQ(window.check(5), Error::Ok);   // late but inside window
    CHECK_EQ(window.check(5), Error::MessageIdDuplicate);
    CHECK_EQ(window.check(10), Error::MessageIdDuplicate);
    CHECK_EQ(window.check(12), Error::Ok); // ahead of top
    CHECK_EQ(window.check(11), Error::Ok);  // fills gap
    CHECK_EQ(window.check(11), Error::MessageIdDuplicate);
}

TEST_CASE("replay window evicts ids below the 64-position lower bound") {
    ReplayWindow window;
    CHECK_EQ(window.check(100), Error::Ok);
    // top=100 covers [37, 100] (100-63=37).
    CHECK_EQ(window.check(37), Error::Ok);  // delta 63, first sight
    CHECK_EQ(window.check(36), Error::MessageIdTooOld); // delta 64
    CHECK_EQ(window.check(1), Error::MessageIdTooOld);
    // id 99 (delta 1) was never seen and lies inside the window.
    CHECK_EQ(window.check(99), Error::Ok);
    CHECK_EQ(window.check(99), Error::MessageIdDuplicate);
}

TEST_CASE("replay bitmap shifts correctly across a 64-step advance") {
    ReplayWindow window;
    CHECK_EQ(window.check(1), Error::Ok);
    CHECK_EQ(window.check(64), Error::Ok); // jump 63: old bit moves to bit 63
    CHECK_EQ(window.top(), 64u);
    // id=1 now maps to delta=63 and the shifted bitmap still records it.
    CHECK_EQ(window.check(1), Error::MessageIdDuplicate);
    // id=2 maps to delta=62 and has never been seen.
    CHECK_EQ(window.check(2), Error::Ok);
    CHECK_EQ(window.check(2), Error::MessageIdDuplicate);
    // A jump wider than the window clears stale state.
    CHECK_EQ(window.check(5000), Error::Ok);
    CHECK_EQ(window.check(1), Error::MessageIdTooOld);
}

TEST_CASE("message id exhaustion blocks silent wrap at 0xFFFFFFFF") {
    ReplayWindow window;
    CHECK_EQ(window.check(U32_MAX - 1), Error::Ok);
    CHECK_FALSE(window.exhausted());
    CHECK_EQ(window.check(U32_MAX), Error::Ok);
    CHECK(window.exhausted());

    CHECK_EQ(window.check(U32_MAX), Error::MessageIdDuplicate);
    // Late in-window packet near the ceiling is still trackable.
    CHECK_EQ(window.check(U32_MAX - 2), Error::Ok);
    CHECK_EQ(window.check(U32_MAX - 2), Error::MessageIdDuplicate);
    // Wrapped low sequence numbers are rejected as wrap attempts, not accepted.
    CHECK_EQ(window.check(1), Error::MessageIdWrapBlocked);
    CHECK_EQ(window.check(100), Error::MessageIdWrapBlocked);
    CHECK_EQ(window.check(U32_MAX - 64), Error::MessageIdWrapBlocked);
}

TEST_CASE("replay cache isolates state by source instance and key revision") {
    ReplayCache cache;
    const ReplayKey deviceA_rev1{1001, 1};
    const ReplayKey deviceA_rev2{1001, 2};
    const ReplayKey deviceB_rev1{1002, 1};

    CHECK_EQ(cache.check(deviceA_rev1, 5), Error::Ok);
    CHECK_EQ(cache.check(deviceA_rev1, 5), Error::MessageIdDuplicate);
    // Same MessageID under a new key revision is a fresh replay domain.
    CHECK_EQ(cache.check(deviceA_rev2, 5), Error::Ok);
    // Different source device with the same revision is independent.
    CHECK_EQ(cache.check(deviceB_rev1, 5), Error::Ok);
    CHECK_EQ(cache.check(deviceA_rev2, 0), Error::MessageIdZero);
    CHECK_EQ(cache.size(), 3u);

    cache.clear();
    CHECK_EQ(cache.size(), 0u);
    CHECK_EQ(cache.check(deviceA_rev1, 5), Error::Ok);
}

TEST_CASE("message id allocator is monotonic and refuses wrap") {
    MessageIdAllocator allocator;
    const ReplayKey key{42, 1};

    Result<std::uint32_t> first = allocator.allocate(key);
    CHECK(first.ok());
    CHECK_EQ(first.value(), 1u);
    CHECK_EQ(allocator.allocate(key).value(), 2u);
    CHECK_EQ(allocator.nextValue(key), 3u);

    // Restore a persisted high-water mark just before exhaustion.
    allocator.seed(key, U32_MAX - 1);
    CHECK_EQ(allocator.allocate(key).value(), U32_MAX - 1);
    CHECK_EQ(allocator.allocate(key).value(), U32_MAX);
    Result<std::uint32_t> wrapped = allocator.allocate(key);
    CHECK_FALSE(wrapped.ok());
    CHECK_EQ(wrapped.error(), Error::MessageIdExhausted);

    // A new key revision starts a fresh allocator domain.
    const ReplayKey newRev{42, 2};
    CHECK_EQ(allocator.allocate(newRev).value(), 1u);

    allocator.reset(key);
    CHECK_EQ(allocator.nextValue(key), 1u);
}
