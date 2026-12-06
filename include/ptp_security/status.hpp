#pragma once

#include <string>

namespace ptpsec {

enum class Status {
    Ok,
    MalformedPacket,
    UnsupportedVersion,
    BadMessageLength,
    TlvChainTruncated,
    AuthenticationTlvMissing,
    MultipleAuthenticationTlvs,
    AuthenticationTlvNotLast,
    UnknownSecurityAssociation,
    UnknownKeyId,
    InvalidIcvLength,
    IcvTruncated,
    UnsupportedAuthIndicator,
    UnsupportedAlgorithm,
    CryptoError,
    AuthenticationFailed,
    ReplayDetected,
    SequenceOutsideWindow,
    PlaintextMessageRejected,
    DelayedPending,
    PendingNotFound,
    KeyChainAnchorMismatch,
    PrematureKeyDisclosure,
    DisclosureForUnknownPending,
    InvalidArgument
};

const char* statusName(Status status);

} // namespace ptpsec
