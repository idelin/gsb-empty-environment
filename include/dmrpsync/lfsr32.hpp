#pragma once

#include <cstdint>

namespace dmrpsync {

// 32-bit Message Indicator rolling register.
//
// Mandated feedback polynomial (task specification):
//   P(x) = x^32 + x^22 + x^2 + x + 1
//
// The 32-bit state word S encodes the current remainder polynomial with
// bit i holding the coefficient of x^i. One superframe-boundary clock is
// the recurrence S' = (x * S) mod P. The x^32 term is the overflow bit of
// the left shift; the remaining P terms (x^22, x^2, x, 1) form the feedback
// mask 0x00400007. The polynomial has a non-zero constant term, so a
// non-zero MI can never collapse to zero.
class MiLfsr {
public:
    static constexpr uint32_t POLY_DEGREE = 32;
    static constexpr uint32_t FEEDBACK_MASK =
        (1u << 22) | (1u << 2) | (1u << 1) | (1u << 0); // 0x00400007
    static constexpr uint32_t TOP_BIT = 0x80000000u;

    // Advance the MI by exactly one 360 ms voice-superframe boundary.
    static uint32_t advance(uint32_t mi);

    // Advance by n boundaries (equivalent to n calls to advance).
    static uint32_t advanceN(uint32_t mi, uint64_t n);

    // Independent generic GF(2) reduction reference, used by the tests to
    // cross-check the compact shift/xor recurrence.
    static uint32_t advanceReference(uint32_t mi);
};

// Stateful MI roller driven by the 360 ms superframe clock.
class SuperframeMiClock {
public:
    explicit SuperframeMiClock(uint32_t initialMi);

    uint32_t currentMi() const { return mi_; }
    uint32_t initialMi() const { return initialMi_; }
    uint32_t frameIndex() const { return frame_; }

    // Apply one LFSR step at a superframe boundary and bump the frame index.
    uint32_t advanceBoundary();

    // MI expected for frame index `frame` counted from the initial seed.
    uint32_t miAt(uint32_t frame) const;

private:
    uint32_t initialMi_;
    uint32_t mi_;
    uint32_t frame_ = 0;
};

} // namespace dmrpsync
