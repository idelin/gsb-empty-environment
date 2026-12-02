#include "secoc/freshness.hpp"

#include <algorithm>

namespace secoc {

FvSegments FvSegments::from(const DataIdConfig& config) {
    return FvSegments{config.tripCounterBits, config.resetCounterBits,
                      config.messageCounterBits};
}

bool FvSegments::valid() const {
    return tripBits > 0 && resetBits > 0 && messageBits > 0 &&
           tripBits + resetBits + messageBits == 64;
}

uint64_t FvSegments::tripMask() const {
    return (tripBits >= 64) ? ~uint64_t(0) : ((uint64_t(1) << tripBits) - 1u);
}

uint64_t FvSegments::resetMask() const {
    return (resetBits >= 64) ? ~uint64_t(0) : ((uint64_t(1) << resetBits) - 1u);
}

uint64_t FvSegments::messageMask() const {
    return (messageBits >= 64) ? ~uint64_t(0) : ((uint64_t(1) << messageBits) - 1u);
}

uint64_t FvSegments::make(uint64_t trip, uint64_t reset, uint64_t message) const {
    const unsigned resetShift = messageBits;
    const unsigned tripShift = messageBits + resetBits;
    return ((trip & tripMask()) << tripShift) |
           ((reset & resetMask()) << resetShift) |
           (message & messageMask());
}

uint64_t FvSegments::tripOf(uint64_t fv) const {
    return (fv >> (messageBits + resetBits)) & tripMask();
}

uint64_t FvSegments::resetOf(uint64_t fv) const {
    return (fv >> messageBits) & resetMask();
}

uint64_t FvSegments::messageOf(uint64_t fv) const {
    return fv & messageMask();
}

const char* syncVerdictName(SyncVerdict verdict) {
    switch (verdict) {
    case SyncVerdict::Accepted: return "Accepted";
    case SyncVerdict::StaleTrip: return "StaleTrip";
    case SyncVerdict::StaleReset: return "StaleReset";
    case SyncVerdict::UnknownDataId: return "UnknownDataId";
    }
    return "Unknown";
}

SyncDecision evaluateSync(const FvSegments& segments, uint64_t fullFv,
                         bool hasWatermark, uint64_t watermarkTrip,
                         uint64_t watermarkReset) {
    SyncDecision decision;
    decision.trip = segments.tripOf(fullFv);
    decision.reset = segments.resetOf(fullFv);
    decision.message = segments.messageOf(fullFv);

    if (!hasWatermark) {
        decision.verdict = SyncVerdict::Accepted;
        return decision;
    }
    if (decision.trip < watermarkTrip) {
        decision.verdict = SyncVerdict::StaleTrip;
        return decision;
    }
    if (decision.trip == watermarkTrip && decision.reset < watermarkReset) {
        decision.verdict = SyncVerdict::StaleReset;
        return decision;
    }
    decision.verdict = SyncVerdict::Accepted;
    return decision;
}

namespace {

void addCandidate(std::vector<uint64_t>& candidates, uint64_t value) {
    if (std::find(candidates.begin(), candidates.end(), value) == candidates.end()) {
        candidates.push_back(value);
    }
}

void addAnchorCandidates(const DataIdConfig& config, uint64_t truncatedFv,
                        uint64_t anchor, std::vector<uint64_t>& candidates) {
    const unsigned n = config.freshnessValueTxLength;
    const uint64_t block = uint64_t(1) << n;
    const uint64_t lowMask = block - 1;
    const uint64_t tfv = truncatedFv & lowMask;

    // 1) Direct concatenation: keep the anchor's bits at/above the truncation
    //    boundary (Trip / Reset / Message-high), splice the received low bits.
    const uint64_t direct = (anchor & ~lowMask) | tfv;
    addCandidate(candidates, direct);

    // 2) Carry attempt across one low-field wrap (truncated Message Counter
    //    reached 2^n and rolled to 0). Integer addition propagates the carry
    //    through Message-high -> Reset -> Trip segment boundaries.
    if (direct <= ~block) {
        addCandidate(candidates, direct + block);
    }

    // 3) Bounded backward probing: previous low-field blocks within MaxDelta.
    for (unsigned step = 1; step <= config.maxDelta; ++step) {
        const uint64_t distance = static_cast<uint64_t>(step) * block;
        if (direct >= distance) {
            addCandidate(candidates, direct - distance);
        }
    }
}

} // namespace

std::vector<uint64_t> buildFvCandidates(const DataIdConfig& config,
                                        uint64_t truncatedFv,
                                        const std::optional<uint64_t>& lastAuthFv,
                                        const std::optional<uint64_t>& latestSyncFv) {
    std::vector<uint64_t> candidates;

    // The MAC-authenticated cache is the strongest anchor and is tried first.
    if (lastAuthFv.has_value()) {
        addAnchorCandidates(config, truncatedFv, *lastAuthFv, candidates);
    }
    // The latest accepted Sync Message supplies the master-managed high parts.
    if (latestSyncFv.has_value()) {
        addAnchorCandidates(config, truncatedFv, *latestSyncFv, candidates);
    }
    // Cold start with no local state: the truncated value is the only FV hint.
    if (candidates.empty()) {
        const uint64_t lowMask = (uint64_t(1) << config.freshnessValueTxLength) - 1;
        addCandidate(candidates, truncatedFv & lowMask);
    }
    return candidates;
}

} // namespace secoc
