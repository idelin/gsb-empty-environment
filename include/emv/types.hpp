#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace emv {

using Bytes = std::vector<std::uint8_t>;

enum class ErrorCode {
    Ok = 0,
    InvalidArgument,
    MalformedTlv,
    TrailingTlvData,
    UnsupportedTagEncoding,
    NonMinimalTag,
    UnsupportedLength,
    NonMinimalLength,
    InvalidTagForm,
    DuplicateTag,
    MissingTag,
    AmbiguousTag,
    TlvLimitExceeded,
    InvalidCertificate,
    CertificateHashMismatch,
    CertificateExpired,
    CertificateIdentifierMismatch,
    CertificatePanMismatch,
    CertificateRemainderMismatch,
    CertificateExponentMismatch,
    AipUnavailable,
    AipNotAuthenticated,
    OdaDowngrade,
    OdaMethodMismatch,
    UnsupportedOdaMethod,
    MalformedSdad,
    SdadHashMismatch,
    SdadFieldMismatch,
    TransactionHashMismatch,
    UnpredictableNumberMissing,
    UnpredictableNumberMismatch,
    UnpredictableNumberNotIssued,
    UnpredictableNumberReplay,
    UnpredictableNumberExpired,
    HashUnavailable,
    RecoveryUnavailable,
    RecoverySizeMismatch
};

struct Status {
    ErrorCode code = ErrorCode::Ok;
    std::string message;

    bool ok() const noexcept { return code == ErrorCode::Ok; }
    explicit operator bool() const noexcept { return ok(); }

    static Status success() { return {}; }
    static Status failure(ErrorCode code, std::string message) {
        return Status{code, std::move(message)};
    }
};

template <typename T>
struct Result {
    T value{};
    Status status{};

    bool ok() const noexcept { return status.ok(); }
    explicit operator bool() const noexcept { return ok(); }

    static Result success(T value) {
        Result result;
        result.value = std::move(value);
        return result;
    }

    static Result failure(ErrorCode code, std::string message) {
        Result result;
        result.status = Status::failure(code, std::move(message));
        return result;
    }
};

Bytes concat(std::initializer_list<const Bytes*> parts);
Bytes concat(const Bytes& first, const Bytes& second);
bool contains_subsequence(const Bytes& haystack, const Bytes& needle);
bool constant_time_equal(const Bytes& first, const Bytes& second) noexcept;
std::string hex(const Bytes& value);

}  // namespace emv
