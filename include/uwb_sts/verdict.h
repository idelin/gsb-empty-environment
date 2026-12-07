#pragma once

#include <cstdint>
#include <string>

namespace uwb_sts {

// Precise rejection reasons produced by RangingGuard::verify.
enum class RejectReason : std::uint8_t {
    None = 0,
    UnknownPeer,             // peer id has no provisioned security context
    ConfigInvalid,           // SP mode / segment layout failed validation
    Sp0Downgrade,            // high-security policy refused unauthenticated SP0
    ModePolicyRejected,      // frame mode below policy minimum
    PrefixMismatch,          // V_upper belongs to another session
    StaleFrame,              // frame outside freshness window
    ReplayFrame,             // repeated counter / frame fingerprint
    CounterNotMonotonic,     // V_lower not strictly greater than last accepted
    CounterLockExceeded,     // V_lower above the 32-bit upper lock ceiling
    CounterWrapOverflow,     // multi-block span would cross 2^32
    StsMismatch,             // captured STS differs from DRBG expectation
    TimingInvalid,           // malformed TWR timestamp exchange
    TimingWindowExceeded,    // ToF outside physical distance window
    TimingConsistencyMismatch, // STS correlator ToF vs TWR ToF disagree
    EdLcAnomaly,             // pre/postamble ED/LC pulse residual out of range
};

const char* rejectReasonName(RejectReason reason);
const char* rejectReasonDescription(RejectReason reason);

struct Verdict {
    bool accepted = false;
    RejectReason reason = RejectReason::None;
    std::string message;
    std::int64_t tof_ns = 0;
    double distance_m = 0.0;
    std::uint32_t accepted_v_lower = 0;

    static Verdict makeAccepted(std::int64_t tof_ns, std::uint32_t accepted_v_lower);
    static Verdict makeRejected(RejectReason reason, std::string message);
};

} // namespace uwb_sts
