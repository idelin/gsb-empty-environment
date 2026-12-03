#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace matter_case {

enum class ErrorCode : uint16_t {
    Ok = 0,
    InvalidArgument,
    TlvTruncated,
    TlvInvalidControl,
    TlvUnsupportedTagControl,
    TlvInvalidLength,
    TlvDepthExceeded,
    TlvUnclosedContainer,
    TlvTrailingBytes,
    TlvDuplicateContextTag,
    TlvTypeMismatch,
    TlvMissingField,
    TlvInvalidValue,
    CryptoCallbackMissing,
    CryptoFailed,
    InvalidRandomLength,
    InvalidSessionId,
    InvalidEphemeralPublicKey,
    InvalidDestinationId,
    InvalidMessage,
    HandshakeState,
    EcdhFailed,
    HashFailed,
    HmacFailed,
    HkdfFailed,
    AeadFailed,
    SignatureInvalid,
    CertificateParse,
    CertificateAlgorithm,
    CertificateValidity,
    CertificateChain,
    FabricMismatch,
    FabricIdInvalid,
    NodeIdInvalid,
    CatInsufficient,
    BasicConstraintsInvalid,
    KeyUsageInvalid,
    CrossFabric,
    ReplayOrTranscriptMismatch,
};

struct Error {
    ErrorCode code = ErrorCode::Ok;
    std::string message;

    Error() = default;
    Error(ErrorCode code_value, std::string message_value = {})
        : code(code_value), message(std::move(message_value)) {}
};

struct Status {
    bool ok = true;
    Error error;

    static Status success() { return Status{}; }
    static Status failure(ErrorCode code, std::string message = {}) {
        return Status{false, Error{code, std::move(message)}};
    }
    explicit operator bool() const { return ok; }
};

template <typename T>
class Result {
public:
    Result(T value) : value_(std::move(value)) {}
    Result(Error error) : error_(std::move(error)) {}
    Result(ErrorCode code, std::string message = {})
        : error_(Error{code, std::move(message)}) {}

    bool ok() const { return value_.has_value(); }
    explicit operator bool() const { return ok(); }

    const T& value() const { return *value_; }
    T& value() { return *value_; }
    const T& get() const { return *value_; }
    T& get() { return *value_; }

    const Error& error() const { return error_; }

private:
    std::optional<T> value_;
    Error error_;
};

const char* errorCodeName(ErrorCode code);

}  // namespace matter_case
