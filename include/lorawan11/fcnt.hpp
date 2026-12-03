// Truncated FCnt restoration and bitmap anti-replay window.
#pragma once

#include "lorawan11/types.hpp"

#include <cstddef>
#include <cstdint>

namespace lorawan11 {

// Restore a 32-bit FCnt from the 16-bit value carried in FHDR.
//
// The frame only transports FCnt[15:0]; the network server tracks the full
// 32-bit counter. The canonical LoRaWAN rule reuses the high 16 bits of the
// last accepted counter and advances one 65536 epoch when the reconstructed
// value falls behind the high-water mark (counter wrap).
//
// Precondition: the incoming frame belongs to the same counter stream and is
// at most one epoch away from `lastFullFcnt` (true for every LoRaWAN session
// because FCnt increments per MAC frame). For reordered/duplicate frames near
// the high-water mark use ReplayWindow::restoreTruncated instead, which
// disambiguates the epoch against the window.
uint32_t recoverFcnt32(uint16_t truncatedFcnt, uint32_t lastFullFcnt);

enum class FCntVerdict : uint8_t {
    AcceptedNewHigh = 0,      // counter advanced past the high-water mark
    AcceptedOutOfOrder = 1,   // unseen counter inside the replay window
    DuplicateReplay = 2,      // bitmap hit: exact duplicate / replay
    StaleOutsideWindow = 3,   // counter older than the window floor
};

struct FCntDecision {
    FCntVerdict verdict = FCntVerdict::StaleOutsideWindow;
    uint32_t fcnt32 = 0;

    bool accepted() const {
        return verdict == FCntVerdict::AcceptedNewHigh ||
               verdict == FCntVerdict::AcceptedOutOfOrder;
    }
    bool rejected() const { return !accepted(); }
};

// Sliding anti-replay window for one FCnt direction (FCntUp / FCntDown).
//
// The window is a W-bit bitmap (1 <= W <= 64). Bit `age` marks the counter
// `highWater - age` as already accepted. New high counters shift the bitmap
// forward; counters inside the window are accepted once and duplicates are
// rejected; counters below the window floor are treated as stale replays.
//
// The class is intentionally non-thread-safe: a MAC engine owns one instance
// per device session/direction and calls it from its processing loop.
class ReplayWindow {
public:
    explicit ReplayWindow(std::size_t windowSize = 32);

    // Reset the stream (e.g. after a new Join or ABP provisioning). The first
    // accepted counter becomes the high-water mark.
    void reset(uint32_t initialHigh = 0);

    std::size_t windowSize() const { return window_; }
    uint32_t highWater() const { return high_; }
    bool initialized() const { return initialized_; }

    // Read-only 16->32 restoration that picks the 32-bit candidate nearest
    // the current high-water mark among the three adjacent epochs. This keeps
    // near-high duplicates/out-of-order frames in their original epoch while
    // still resolving a 16-bit wrap.
    uint32_t restoreTruncated(uint16_t truncated) const;

    // Filter a full 32-bit counter and commit the bitmap state on acceptance.
    FCntDecision checkAndAccept(uint32_t fcnt32);

    // Convenience: restore the truncated counter and filter/commit atomically.
    FCntDecision ingestTruncated(uint16_t truncated);

    // Inspection helper (e.g. diagnostics).
    bool isMarked(uint32_t fcnt) const;

private:
    uint64_t mask() const;

    std::size_t window_;
    uint64_t bits_ = 0;  // bit d <-> counter high_ - d
    uint32_t high_ = 0;
    bool initialized_ = false;
};

}  // namespace lorawan11
