#pragma once

#include <cstdint>

namespace ibrc {

enum class MessageOp : std::uint8_t {
    Send,
    Write,
    Read,
    Atomic,
};

enum class AtomicOp : std::uint8_t {
    FetchAdd,
    CompareSwap,
};

enum class QpState : std::uint8_t {
    Reset,
    Init,
    Rtr,
    Rts,
    Error,
};

enum class QpErrorCode : std::uint8_t {
    None = 0,
    InvalidState,
    InvalidPsn,
    InvalidPacket,
    MalformedReassembly,
    LocalLength,
    RemoteAccess,
    ResponseResourceExhausted,
    RetryExceeded,
    RnrRetryExceeded,
    UnsupportedOperation,
};

enum class NakCode : std::uint8_t {
    PsnSequenceError = 0,
    InvalidRequest = 1,
    RemoteAccessError = 2,
    RemoteOperationError = 3,
    InvalidRdRequest = 4,
};

inline const char* to_string(QpState state) noexcept {
    switch (state) {
        case QpState::Reset:
            return "RESET";
        case QpState::Init:
            return "INIT";
        case QpState::Rtr:
            return "RTR";
        case QpState::Rts:
            return "RTS";
        case QpState::Error:
            return "ERR";
    }
    return "UNKNOWN";
}

inline const char* to_string(QpErrorCode error) noexcept {
    switch (error) {
        case QpErrorCode::None:
            return "NONE";
        case QpErrorCode::InvalidState:
            return "INVALID_STATE";
        case QpErrorCode::InvalidPsn:
            return "INVALID_PSN";
        case QpErrorCode::InvalidPacket:
            return "INVALID_PACKET";
        case QpErrorCode::MalformedReassembly:
            return "MALFORMED_REASSEMBLY";
        case QpErrorCode::LocalLength:
            return "LOCAL_LENGTH";
        case QpErrorCode::RemoteAccess:
            return "REMOTE_ACCESS";
        case QpErrorCode::ResponseResourceExhausted:
            return "RESPONSE_RESOURCE_EXHAUSTED";
        case QpErrorCode::RetryExceeded:
            return "RETRY_EXCEEDED";
        case QpErrorCode::RnrRetryExceeded:
            return "RNR_RETRY_EXCEEDED";
        case QpErrorCode::UnsupportedOperation:
            return "UNSUPPORTED_OPERATION";
    }
    return "UNKNOWN";
}

}  // namespace ibrc
