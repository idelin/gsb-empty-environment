#include "uwb_sts/verdict.h"

namespace uwb_sts {

const char* rejectReasonName(RejectReason reason) {
    switch (reason) {
        case RejectReason::None: return "None";
        case RejectReason::UnknownPeer: return "UnknownPeer";
        case RejectReason::ConfigInvalid: return "ConfigInvalid";
        case RejectReason::Sp0Downgrade: return "Sp0Downgrade";
        case RejectReason::ModePolicyRejected: return "ModePolicyRejected";
        case RejectReason::PrefixMismatch: return "PrefixMismatch";
        case RejectReason::StaleFrame: return "StaleFrame";
        case RejectReason::ReplayFrame: return "ReplayFrame";
        case RejectReason::CounterNotMonotonic: return "CounterNotMonotonic";
        case RejectReason::CounterLockExceeded: return "CounterLockExceeded";
        case RejectReason::CounterWrapOverflow: return "CounterWrapOverflow";
        case RejectReason::StsMismatch: return "StsMismatch";
        case RejectReason::TimingInvalid: return "TimingInvalid";
        case RejectReason::TimingWindowExceeded: return "TimingWindowExceeded";
        case RejectReason::TimingConsistencyMismatch: return "TimingConsistencyMismatch";
        case RejectReason::EdLcAnomaly: return "EdLcAnomaly";
    }
    return "Unknown";
}

const char* rejectReasonDescription(RejectReason reason) {
    switch (reason) {
        case RejectReason::None: return "Accepted";
        case RejectReason::UnknownPeer: return "No provisioned security context for peer id";
        case RejectReason::ConfigInvalid: return "STS frame configuration or segment layout is invalid";
        case RejectReason::Sp0Downgrade: return "SP0 unauthenticated frame rejected by high-security policy";
        case RejectReason::ModePolicyRejected: return "Frame mode is below the configured minimum";
        case RejectReason::PrefixMismatch: return "96-bit V_upper does not match the peer session prefix";
        case RejectReason::StaleFrame: return "Frame timestamp is outside the freshness window";
        case RejectReason::ReplayFrame: return "Counter or frame fingerprint was already accepted";
        case RejectReason::CounterNotMonotonic: return "V_lower is not strictly greater than the last accepted value";
        case RejectReason::CounterLockExceeded: return "V_lower exceeds the 32-bit upper lock ceiling";
        case RejectReason::CounterWrapOverflow: return "STS block span crosses the 32-bit V_lower wrap boundary";
        case RejectReason::StsMismatch: return "Captured STS does not match the AES-128-CTR derived sequence";
        case RejectReason::TimingInvalid: return "Ranging timestamp exchange is malformed";
        case RejectReason::TimingWindowExceeded: return "ToF is outside the physical distance consistency window";
        case RejectReason::TimingConsistencyMismatch: return "STS correlator ToF and TWR ToF exceed the consistency window";
        case RejectReason::EdLcAnomaly: return "Preamble/postamble ED/LC pulse residual exceeds tolerance";
    }
    return "Unknown rejection reason";
}

Verdict Verdict::makeAccepted(std::int64_t tof_ns, std::uint32_t accepted_v_lower) {
    Verdict verdict;
    verdict.accepted = true;
    verdict.reason = RejectReason::None;
    verdict.message = rejectReasonDescription(RejectReason::None);
    verdict.tof_ns = tof_ns;
    verdict.distance_m = static_cast<double>(tof_ns) * 0.299792458; // m per ns of one-way light travel
    verdict.accepted_v_lower = accepted_v_lower;
    return verdict;
}

Verdict Verdict::makeRejected(RejectReason reason, std::string message) {
    Verdict verdict;
    verdict.accepted = false;
    verdict.reason = reason;
    verdict.message = std::move(message);
    return verdict;
}

} // namespace uwb_sts
