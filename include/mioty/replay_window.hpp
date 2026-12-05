#pragma once

#include "mioty/common.hpp"

#include <cstdint>

namespace mioty {

// 32-bit monotonic anti-replay sliding window (RFC 6479 style) with a 64-bit
// bitmap. Bit i corresponds to counter (maxCounter - i); bit 0 is the newest
// accepted counter.
class ReplayWindow {
public:
    static constexpr std::uint32_t WINDOW_SIZE = 64;

    enum class Decision { Accept, Replay, TooOld, Exhausted };

    ReplayWindow() = default;

    void reset();

    bool initialized() const { return initialized_; }
    std::uint32_t maxCounter() const { return maxCounter_; }

    // Non-mutating verdict for an incoming counter.
    Decision peek(std::uint32_t counter) const;

    // Commit a counter for which peek() returned Accept.
    void commit(std::uint32_t counter);

    // Test/introspection helper.
    bool contains(std::uint32_t counter) const;

private:
    bool initialized_ = false;
    std::uint32_t maxCounter_ = 0;
    std::uint64_t bitmap_ = 0;
};

// Monotonic sender-side Packet Counter allocator. It never wraps: emitting
// 0xFFFFFFFF is refused so CTR keystream blocks can never be reused through
// counter rollover. The highest emittable counter is 0xFFFFFFFE.
class CounterAllocator {
public:
    explicit CounterAllocator(std::uint32_t start = 0) : next_(start) {}

    Error allocate(std::uint32_t& counter);
    void reset(std::uint32_t start = 0) { next_ = start; }
    std::uint32_t next() const { return next_; }

private:
    std::uint32_t next_;
};

} // namespace mioty
