#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace iopmp {

using Pa = std::uint64_t;
using EntryIndex = std::size_t;
using DomainId = std::size_t;
using Rrid = std::uint32_t;

constexpr Rrid kInvalidRrid = 0xFFFFFFFFu;

enum class AddressMode : std::uint8_t {
    Off = 0,
    Tor = 1,
    Na4 = 2,
    Napot = 3,
};

enum class AccessType : std::uint8_t {
    Read = 0,
    Write = 1,
};

// Unified status returned by every mutating / validation operation.
enum class Status : std::uint8_t {
    Ok = 0,
    InvalidArgument,
    UnsupportedGeometry,
    ModeUnsupported,
    MisalignedBoundary,
    OutOfRange,
    EntryLocked,
    DomainLocked,
    SrcmdLocked,
    NoMapping,
    Denied,
    NotVerified,
    NotLocked,
    Conflict,
};

const char* toString(Status status);
const char* toString(AddressMode mode);
const char* toString(AccessType access);

// Lightweight Result used instead of C++23 std::expected.
template <typename T>
class Result {
public:
    Result(T value) : status_(Status::Ok), value_(value) {}
    Result(Status status) : status_(status) {}

    operator bool() const { return status_ == Status::Ok; }
    Status status() const { return status_; }
    const T& value() const { return value_; }
    T& value() { return value_; }

private:
    Status status_;
    T value_{};
};

struct Decision {
    bool allowed = false;
    bool matched = false;
    EntryIndex matchIndex = 0;
    DomainId domain = 0;

    static Decision allow(EntryIndex index, DomainId dom) {
        return Decision{true, true, index, dom};
    }
    static Decision deny() { return Decision{}; }
    // Matched by an entry whose permission bits do not allow the access.
    static Decision denyMatched(EntryIndex index, DomainId dom) {
        return Decision{false, true, index, dom};
    }
};

inline const char* toString(Status status) {
    switch (status) {
        case Status::Ok: return "Ok";
        case Status::InvalidArgument: return "InvalidArgument";
        case Status::UnsupportedGeometry: return "UnsupportedGeometry";
        case Status::ModeUnsupported: return "ModeUnsupported";
        case Status::MisalignedBoundary: return "MisalignedBoundary";
        case Status::OutOfRange: return "OutOfRange";
        case Status::EntryLocked: return "EntryLocked";
        case Status::DomainLocked: return "DomainLocked";
        case Status::SrcmdLocked: return "SrcmdLocked";
        case Status::NoMapping: return "NoMapping";
        case Status::Denied: return "Denied";
        case Status::NotVerified: return "NotVerified";
        case Status::NotLocked: return "NotLocked";
        case Status::Conflict: return "Conflict";
    }
    return "Unknown";
}

inline const char* toString(AddressMode mode) {
    switch (mode) {
        case AddressMode::Off: return "OFF";
        case AddressMode::Tor: return "TOR";
        case AddressMode::Na4: return "NA4";
        case AddressMode::Napot: return "NAPOT";
    }
    return "?";
}

inline const char* toString(AccessType access) {
    return access == AccessType::Read ? "R" : "W";
}

}  // namespace iopmp
