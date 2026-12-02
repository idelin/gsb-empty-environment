#pragma once

#include "secoc/config.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace secoc {

// Segment geometry of the 64-bit Freshness Value.
//
//   uint64 FV (MSB -> LSB): [ TripCounter : tripBits ]
//                           [ ResetCounter : resetBits ]
//                           [ MessageCounter : messageBits ]
//
// The hierarchy is Trip (synced per trip/ignition cycle via Sync Message)
// > Reset (advances on the configured reset cycle and restarts Message)
// > Message (increments per Secured I-PDU). Integer addition / carry at the
// low side therefore propagates Message wrap into Reset and Reset wrap into
// Trip exactly like the AUTOSAR composite counter rules.
struct FvSegments {
    unsigned tripBits = 0;
    unsigned resetBits = 0;
    unsigned messageBits = 0;

    static FvSegments from(const DataIdConfig& config);
    bool valid() const;

    uint64_t tripMask() const;
    uint64_t resetMask() const;
    uint64_t messageMask() const;

    uint64_t make(uint64_t trip, uint64_t reset, uint64_t message) const;
    uint64_t tripOf(uint64_t fv) const;
    uint64_t resetOf(uint64_t fv) const;
    uint64_t messageOf(uint64_t fv) const;
};

enum class SyncVerdict : uint8_t {
    Accepted = 0,
    StaleTrip = 1,    // Sync Trip Counter older than the stored watermark
    StaleReset = 2,   // same Trip but older Reset Counter cycle
    UnknownDataId = 3,
};

const char* syncVerdictName(SyncVerdict verdict);

struct SyncDecision {
    SyncVerdict verdict = SyncVerdict::Accepted;
    uint64_t trip = 0;
    uint64_t reset = 0;
    uint64_t message = 0;
};

// Monotonicity gate for incoming Sync Messages.
//
// A Sync Message carrying an older Trip is always rejected. Within the same
// Trip, an older Reset cycle is rejected. A forward Trip transition resets
// the Reset domain (the new trip's Reset may start from its initial value),
// so it is accepted even if its Reset value is below the previous watermark.
// `hasWatermark == false` accepts the first Sync as the synchronization base.
SyncDecision evaluateSync(const FvSegments& segments, uint64_t fullFv,
                          bool hasWatermark, uint64_t watermarkTrip,
                          uint64_t watermarkReset);

// Build the ordered, de-duplicated list of candidate full 64-bit FVs for one
// received truncated FV (`truncatedFv`, the low freshnessValueTxLength bits).
//
// For every anchor (last MAC-authenticated FV first, then latest accepted Sync
// FV) the generator emits:
//   1. direct splice:        anchor high bits | received truncated low bits;
//   2. low-field carry:      direct + 2^fvTxBits (Message Counter low wrap);
//   3. backward probes:      direct - k*2^fvTxBits for k = 1..maxDelta.
// If no anchor exists, the truncated value itself is the bootstrap candidate.
//
// The caller is responsible for capping CMAC evaluations at verifyAttempts.
std::vector<uint64_t> buildFvCandidates(const DataIdConfig& config,
                                       uint64_t truncatedFv,
                                       const std::optional<uint64_t>& lastAuthFv,
                                       const std::optional<uint64_t>& latestSyncFv);

} // namespace secoc
