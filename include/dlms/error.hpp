#pragma once

#include <stdexcept>
#include <string>
#include <utility>

namespace dlms {

// Stable error codes. Callers (and the unit tests) branch on these instead of
// matching localized message text.
enum class ErrorCode {
    Ok = 0,

    // Decoding / BER
    MalformedApdu,
    Truncated,
    BadTag,
    NonCanonicalLength,
    IndefiniteLength,
    LengthOverflow,
    InvalidOid,
    NonCanonicalOid,
    MissingField,
    BadAxdr,

    // Association validation
    BadApplicationContext,
    PlaintextContextDowngrade,
    UnsupportedMechanism,
    BadAssociationResult,
    BadSystemTitle,
    BadSystemTitleLength,
    WeakChallenge,
    ChallengeTooLong,
    EqualChallenges,
    TitleMismatch,

    // Global protection frames
    BadFrameTag,
    BadSecurityControl,
    UnsupportedSecuritySuite,
    SecurityDowngrade,
    BadTagLength,
    MissingCryptoCallback,
    CryptoVerifyFailed,
    ChallengeTagMismatch,
    TokenBindingMismatch,

    // Invocation counter state
    IcDuplicate,
    IcRollback,
    IcSaturation,
    PersistenceError,

    // Session / authorization
    UnexpectedPhase,
    AuthIncomplete,
    InvalidArgument,
    InternalError
};

const char* error_code_name(ErrorCode code);

struct ErrorInfo {
    ErrorCode code = ErrorCode::Ok;
    std::string message;

    bool ok() const { return code == ErrorCode::Ok; }
    explicit operator bool() const { return code != ErrorCode::Ok; }
};

// Minimal Result monad used by every parsing/verification entry point.
template <typename T>
class Result {
public:
    Result(const T& value) : value_(value), has_value_(true) {}
    Result(T&& value) : value_(std::move(value)), has_value_(true) {}
    Result(ErrorInfo error) : error_(std::move(error)), has_value_(false) {}

    bool ok() const { return has_value_; }
    explicit operator bool() const { return has_value_; }

    const T& value() const { return value_; }
    T& value() { return value_; }

    const ErrorInfo& error() const { return error_; }

    T value_or(T fallback) const { return has_value_ ? value_ : std::move(fallback); }

private:
    T value_{};
    ErrorInfo error_;
    bool has_value_ = false;
};

struct Unit {};

using Status = Result<Unit>;

inline Status ok_status() { return Status(Unit{}); }

inline ErrorInfo make_error(ErrorCode code, std::string message) {
    return ErrorInfo{code, std::move(message)};
}

inline Status fail_status(ErrorCode code, std::string message) {
    return Status(ErrorInfo{code, std::move(message)});
}

template <typename T>
Result<T> make_ok(T value) {
    return Result<T>(std::move(value));
}

template <typename T>
Result<T> make_fail(ErrorCode code, std::string message) {
    return Result<T>(ErrorInfo{code, std::move(message)});
}

// Exception variant for hosts that prefer exceptions. The library's primary
// API returns Status/Result; this is provided for convenience.
class DlmsException : public std::runtime_error {
public:
    DlmsException(ErrorCode code, std::string message)
        : std::runtime_error(std::move(message)), code_(code) {}

    ErrorCode code() const noexcept { return code_; }

private:
    ErrorCode code_;
};

}  // namespace dlms
