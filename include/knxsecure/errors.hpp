#pragma once

#include <cstdint>

namespace knxsecure {

enum class Error : std::uint8_t {
    Ok = 0,
    InvalidArgument,
    TruncatedFrame,
    MalformedFrame,
    BadChecksum,
    NotExtendedFrame,
    NotSecureApci,
    InvalidScf,
    UnsupportedService,
    UnknownKey,
    AuthenticationFailed,
    EmptyPayload,
    PayloadTooLong,
    ReplayDetected,
    SequenceRollback,
    SequenceExhausted,
    InvalidSequence,
    ScfPolicyViolation,
    WrongDestination,
    SyncNotPending,
    SyncChallengeExpired,
    SyncChallengeMismatch,
    SyncRequestReplay,
    SyncRequestPending,
    InternalError,
};

const char* errorName(Error error);

}  // namespace knxsecure
