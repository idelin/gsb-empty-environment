#pragma once

#include <cstdint>
#include <string>
#include <utility>

namespace gponsec {

// Unified error codes for the GPON link-security engine.
// The library never throws for protocol/validation failures so it can be
// embedded in OLT/ONU TC stacks built with exceptions disabled.
enum class GponError : uint8_t {
    Ok = 0,
    InvalidArgument,
    CrcMismatch,
    MalformedMessage,
    UnknownMessageType,
    WrongDirection,
    UnauthorizedPort,
    PortNotProvisioned,
    EncryptionDisabled,
    NoActiveKey,
    KeyStateError,
    FragmentIncomplete,
    FragmentConflict,
    SwitchTimeInPast,
    SwitchTimeConflict,
    ReplayDetected,
    CounterStale,
    CounterWrapAnomaly,
    CounterJumpTooLarge,
    KeyMismatch,
    RngFailure,
    InternalError
};

const char* errorName(GponError code);
std::string errorDescription(GponError code);

// Operation status for functions that do not return a value.
struct Status {
    GponError code = GponError::Ok;
    std::string detail;

    bool ok() const { return code == GponError::Ok; }

    static Status success() { return Status{}; }
    static Status failure(GponError code, std::string detail = {}) {
        return Status{code, std::move(detail)};
    }
};

// Minimal expected-like result container (C++17, no dependencies).
template <typename T>
class Result {
public:
    static Result<T> ok(T value) {
        Result<T> result;
        result.value_ = std::move(value);
        result.error_ = GponError::Ok;
        return result;
    }

    static Result<T> fail(GponError error, std::string detail = {}) {
        Result<T> result;
        result.error_ = error;
        result.detail_ = std::move(detail);
        return result;
    }

    bool ok() const { return error_ == GponError::Ok; }
    GponError error() const { return error_; }
    const std::string& detail() const { return detail_; }

    const T& value() const { return value_; }
    T& value() { return value_; }
    T take() { return std::move(value_); }

private:
    GponError error_ = GponError::Ok;
    std::string detail_;
    T value_{};
};

} // namespace gponsec
