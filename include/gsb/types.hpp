#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace gsb {

// 64-bit Thunderbolt/USB4 Route String.
// Byte 0 (least significant) encodes the downstream port taken at depth 0
// (host router -> depth-1 router); each following byte encodes the next hop.
// Depth 0 is the host router and is represented by 0. Maximum depth is 6, so
// only bytes 0..5 may be used; the two high bytes (bits 48..63) MUST be zero.
using RouteString = uint64_t;

struct Uuid {
    std::array<uint8_t, 16> bytes{};

    bool operator==(const Uuid& other) const { return bytes == other.bytes; }
    bool operator!=(const Uuid& other) const { return !(*this == other); }
    bool operator<(const Uuid& other) const { return bytes < other.bytes; }

    // Canonical 8-4-4-4-12 lowercase hex representation.
    std::string to_string() const;

    // Parses a canonical UUID string (with or without dashes). Returns false
    // when the text does not contain exactly 128 hex bits.
    static bool parse(const std::string& text, Uuid& out);
};

// Thunderbolt/USB4 security levels (SL0..SL3).
enum class SecurityLevel : uint8_t {
    None = 0,                 // SL0: no security, PCIe tunnels automatic
    UserAuthorization = 1,    // SL1: explicit per-(RouteString, UUID) approval
    SecureConnect = 2,        // SL2: SL1 plus HMAC-SHA256 mutual challenge
    DisplayPortOnly = 3       // SL3: PCIe tunnels forbidden, DP only
};

const char* securityLevelName(SecurityLevel level);  // "SL0 (None)" ...
const char* securityLevelShort(SecurityLevel level); // "SL0" ...

enum class SleepState : uint8_t { S3, S4 };
const char* sleepStateName(SleepState state);

enum class Error : uint16_t {
    Ok = 0,
    InvalidArgument,

    // Route String validation
    RouteHighBytesNonZero,
    RouteNonContiguous,
    RouteDepthExceeded,
    InvalidRoute,

    // DROM parsing
    DromNullPointer,
    DromTruncatedHeader,
    DromBadMagic,
    DromUnsupportedVersion,
    DromBadHeaderLength,
    DromLengthTooSmall,
    DromTruncatedImage,
    DromBadPayload,
    DromCrcMismatch,

    // Topology
    AlreadyAttached,
    NotFound,

    // Authorization / security policy
    Sl3PcieBlocked,
    NotApproved,
    AncestorNotAuthorized,
    ChallengeNotStarted,
    ChallengeNotCompleted,
    ChallengeStateInvalid,
    ChallengeReplayed,
    ChallengeMismatch,
    UnknownChallengeSession,
    DeviceKeyNotRegistered,
    Sleeping,

    // Pre-boot ACL and HopID allocation
    AclFull,
    AclDenied,
    PrebootIommuGate,
    HopPoolExhausted,
    HopIdReserved,
    HopIdOutOfRange,
    HopIdAlreadyAllocated,
    HopIdNotAllocated
};

const char* errorMessage(Error error);

// Void-ish operation result with the same accessor shape as Result<T>.
class Status {
public:
    Status() : error_(Error::Ok) {}
    explicit Status(Error error) : error_(error) {}

    bool ok() const { return error_ == Error::Ok; }
    explicit operator bool() const { return ok(); }
    Error error() const { return error_; }

    static Status success() { return Status(Error::Ok); }
    static Status failure(Error error) { return Status(error); }

private:
    Error error_;
};

// Result carrying a value on success.
template <typename T>
class Result {
public:
    static Result success(T value) {
        Result result;
        result.value_ = std::move(value);
        result.error_ = Error::Ok;
        return result;
    }

    static Result failure(Error error) {
        Result result;
        result.error_ = error;
        return result;
    }

    bool ok() const { return error_ == Error::Ok; }
    explicit operator bool() const { return ok(); }

    Error error() const { return error_; }

    const T& value() const { return value_; }
    T& value() { return value_; }
    T&& take() { return std::move(value_); }

    const T& operator*() const { return value_; }
    T& operator*() { return value_; }
    const T* operator->() const { return &value_; }
    T* operator->() { return &value_; }

private:
    Error error_ = Error::Ok;
    T value_{};
};

// Entropy source abstraction so tests can inject deterministic bytes.
class RandomSource {
public:
    virtual ~RandomSource() = default;
    virtual void fill(uint8_t* destination, std::size_t length) = 0;
};

// Standard-library only entropy source (random_device + seeded mixer).
class SystemRandomSource final : public RandomSource {
public:
    void fill(uint8_t* destination, std::size_t length) override;
};

} // namespace gsb
