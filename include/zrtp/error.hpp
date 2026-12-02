#ifndef ZRTP_ERROR_HPP
#define ZRTP_ERROR_HPP

#include <cstddef>
#include <optional>
#include <string>

namespace zrtp {

enum class ErrorCode {
    None = 0,
    Truncated,
    Misaligned,
    BadZrtpPrefix,
    BadMagicCookie,
    BadMessagePrefix,
    BadLength,
    LengthMismatch,
    CrcMismatch,
    UnsupportedMessageType,
    MalformedMessage,
    SuiteListOverflow,
    InvalidAlgorithm,
    ReservedBitsSet,
    InvalidTransition,
    DuplicateMessage,
    HashChainMismatch,
    MacMismatch,
    HviMismatch,
    ZidMismatch,
    SameZid,
    RoleConflict,
    RetainedSecretMismatch,
    ReplayDetected,
    CryptoFailure,
    KeysUnavailable,
    NotComplete,
    InternalError
};

struct Error {
    ErrorCode code = ErrorCode::None;
    std::string message;
    std::size_t offset = 0;

    bool ok() const noexcept { return code == ErrorCode::None; }
};

class Status {
public:
    Status() = default;
    Status(const Error& error) : error_(error) {}

    static Status success() { return Status(); }
    static Status failure(ErrorCode code, std::string message,
                          std::size_t offset = 0) {
        return Status(Error{code, std::move(message), offset});
    }

    bool ok() const noexcept { return !error_.has_value(); }
    explicit operator bool() const noexcept { return ok(); }
    const Error& error() const noexcept { return *error_; }
    ErrorCode code() const noexcept {
        return error_ ? error_->code : ErrorCode::None;
    }

private:
    std::optional<Error> error_;
};

template <typename T>
class Result {
public:
    Result(T value) : value_(std::move(value)) {}
    Result(const Error& error) : error_(error) {}

    static Result success(T value) { return Result(std::move(value)); }
    static Result failure(ErrorCode code, std::string message,
                          std::size_t offset = 0) {
        return Result(Error{code, std::move(message), offset});
    }

    bool ok() const noexcept { return value_.has_value(); }
    explicit operator bool() const noexcept { return ok(); }
    const T& value() const noexcept { return *value_; }
    T& value() noexcept { return *value_; }
    const Error& error() const noexcept { return *error_; }
    ErrorCode code() const noexcept {
        return error_ ? error_->code : ErrorCode::None;
    }

private:
    std::optional<T> value_;
    std::optional<Error> error_;
};

}  // namespace zrtp

#endif  // ZRTP_ERROR_HPP
