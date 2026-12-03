#pragma once

#include "rdma_guard/types.hpp"

#include <cstdint>
#include <vector>

namespace rdma_guard {

enum class PsnStatus : uint8_t {
    New = 0,               // fresh PSN inside the window, now recorded
    Duplicate,             // already recorded inside the current window
    StaleReplay,           // PSN lies behind the window base
    TooFarAhead,            // PSN lies beyond the forward window edge
};

const char* psnStatusName(PsnStatus status);

// Fixed-capacity sliding bitmap over the 24-bit PSN space.
//
// Bit index 0 always corresponds to `base_`; a PSN `p` maps to offset
// `(p - base) mod 2^24`. Offsets in [0, slots) are the live window; offsets
// in [2^24 - slots, 2^24) are stale (behind base); everything else is too
// far ahead. Contiguous received prefixes are compacted out of the bitmap
// and advance the base, so the window tracks the expected PSN frontier.
//
// The structure is not internally synchronized; the SecurityVerifier serializes
// access. All operations are O(slots/64) worst case for compaction shifts and
// O(1) for inspection.
class PsnWindow {
public:
    explicit PsnWindow(uint32_t slots = kDefaultPsnWindowSlots);

    void reset(uint32_t initial_base = 0);

    uint32_t windowSlots() const noexcept { return slots_; }
    uint32_t basePsn() const noexcept { return base_; }

    // Pure evaluation: does not mutate the window.
    PsnStatus inspect(uint32_t psn) const;

    // Evaluate and, for a New PSN, record it and compact the contiguous prefix.
    PsnStatus check(uint32_t psn);

    // True when `psn` is at or behind the current window base (mod 2^24).
    bool isBehindBase(uint32_t psn) const;

private:
    uint32_t offsetFromBase(uint32_t psn) const noexcept;
    bool bitAt(uint32_t offset) const noexcept;
    void setBit(uint32_t offset);
    void shiftTowardZero(uint32_t bits);
    void compact();

    uint32_t slots_;
    uint32_t base_ = 0;
    std::vector<uint64_t> words_;
};

}  // namespace rdma_guard
