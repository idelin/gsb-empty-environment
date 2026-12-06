#pragma once

#include "types.hpp"

#include <cstdint>
#include <vector>

namespace link16 {

// Fixed-memory sliding anti-replay window over a monotonic linear slot index.
//
// The bitmap tracks the most recent `capacitySlots` committed slot coordinates
// around the highest accepted watermark. `probe()` is const and performs no
// mutation; `commit()` is called only after the frame has passed every
// authentication and policy check, so a discarded frame can never pollute the
// window.
class SlidingReplayWindow {
public:
    enum class Probe {
        Accept,    // coordinate is inside the window and not yet committed
        TooOld,    // coordinate fell out of the sliding floor (expired slot)
        Duplicate, // coordinate was already committed (replay)
    };

    explicit SlidingReplayWindow(uint32_t capacitySlots = 4096);

    Probe probe(uint64_t linearSlot) const;
    void commit(uint64_t linearSlot);
    void reset();

    bool hasHighWater() const;
    uint64_t highWater() const;
    uint32_t capacity() const;
    uint64_t committedSlots() const;

    // Test/observability helper: true iff the coordinate is currently tracked
    // as a committed bit inside the window.
    bool contains(uint64_t linearSlot) const;

private:
    uint32_t indexFor(uint64_t linearSlot) const; // returns UINT32_MAX when outside
    bool bitAt(uint32_t index) const;
    void setBit(uint32_t index);
    void shiftBitsDown(uint32_t distance); // new[index] = old[index + distance]
    void maskTrailingBits();

    uint32_t capacity_;
    uint32_t wordCount_;
    std::vector<uint64_t> bits_;
    bool initialized_;
    uint64_t highWater_;
    uint64_t floor_; // bitmap index 0 corresponds to sequence `floor_`
    uint64_t committedSlots_;
};

} // namespace link16
