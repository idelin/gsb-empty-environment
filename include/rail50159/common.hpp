#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace rail50159 {

using Bytes = std::vector<std::uint8_t>;

inline Bytes bytesFromString(const std::string& text) {
    return Bytes(text.begin(), text.end());
}

inline std::string stringFromBytes(const Bytes& bytes) {
    return std::string(bytes.begin(), bytes.end());
}

enum class ErrorCode : std::uint32_t {
    Ok = 0,
    InvalidArgument,
    KeyTooShort,
    FrameTooShort,
    MagicMismatch,
    VersionMismatch,
    HeaderLengthMismatch,
    TruncatedFrame,
    CrcMismatch,
    MacMismatch,
    DowngradeRejected,
    UnsupportedAuthSuite,
    UnknownFrameType,
    SenderIdMismatch,
    ReceiverIdMismatch,
    ConnectionMismatch,
    ReflectionDetected,
    HandshakeStateInvalid,
    HandshakeNonceMismatch,
    ChannelNotConnected,
    ChannelClosed,
    CloseStateInvalid,
    CloseNonceMismatch,
    SequenceReplay,
    SequenceDuplicate,
    SequenceOld,
    SequenceWindowOverflow,
    TimestampExpired,
    FutureTimestamp,
    RttExceeded,
    EchoTimestampUnknown,
    PayloadTooShort,
    InternalError
};

std::string errorText(ErrorCode code);

struct Error {
    ErrorCode code = ErrorCode::Ok;
    std::string message;

    bool ok() const noexcept { return code == ErrorCode::Ok; }
    explicit operator bool() const noexcept { return ok(); }
};

Error makeError(ErrorCode code, std::string message = {});

}  // namespace rail50159
