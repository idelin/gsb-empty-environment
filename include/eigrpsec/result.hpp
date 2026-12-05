// eigrpsec/result.hpp - Stable rejection reason codes used by the parser,
// authenticator and adjacency state machine (each with a diagnostic message).
#pragma once

#include <string>

namespace eigrpsec {

enum class RejectReason {
    None = 0,
    MalformedPacket,        // Structural/framing violation.
    BadChecksum,            // RFC 1071 checksum mismatch.
    MissingAuthentication,  // SHA-256 mode requires an Authentication TLV.
    DuplicateAuthentication,// More than one Type 0x0002 TLV.
    AuthTlvMalformed,       // Auth TLV truncated or field/length inconsistency.
    AuthDowngradeMd5,       // Auth Type 2 (MD5) offered in mandatory SHA-256 mode.
    UnsupportedAuthType,    // Auth Type other than 2/3.
    UnknownKeyId,           // Key ID not present in the local key chain.
    KeyOutsideValidityWindow, // Key exists but is outside its accept time window.
    BadDigest,              // HMAC-SHA256 mismatch (including source/AS binding).
    ParametersMalformed,    // Parameters TLV cannot carry K-values/Hold Time.
    AsMismatch,             // Autonomous System does not match local configuration.
    VridMismatch,           // Virtual Router ID does not match local configuration.
    KValueMismatch,         // K1-K6 differ from the local router.
    StaleSequence,          // Replayed/non-advancing control Sequence on Init/Goodbye.
    StaleCrSequence,        // Replayed/non-advancing CR-mode sequence.
    InvalidAck,             // Ack acknowledges a sequence this router never sent.
    HoldTimerExpired,       // Neighbor hold timer elapsed.
};

const char* rejectReasonCode(RejectReason reason);
std::string rejectReasonMessage(RejectReason reason);

} // namespace eigrpsec
