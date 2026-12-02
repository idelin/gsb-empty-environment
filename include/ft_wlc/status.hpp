#pragma once

#include <string>

namespace ft_wlc {

enum class ErrorCode {
    Ok = 0,
    InvalidArgument,
    TruncatedElement,
    InvalidIeSequence,
    MissingRsne,
    MissingMdie,
    MissingFtie,
    InvalidRsne,
    UnsupportedAkm,
    InvalidPmkidList,
    InvalidMdie,
    InvalidFtie,
    FtieSubelementOverflow,
    DuplicateKhId,
    InvalidSubelement,
    MicCountMismatch,
    MicVerificationFailed,
    KeyDerivationFailed,
    KeyNameBindingMismatch,
    IdentityMismatch,
    NonceMismatch,
    ReplayedSNonce,
    ReplayedANonce,
    StageOrderViolation,
    SessionNotFound,
    FrameParseError,
    UnsupportedMicAlgorithm
};

struct Status {
    ErrorCode code = ErrorCode::Ok;
    std::string message;

    explicit operator bool() const noexcept { return code == ErrorCode::Ok; }
};

inline Status okStatus() { return Status{}; }

inline Status failStatus(ErrorCode code, std::string message) {
    return Status{code, std::move(message)};
}

const char* errorCodeName(ErrorCode code);

}  // namespace ft_wlc
