// PANA message header and message codec (RFC 5191 section 3.2 / 10.2).
//
// Fixed 16-octet header:
//   0..1   Reserved (uint16, MUST be zero)
//   2..3   Message Length (uint16, total message including header and padding)
//   4..5   Flags (uint16): bit0 R, bit1 S, bit2 C, bit3 A, bit4 P, bit5 I,
//          bits 6..15 reserved (this engine rejects any set bit)
//   6..7   Message Type (uint16)
//   8..11  Session Identifier (uint32)
//   12..15 Sequence Number (uint32)
#pragma once

#include "pana/avp.hpp"

namespace pana {

constexpr std::size_t PANA_HEADER_SIZE = 16;
constexpr std::size_t PANA_MAX_MESSAGE_LENGTH = 0xFFFF;

enum class MessageType : std::uint16_t {
    PanaClientInitiation = 1,  // PCI
    PanaAuthRequest = 2,       // PAR
    PanaAuthAnswer = 3,        // PAN
    PanaTerminationRequest = 4,  // PTR
    PanaTerminationAnswer = 5,   // PTN
    PanaNotificationRequest = 6,  // PNR
    PanaNotificationAnswer = 7,   // PNA
};

const char* messageTypeName(MessageType type);
bool isRequestType(MessageType type);
bool isAnswerType(MessageType type);

// Pairing of a request type with its answer type. Returns the same type for
// PCI (which has no dedicated answer; PAR starts the session instead).
MessageType answerTypeFor(MessageType requestType);

// Flag bit masks inside the 16-bit Flags field (network order).
constexpr std::uint16_t FLAG_R = 0x8000u;  // Request
constexpr std::uint16_t FLAG_S = 0x4000u;  // Start (first PAR/PAN)
constexpr std::uint16_t FLAG_C = 0x2000u;  // Complete (last PAR/PAN)
constexpr std::uint16_t FLAG_A = 0x1000u;  // re-Authentication (PNR/PNA)
constexpr std::uint16_t FLAG_P = 0x0800u;  // Ping (PNR/PNA)
constexpr std::uint16_t FLAG_I = 0x0400u;  // IP reconfiguration (PAR only)
constexpr std::uint16_t FLAG_KNOWN_MASK =
    FLAG_R | FLAG_S | FLAG_C | FLAG_A | FLAG_P | FLAG_I;  // 0xFC00
constexpr std::uint16_t FLAG_RESERVED_MASK = static_cast<std::uint16_t>(~FLAG_KNOWN_MASK);  // 0x03FF

struct FlagView {
    bool request = false;
    bool start = false;
    bool complete = false;
    bool reauth = false;
    bool ping = false;
    bool ipReconfig = false;

    std::uint16_t raw() const;
    static FlagView fromRaw(std::uint16_t flags);
};

// Result-Code AVP values (RFC 5191 section 10.4.1 / IANA).
enum class ResultCode : std::uint32_t {
    Success = 0,
    AuthenticationRejected = 1,
    AuthorizationRejected = 2,
};

// Termination-Cause AVP values (RFC 5191 section 10.4.2).
enum class TerminationCause : std::uint32_t {
    Logout = 1,
    SessionTimeout = 4,
    Administrative = 8,
};

// Algorithm identifiers used by this engine's HMAC-SHA-256 profile.
// The engine implements the SHA-256 instantiation of the RFC 5191
// Integrity-Algorithm / PRF-Algorithm negotiation rather than the mandatory
// HMAC-SHA1-160 baseline.
constexpr std::uint32_t INTEGRITY_ALG_HMAC_SHA256_256 = 0x00000002u;
constexpr std::uint32_t PRF_ALG_HMAC_SHA256 = 0x00000002u;
constexpr std::size_t AUTH_MAC_LENGTH_SHA256 = 32;

struct PanaMessage {
    MessageType type = MessageType::PanaClientInitiation;
    std::uint16_t flags = 0;
    std::uint32_t sessionId = 0;
    std::uint32_t sequence = 0;
    std::vector<Avp> avps;

    FlagView flagView() const { return FlagView::fromRaw(flags); }

    const Avp* findAvp(std::uint32_t code) const { return pana::findAvp(avps, code); }
    Avp* findAvpMutable(std::uint32_t code) { return pana::findAvpMutable(avps, code); }
    bool hasAvp(std::uint32_t code) const { return findAvp(code) != nullptr; }
    bool hasAuth() const { return hasAvp(AVP_CODE_AUTH); }

    // Serialize to the exact wire representation.
    Bytes encode() const;

    // Validate the flag/type matrix and reserved flag bits. Throws.
    static void validateFlags(MessageType type, std::uint16_t flags);
};

// Decode one complete PANA datagram (buffer size must equal Message Length).
// Performs header, flag, AVP framing/padding and duplicate-AVP validation.
PanaMessage decodeMessage(const Bytes& datagram);
PanaMessage decodeMessage(const Byte* data, std::size_t size);

}  // namespace pana
