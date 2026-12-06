#include "gpon/superframe.hpp"

namespace gponsec {

const char* SfcDecision::name(SfcVerdict verdict) {
    switch (verdict) {
        case SfcVerdict::FirstObservation: return "FirstObservation";
        case SfcVerdict::Accepted: return "Accepted";
        case SfcVerdict::AcceptedWrap: return "AcceptedWrap";
        case SfcVerdict::Replayed: return "Replayed";
        case SfcVerdict::StaleCounter: return "StaleCounter";
        case SfcVerdict::WrapAnomaly: return "WrapAnomaly";
        case SfcVerdict::JumpTooLarge: return "JumpTooLarge";
    }
    return "Unknown";
}

SuperframeMonitor::SuperframeMonitor(SfcPolicy policy) : policy_(policy) {}

bool SuperframeMonitor::isLegalWrapStep(uint32_t previous, uint32_t next,
                                        uint32_t tolerance, uint32_t& modularDelta) {
    const uint32_t maskedPrevious = previous & GPON_SFC_MASK;
    const uint32_t maskedNext = next & GPON_SFC_MASK;
    if (maskedNext >= maskedPrevious) {
        modularDelta = maskedNext - maskedPrevious;
        return false; // ordinary forward step, not a wrap
    }
    modularDelta = maskedNext + GPON_SFC_MOD - maskedPrevious;
    return modularDelta <= tolerance;
}

void SuperframeMonitor::reset(uint32_t initialSfc) {
    lastSfc_ = initialSfc & GPON_SFC_MASK;
    initialized_ = true;
    wrapEpoch_ = 0;
}

SfcDecision SuperframeMonitor::observe(uint32_t sfc) {
    const uint32_t masked = sfc & GPON_SFC_MASK;

    if (!initialized_) {
        lastSfc_ = masked;
        initialized_ = true;
        return SfcDecision{SfcVerdict::FirstObservation, masked, masked, 0, wrapEpoch_};
    }

    SfcDecision decision;
    decision.sfc = masked;
    decision.previousSfc = lastSfc_;
    decision.wrapEpoch = wrapEpoch_;

    if (masked == lastSfc_) {
        decision.verdict = SfcVerdict::Replayed;
        decision.modularDelta = 0;
        return decision;
    }

    if (masked > lastSfc_) {
        const uint32_t delta = masked - lastSfc_;
        decision.modularDelta = delta;
        if (delta > policy_.forwardJumpLimit) {
            decision.verdict = SfcVerdict::JumpTooLarge;
            return decision;
        }
        lastSfc_ = masked;
        decision.verdict = SfcVerdict::Accepted;
        decision.wrapEpoch = wrapEpoch_;
        return decision;
    }

    // masked < lastSfc_: either a legal 30-bit rollover or a replay/rollback.
    uint32_t modularDelta = 0;
    const bool legalWrap = isLegalWrapStep(lastSfc_, masked,
                                           policy_.wrapTolerance, modularDelta);
    decision.modularDelta = modularDelta;

    if (policy_.strictMonotonic || !policy_.acceptWrap) {
        decision.verdict = SfcVerdict::WrapAnomaly;
        return decision;
    }

    if (legalWrap) {
        ++wrapEpoch_;
        lastSfc_ = masked;
        decision.verdict = SfcVerdict::AcceptedWrap;
        decision.wrapEpoch = wrapEpoch_;
        return decision;
    }

    decision.verdict = SfcVerdict::StaleCounter;
    return decision;
}

} // namespace gponsec
