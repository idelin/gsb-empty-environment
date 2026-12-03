#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dlms {
namespace auth {

using Bytes = std::vector<std::uint8_t>;

enum class SecuritySuite : std::uint8_t {
    Suite0 = 0,
    Suite1 = 1,
    Suite2 = 2
};

enum class ErrorCode {
    Ok = 0,
    InvalidArgument,
    InvalidConfiguration,
    InvalidState,
    TruncatedData,
    MalformedBer,
    NonCanonicalBerLength,
    InvalidBerTag,
    InvalidOid,
    MalformedAssociation,
    DuplicateField,
    WrongApplicationContext,
    PlaintextContextDowngrade,
    WrongMechanism,
    BadSystemTitle,
    ChallengeTooShort,
    ChallengeTooLong,
    MalformedProtectedFrame,
    UnsupportedSecuritySuite,
    SecuritySuiteMismatch,
    SecurityPolicyViolation,
    AuthenticationBitRequired,
    EncryptionBitRequired,
    AuthenticationRequired,
    ServiceNotAllowedBeforeAuthentication,
    PassOrderViolation,
    ProofMismatch,
    CryptoFailure,
    ReplayDetected,
    InvocationCounterExhausted,
    PersistenceFailure,
    InternalError
};

struct Status {
    ErrorCode code = ErrorCode::Ok;
    std::string message;

    bool ok() const noexcept { return code == ErrorCode::Ok; }
    explicit operator bool() const noexcept { return ok(); }

    static Status success() { return Status{}; }

    static Status failure(ErrorCode value, std::string text) {
        Status status;
        status.code = value;
        status.message = std::move(text);
        return status;
    }
};

template <typename T>
struct Result {
    Status status;
    T value;

    explicit Result(T result)
        : status(Status::success()), value(std::move(result)) {}

    explicit Result(Status result)
        : status(std::move(result)), value() {}

    bool ok() const noexcept { return status.ok(); }
    explicit operator bool() const noexcept { return ok(); }

    const T& operator*() const { return value; }
    T& operator*() { return value; }
    const T* operator->() const { return &value; }
    T* operator->() { return &value; }

    static Result success(T result) { return Result(std::move(result)); }
    static Result failure(ErrorCode code, std::string message) {
        return Result(Status::failure(code, std::move(message)));
    }
};

inline bool status_ok(const Status& status) { return status.ok(); }

struct SystemTitle {
    std::array<std::uint8_t, 8> bytes{};

    bool operator==(const SystemTitle& other) const noexcept {
        return bytes == other.bytes;
    }
    bool operator!=(const SystemTitle& other) const noexcept {
        return !(*this == other);
    }

    Bytes toBytes() const { return Bytes(bytes.begin(), bytes.end()); }
};

inline Result<SystemTitle> system_title_from_bytes(const Bytes& input) {
    if (input.size() != 8) {
        return Result<SystemTitle>::failure(
            ErrorCode::BadSystemTitle,
            "System Title must contain exactly 8 bytes");
    }
    SystemTitle title;
    for (std::size_t i = 0; i < title.bytes.size(); ++i) {
        title.bytes[i] = input[i];
    }
    return Result<SystemTitle>::success(title);
}

struct Oid {
    std::vector<std::uint32_t> arcs;

    bool operator==(const Oid& other) const noexcept {
        return arcs == other.arcs;
    }
    bool operator!=(const Oid& other) const noexcept { return !(*this == other); }
};

inline Oid ln_referencing_with_ciphering_oid() {
    return Oid{{2, 16, 756, 5, 8, 1, 1, 3}};
}

inline Oid ln_referencing_oid() {
    return Oid{{2, 16, 756, 5, 8, 1, 1, 1}};
}

inline Oid sn_referencing_with_ciphering_oid() {
    return Oid{{2, 16, 756, 5, 8, 1, 1, 4}};
}

inline Oid hls_gmac_mechanism_oid() {
    return Oid{{2, 16, 756, 5, 8, 2, 5}};
}

inline bool constant_time_equal(const std::uint8_t* left,
                                const std::uint8_t* right,
                                std::size_t length) noexcept {
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference = static_cast<std::uint8_t>(difference | (left[i] ^ right[i]));
    }
    return difference == 0;
}

}  // namespace auth
}  // namespace dlms
