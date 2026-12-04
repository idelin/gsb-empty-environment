#pragma once

#include <string>

namespace teap {

enum class ErrorCode {
    Ok = 0,
    InvalidArgument,
    Truncated,
    TrailingBytes,
    InvalidEapHeader,
    UnsupportedEapType,
    InvalidTeapVersion,
    InvalidTeapFlags,
    InvalidTeapHeader,
    LengthOverflow,
    LengthMismatch,
    FragmentOrder,
    UnexpectedLengthBit,
    TlvTruncated,
    TlvTrailing,
    UnknownMandatoryTlv,
    ReservedTlvBit,
    InvalidTlvLength,
    InvalidResultValue,
    InvalidIdentityType,
    InvalidPasswordTlv,
    InvalidCryptoBindingLength,
    InvalidCryptoBindingVersion,
    CryptoBindingVersionMismatch,
    CryptoBindingSubTypeMismatch,
    CryptoBindingPolicy,
    NonceMismatch,
    NonceReplay,
    MacMismatch,
    MissingCryptoBinding,
    MissingIntermediateResult,
    IntermediateResultFailed,
    EarlyResult,
    InvalidState,
    DuplicateRound,
    InternalCryptoError
};

struct Status {
    ErrorCode code = ErrorCode::Ok;
    std::string message;

    bool ok() const noexcept { return code == ErrorCode::Ok; }

    static Status success() { return Status{}; }

    static Status failure(ErrorCode error, std::string detail) {
        return Status{error, std::move(detail)};
    }
};

const char* error_code_name(ErrorCode code);

} // namespace teap
