#pragma once

#include <cstdint>

namespace rplsec {

enum class ErrorCode : std::uint8_t {
    Ok = 0,
    InvalidArgument,
    PacketTooShort,
    InvalidIcmpType,
    UnsupportedControlCode,
    MalformedSecuritySection,
    UnsupportedAlgorithm,
    UnsupportedKeyMode,
    UnsupportedSecurityLevel,
    MalformedControlBody,
    MalformedOption,
    AuthenticationFailed,
    EncryptionFailed,
    CounterExhausted,
    UnknownKey,
    RevokedKey,
    PlaintextNotAllowed,
    SecurityDowngrade,
    ReplayDetected,
    VersionRegression,
    InvalidRank,
    InfiniteRank,
    CcNotPending,
    CcNotResponse,
    CcNonceMismatch,
    CcCounterInvalid,
    KeyAlreadyRegistered,
    KeyNotFound,
    InternalError,
    Count
};

inline const char* errorCodeName(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::Ok:
        return "ok";
    case ErrorCode::InvalidArgument:
        return "invalid argument";
    case ErrorCode::PacketTooShort:
        return "packet too short";
    case ErrorCode::InvalidIcmpType:
        return "invalid ICMPv6 type";
    case ErrorCode::UnsupportedControlCode:
        return "unsupported RPL control code";
    case ErrorCode::MalformedSecuritySection:
        return "malformed security section";
    case ErrorCode::UnsupportedAlgorithm:
        return "unsupported security algorithm";
    case ErrorCode::UnsupportedKeyMode:
        return "unsupported key identifier mode";
    case ErrorCode::UnsupportedSecurityLevel:
        return "unsupported security level";
    case ErrorCode::MalformedControlBody:
        return "malformed control body";
    case ErrorCode::MalformedOption:
        return "malformed RPL option";
    case ErrorCode::AuthenticationFailed:
        return "authentication failed";
    case ErrorCode::EncryptionFailed:
        return "encryption failed";
    case ErrorCode::CounterExhausted:
        return "security counter exhausted";
    case ErrorCode::UnknownKey:
        return "unknown key";
    case ErrorCode::RevokedKey:
        return "revoked key";
    case ErrorCode::PlaintextNotAllowed:
        return "plaintext control frame not allowed";
    case ErrorCode::SecurityDowngrade:
        return "security level downgrade";
    case ErrorCode::ReplayDetected:
        return "replay detected";
    case ErrorCode::VersionRegression:
        return "DODAG version regression";
    case ErrorCode::InvalidRank:
        return "invalid DIO rank";
    case ErrorCode::InfiniteRank:
        return "infinite DIO rank";
    case ErrorCode::CcNotPending:
        return "unsolicited consistency check response";
    case ErrorCode::CcNotResponse:
        return "consistency check response flag missing";
    case ErrorCode::CcNonceMismatch:
        return "consistency check nonce mismatch";
    case ErrorCode::CcCounterInvalid:
        return "consistency check counter invalid";
    case ErrorCode::KeyAlreadyRegistered:
        return "key already registered";
    case ErrorCode::KeyNotFound:
        return "key not found";
    case ErrorCode::InternalError:
        return "internal error";
    case ErrorCode::Count:
        break;
    }
    return "unknown error";
}

} // namespace rplsec
