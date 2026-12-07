#pragma once

#include <cstdint>
#include <string>

namespace pkmv2 {

enum class Error : std::uint8_t {
    Ok = 0,
    InvalidArgument,
    MessageTooShort,
    BadMagic,
    BadVersion,
    TrailingBytes,
    UnknownControlType,
    UnknownSa,
    InvalidState,
    HandshakeOrder,
    HandshakeIncomplete,
    MessageRoleMismatch,
    MacInvalid,
    AkidMismatch,
    RandomMismatch,
    SuiteMismatch,
    TekEncodingInvalid,
    KeyUnwrapFailed,
    EksInvalid,
    EksUnknown,
    EksExpired,
    EksRevoked,
    TekNotReady,
    FrameInvalid,
    PnReplay,
    PnOutsideWindow,
    PnExhausted,
    RotationSequenceMismatch,
    NoAvailableEks,
    CryptoFailed,
    Internal
};

struct Status {
    Error code = Error::Ok;
    std::string detail;

    Status() = default;
    Status(Error errorCode, std::string message = {})
        : code(errorCode), detail(std::move(message)) {}

    bool ok() const { return code == Error::Ok; }
    explicit operator bool() const { return ok(); }
};

const char* toString(Error error);

}  // namespace pkmv2
