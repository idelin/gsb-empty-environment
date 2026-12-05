#pragma once

#include "wmbus/bytes.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>

namespace wmbus {

// Unified error codes for parsing, cryptography and security state machines.
enum class Err : int {
    Ok = 0,
    InvalidArgument,
    BufferTooShort,
    BadLField,
    BadAflLength,
    BadConfigField,
    LengthMismatch,
    FrameTooLarge,
    UnsupportedSecurityMode,
    AflMissingMac,
    AflUnsupportedFlag,
    UnknownDevice,
    ModeDowngrade,
    MissingAuthentication,
    NoUsableKey,
    UnknownKeyVersion,
    KeyRevoked,
    KeyInactive,
    BadKeyLength,
    BadMac,
    BadMarker,
    BadPadding,
    CryptoFailure,
    McrDuplicate,
    McrRollback,
    McrWrapLocked,
    FragmentIdentityMismatch,
    FragmentKeyVersionMismatch,
    FragmentMalformed,
    FragmentSequenceGap,
    FragmentDuplicate,
    FragmentOverlap,
    FragmentTooLarge,
    FragmentStateError,
};

const char* errString(Err error);

// Wire security modes carried by the 2-byte Configuration Field.
enum class SecurityMode : std::uint8_t {
    Plain = 0,   // mode 0: no security
    Mode5 = 5,   // AES-128-CBC, master key, derived IV, 0x2F2F marker
    Mode7 = 7,   // OMS v4: CMAC key derivation + truncated CMAC + zero-IV CBC
};

const char* securityModeName(SecurityMode mode);

enum class KeyState : std::uint8_t {
    Active = 0,
    Inactive = 1,
    Revoked = 2,
};

const char* keyStateName(KeyState state);

// Data-link address: raw 2-byte M-field (manufacturer code) followed by the
// raw 6-byte A-field (4-byte device number, version, device type). All bytes
// are kept in wire order so KDF/IV construction matches the on-wire fields.
struct DeviceAddress {
    std::array<Byte, 2> m{};
    std::array<Byte, 6> a{};

    // M-field || A-field, 8 bytes, used as the per-device state key.
    Bytes identityBytes() const {
        Bytes key;
        key.reserve(8);
        key.insert(key.end(), m.begin(), m.end());
        key.insert(key.end(), a.begin(), a.end());
        return key;
    }

    // First four A-field bytes = device identification number (wire order).
    std::array<Byte, 4> deviceId() const {
        return {a[0], a[1], a[2], a[3]};
    }

    std::string identityHex() const { return toHex(ByteView(identityBytes())); }

    bool operator==(const DeviceAddress& other) const {
        return m == other.m && a == other.a;
    }

    bool operator!=(const DeviceAddress& other) const { return !(*this == other); }
};

std::string deviceKeyString(const DeviceAddress& address);

// Security-relevant events emitted by the engine for auditing / SIEM hooks.
struct SecurityEvent {
    enum class Kind {
        ModeDowngrade,
        MissingMac,
        MacVerifyFailed,
        KeyVersionRejected,
        ReplayDuplicate,
        ReplayRollback,
        McrWrap,
        FragmentRejected,
        LengthViolation,
        MarkerFailure,
        DeviceUnknown,
        RekeyReset,
    };

    Kind kind = Kind::ModeDowngrade;
    std::string device;
    std::uint32_t mcr = 0;
    Err code = Err::Ok;
    std::string detail;
};

using EventSink = std::function<void(const SecurityEvent&)>;

using EventKind = SecurityEvent::Kind;

// Lightweight Result<T> that never throws for protocol/security failures.
template <typename T>
class Result {
public:
    Result(T value) : value_(std::move(value)), error_(Err::Ok) {}

    Result(Err error) : error_(error) {}

    bool ok() const { return error_ == Err::Ok; }
    explicit operator bool() const { return ok(); }

    const T& value() const { return value_; }
    T& value() { return value_; }

    const T& operator*() const { return value_; }
    T& operator*() { return value_; }

    const T* operator->() const { return &value_; }
    T* operator->() { return &value_; }

    Err error() const { return error_; }

private:
    T value_ = T{};
    Err error_;
};

} // namespace wmbus
