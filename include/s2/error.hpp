#pragma once

#include <cstdint>

namespace s2 {

enum class S2Status : std::uint8_t {
    Ok = 0,
    InvalidArgument,
    MalformedFrame,
    TruncatedFrame,
    MalformedExtension,
    UnknownCriticalExtension,
    UnsupportedVersion,
    HomeIdMismatch,
    NodeMismatch,
    UnknownSession,
    SpanNotEstablished,
    SpanStateInvalid,
    MpanNotEstablished,
    MpanStateInvalid,
    MosResyncRequired,
    LevelDowngrade,
    KeyNotConfigured,
    ReplayWindow,
    AuthenticationFailed,
    DrbgFailure,
    CryptoError,
    BufferTooSmall
};

const char* toString(S2Status status);

}  // namespace s2
