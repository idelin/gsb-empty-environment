#pragma once

#include <cstdint>
#include <utility>

namespace bacnet::clause24 {

// Uniform error catalogue for the Clause 24 stack.  Callers that expose
// `open()` on a network interface should map every non-Ok result to the same
// protocol-level rejection so that distinct failure modes cannot be used as
// an oracle (in particular authentication vs. padding failures).
enum class Error : std::uint8_t {
    Ok = 0,
    MalformedFrame,
    Truncated,
    BadAddressLength,
    SignatureMissing,
    SignatureMalformed,
    AuthenticationRequired,
    EncryptedWithoutAuthentication,
    IllegalControlCombination,
    UnknownKey,
    KeyRevisionRevoked,
    KeyDowngrade,
    KeyRevisionExists,
    AuthenticationFailed,
    PaddingInvalid,
    DecryptFailed,
    TimestampOutOfWindow,
    MessageIdZero,
    MessageIdDuplicate,
    MessageIdTooOld,
    MessageIdExhausted,
    MessageIdWrapBlocked,
    InvalidArgument,
    Unsupported
};

const char* errorName(Error error);

// Status for operations that do not produce a value.
class Status {
public:
    Status() : error_(Error::Ok) {}
    Status(Error error) : error_(error) {}

    bool ok() const { return error_ == Error::Ok; }
    explicit operator bool() const { return ok(); }
    Error error() const { return error_; }

private:
    Error error_;
};

// Minimal C++17 result type (no std::expected available).
template <typename T>
class Result {
public:
    Result(const T& value) : ok_(true), value_(value), error_(Error::Ok) {}
    Result(T&& value) : ok_(true), value_(std::move(value)), error_(Error::Ok) {}
    Result(Error error) : ok_(false), value_{}, error_(error) {}

    bool ok() const { return ok_; }
    explicit operator bool() const { return ok_; }
    Error error() const { return error_; }

    const T& value() const { return value_; }
    T& value() { return value_; }
    T take() { return std::move(value_); }

private:
    bool ok_;
    T value_;
    Error error_;
};

} // namespace bacnet::clause24
