#pragma once

#include <string>
#include <utility>

namespace hdcp23 {

enum class ErrorCode {
    Ok = 0,
    InvalidArgument,
    MalformedMessage,
    TrailingBytes,
    InvalidState,
    CertificateVerificationFailed,
    SrmVerificationFailed,
    SrmVersionRollback,
    RevokedReceiver,
    HPrimeMismatch,
    LPrimeMismatch,
    LcTimeout,
    CircuitOpen,
    MissingSessionKeys,
    CryptoCallbackFailed,
    RandomSourceFailed
};

struct Status {
    ErrorCode code = ErrorCode::Ok;
    std::string message;

    bool ok() const noexcept { return code == ErrorCode::Ok; }
    explicit operator bool() const noexcept { return ok(); }

    static Status success() { return Status{}; }

    static Status failure(ErrorCode error_code, std::string detail = {}) {
        return Status{error_code, std::move(detail)};
    }
};

}  // namespace hdcp23
