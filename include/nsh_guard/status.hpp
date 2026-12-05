#pragma once

#include <string>
#include <utility>

namespace nshguard {

enum class ErrorCode {
    Ok = 0,
    TruncatedFrame,
    BadVersion,
    ReservedBitSet,
    InvalidLength,
    LengthMismatch,
    UnsupportedMdType,
    TlvLengthReserved,
    TlvOutOfBounds,
    NonZeroPadding,
    CriticalUnknownTlv,
    DuplicateMacTlv,
    DuplicateSingletonTlv,
    InvalidMacTlv,
    UnsupportedMacMode,
    UnsupportedAlgorithm,
    InvalidArgument,
    UnknownKeyId,
    KeySpiScopeViolation,
    KeyTimeWindowViolation,
    MacMismatch,
    MissingMacTlv,
    MacModeDowngrade,
    MdTypeOneBypass,
    TtlExpired,
    UnknownSpi,
    SiIncreased,
    SiOutOfRange,
    SiNotExpected,
    OamUserData
};

struct Status {
    ErrorCode code = ErrorCode::Ok;
    std::string message;

    bool ok() const { return code == ErrorCode::Ok; }

    static Status success() { return Status{}; }

    static Status failure(ErrorCode error_code, std::string message) {
        return Status{error_code, std::move(message)};
    }
};

const char* errorCodeName(ErrorCode code);

}  // namespace nshguard
