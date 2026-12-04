#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <string>
#include <vector>

namespace ldacs {

using Byte = uint8_t;
using Bytes = std::vector<uint8_t>;
using Key16 = std::array<uint8_t, 16>;
using Key32 = std::array<uint8_t, 32>;
using MacTag = std::array<uint8_t, 32>;
using GcmTag = std::array<uint8_t, 16>;

constexpr uint8_t PROTOCOL_VERSION = 1;
constexpr size_t FRAME_HEADER_SIZE = 16;
constexpr size_t HMAC_TAG_SIZE = 32;
constexpr size_t GCM_TAG_SIZE = 16;
constexpr size_t NONCE_SIZE = 12;
constexpr size_t MAX_PAYLOAD_SIZE = 0xFFFF;

// Big-endian field helpers used by the wire codec and the nonce builder.
inline void putBe16(uint8_t* p, uint16_t value) {
    p[0] = static_cast<uint8_t>(value >> 8);
    p[1] = static_cast<uint8_t>(value & 0xFFu);
}

inline void putBe24(uint8_t* p, uint32_t value) {
    p[0] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    p[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>(value & 0xFFu);
}

inline void putBe32(uint8_t* p, uint32_t value) {
    p[0] = static_cast<uint8_t>((value >> 24) & 0xFFu);
    p[1] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    p[2] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    p[3] = static_cast<uint8_t>(value & 0xFFu);
}

inline void putBe64(uint8_t* p, uint64_t value) {
    for (int i = 7; i >= 0; --i) {
        p[7 - i] = static_cast<uint8_t>((value >> (i * 8)) & 0xFFu);
    }
}

inline uint16_t getBe16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline uint32_t getBe24(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 16) |
           (static_cast<uint32_t>(p[1]) << 8) |
           static_cast<uint32_t>(p[2]);
}

inline uint32_t getBe32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

// Constant-time byte comparison for authentication tags.
inline bool constantTimeEqual(const uint8_t* a, const uint8_t* b, size_t length) {
    uint8_t diff = 0;
    for (size_t i = 0; i < length; ++i) {
        diff = static_cast<uint8_t>(diff | (a[i] ^ b[i]));
    }
    return diff == 0;
}

// All failure modes surfaced by the library.
enum class AuthError {
    Ok = 0,
    InvalidArgument,
    MalformedFrame,        // truncated, bad version, bad length or reserved bits
    UnknownAircraft,       // no MAKE session for the 24-bit ICAO address
    GsNotAuthorized,       // GS-ID not in the aircraft provisioned roster
    ChannelNotAuthorized,  // DCH channel not in the assigned slot set
    MacMissing,            // control frame carries no HMAC tag
    MacMismatch,           // HMAC-SHA-256 verification failed
    GcmAuthFailed,         // AES-128-GCM tag verification failed
    ReplayDetected,        // duplicate counter inside the sliding window
    CounterRollback,       // counter older than the sliding window floor
    DirectionTypeMismatch, // e.g. BCCH/CCCH sent uplink
    HoSenderNotServing,    // handover command not issued by serving GS
    HoTargetUnauthorized,  // target GS not in the neighbor roster
    HoTargetSameAsServing, // handover command targets the current serving GS
    HoSequenceStale,       // handover sequence number did not advance
    HoStateConflict,        // handover completion/cancel with wrong state
    HoPayloadInvalid,      // handover TLV payload cannot be decoded
    CryptoFailure
};

inline const char* errorString(AuthError error) {
    switch (error) {
        case AuthError::Ok: return "ok";
        case AuthError::InvalidArgument: return "invalid argument";
        case AuthError::MalformedFrame: return "malformed frame";
        case AuthError::UnknownAircraft: return "unknown ICAO address (no MAKE session)";
        case AuthError::GsNotAuthorized: return "GS-ID not authorized for this aircraft";
        case AuthError::ChannelNotAuthorized: return "DCH channel/slot not authorized";
        case AuthError::MacMissing: return "control frame missing HMAC tag";
        case AuthError::MacMismatch: return "HMAC-SHA-256 authentication failed";
        case AuthError::GcmAuthFailed: return "AES-128-GCM authentication failed";
        case AuthError::ReplayDetected: return "replayed frame (duplicate counter)";
        case AuthError::CounterRollback: return "counter rollback outside replay window";
        case AuthError::DirectionTypeMismatch: return "frame direction incompatible with frame type";
        case AuthError::HoSenderNotServing: return "handover command from non-serving GS";
        case AuthError::HoTargetUnauthorized: return "handover target GS not authorized";
        case AuthError::HoTargetSameAsServing: return "handover target equals serving GS";
        case AuthError::HoSequenceStale: return "stale handover sequence number";
        case AuthError::HoStateConflict: return "handover state conflict";
        case AuthError::HoPayloadInvalid: return "invalid handover command payload";
        case AuthError::CryptoFailure: return "cryptographic operation failed";
    }
    return "unknown error";
}

} // namespace ldacs
