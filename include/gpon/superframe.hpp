#pragma once

#include <cstdint>

#include "gpon/counter.hpp"

namespace gponsec {

// Policy for the 30-bit superframe counter gate.
struct SfcPolicy {
    // Maximum modular forward delta (in frames) that is accepted as a legal
    // 2^30 wrap when the observed counter is smaller than the previous one.
    uint32_t wrapTolerance = 64;

    // Maximum accepted forward advance between two observed frames. Any
    // larger jump is treated as counter desynchronization/spoofing.
    // Defaults to the whole 30-bit space so ordinary frame loss is tolerated.
    uint32_t forwardJumpLimit = GPON_SFC_MOD - 1;

    // Accept the standard 30-bit rollover (SFC wraps from 0x3FFFFFFF to 0).
    bool acceptWrap = true;

    // When true, every counter <= the previous one is rejected outright
    // (strict monotonic mode, no wrap awareness).
    bool strictMonotonic = false;
};

enum class SfcVerdict : uint8_t {
    FirstObservation, // counter initialized
    Accepted,         // strictly increasing within policy
    AcceptedWrap,     // legal 30-bit rollover detected
    Replayed,         // identical counter: replayed frame
    StaleCounter,     // older counter outside a legal wrap
    WrapAnomaly,      // backward movement while wrap handling disabled
    JumpTooLarge      // forward jump exceeds policy
};

struct SfcDecision {
    SfcVerdict verdict = SfcVerdict::FirstObservation;
    uint32_t sfc = 0;
    uint32_t previousSfc = 0;
    uint32_t modularDelta = 0;
    uint64_t wrapEpoch = 0;

    bool accepted() const {
        return verdict == SfcVerdict::FirstObservation ||
               verdict == SfcVerdict::Accepted ||
               verdict == SfcVerdict::AcceptedWrap;
    }

    static const char* name(SfcVerdict verdict);
};

// Validates superframe counters supplied by the TC framing scheduler.
//
// The monitor is the replay/rollback gate for every downstream GTC frame:
// a frame whose SFC is a repeat or an older value is refused before any
// PLOAM/GEM processing. The legitimate 30-bit wrap is recognized via a
// small modular delta and advances an explicit wrap epoch.
class SuperframeMonitor {
public:
    explicit SuperframeMonitor(SfcPolicy policy = SfcPolicy{});

    // Feed the SFC extracted from the current downstream Ident field.
    SfcDecision observe(uint32_t sfc);

    // (Re)initialize the monitor at a known synchronized counter.
    void reset(uint32_t initialSfc);

    bool initialized() const { return initialized_; }
    uint32_t last() const { return lastSfc_; }
    uint64_t wrapEpoch() const { return wrapEpoch_; }
    const SfcPolicy& policy() const { return policy_; }

    // Pure modular check: returns true when `next` is reached from `prev`
    // by a forward wrap-step of at most `tolerance` inside the 30-bit space.
    static bool isLegalWrapStep(uint32_t previous, uint32_t next,
                                uint32_t tolerance, uint32_t& modularDelta);

private:
    SfcPolicy policy_;
    bool initialized_ = false;
    uint32_t lastSfc_ = 0;
    uint64_t wrapEpoch_ = 0;
};

} // namespace gponsec
