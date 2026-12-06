#pragma once

#include <cstdint>
#include <string>
#include <utility>

namespace shim6 {

enum class ProtocolError : std::uint8_t {
    None = 0,
    TruncatedMessage,
    InvalidLength,
    InvalidHeaderLength,
    BadChecksum,
    UnsupportedPFlag,
    UnknownMessageType,
    BadContextTag,
    NonCanonicalOptionLength,
    DuplicateOption,
    MissingOption,
    InvalidLocatorList,
    InvalidAddress,
    UnauthorizedLocator,
    GenerationRollback,
    ValidatorEncoding,
    ValidatorMismatch,
    ValidatorExpired,
    ValidatorFutureWindow,
    ValidatorKeyUnknown,
    ValidatorReplay,
    NonceMismatch,
    ContextTagCollision,
    ContextNotFound,
    StateViolation,
    ProbeNonceMismatch,
    ProbeStateInvalid,
    PathSwitchRejected,
    TableCapacityExceeded,
    RandomFailure
};

const char* errorName(ProtocolError error);

class Status {
public:
    Status() : error_(ProtocolError::None) {}
    explicit Status(ProtocolError error, std::string message = {})
        : error_(error), message_(std::move(message)) {}

    bool ok() const { return error_ == ProtocolError::None; }
    explicit operator bool() const { return ok(); }

    ProtocolError error() const { return error_; }
    const std::string& message() const { return message_; }

    static Status success() { return Status{}; }
    static Status failure(ProtocolError error, std::string message = {}) {
        return Status{error, std::move(message)};
    }

private:
    ProtocolError error_;
    std::string message_;
};

template <typename T>
class Result {
public:
    Result(T value) : value_(std::move(value)), error_(ProtocolError::None) {}
    Result(ProtocolError error, std::string message = {})
        : error_(error), message_(std::move(message)) {}

    bool ok() const { return error_ == ProtocolError::None; }
    explicit operator bool() const { return ok(); }

    const T& value() const { return value_; }
    T& value() { return value_; }
    T take() { return std::move(value_); }

    ProtocolError error() const { return error_; }
    const std::string& message() const { return message_; }

private:
    T value_{};
    ProtocolError error_;
    std::string message_;
};

} // namespace shim6
