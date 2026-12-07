#pragma once

#include "bissca/aes128.hpp"

namespace bissca::ts {

constexpr size_t PACKET_SIZE = 188;
constexpr uint16_t PID_MASK = 0x1FFF;

// Raw 2-bit transport scrambling control values (ISO/IEC 13818-1).
enum class Tsc : uint8_t {
    Clear = 0,    // 00: not scrambled (cleartext)
    Reserved = 1, // 01: reserved, treated as a fault by this profile
    Even = 2,     // 10: scrambled with the even control word
    Odd = 3       // 11: scrambled with the odd control word
};

struct TsHeader {
    uint8_t sync = TS_SYNC_BYTE;
    bool transportErrorIndicator = false;
    bool payloadUnitStartIndicator = false;
    bool transportPriority = false;
    uint16_t pid = 0;            // 13-bit
    uint8_t tsc = 0;             // raw 2-bit value
    uint8_t adaptationControl = 1; // raw 2-bit AFC
    uint8_t continuityCounter = 0; // 4-bit

    bool hasAdaptationField = false;
    bool payloadPresent = true;
    uint8_t adaptationLength = 0; // adaptation_field_length value (content bytes after the length octet)
    Bytes adaptationField;        // adaptation field content (excluding the length octet)
    size_t payloadOffset = 4;     // byte offset of the payload within the 188-byte packet
};

struct TsPacket {
    TsHeader header;
    Bytes raw;   // exactly 188 bytes
    Bytes payload; // payload region copy (empty for adaptation-only packets)
};

TsPacket parsePacket(const uint8_t* data, size_t length);
TsPacket parsePacket(const Bytes& packet);

size_t payloadLength(const TsHeader& header);

// Build a well-formed 188-byte TS packet.
// adaptation == nullptr  -> AFC=01 payload-only, payload.size() must be 184.
// adaptation != nullptr -> AFC=11 carrying the supplied adaptation content;
//                          5 + adaptation->size() + payload.size() must equal 188.
Bytes buildPacket(uint16_t pid, uint8_t tsc, uint8_t continuityCounter,
                  const Bytes& payload, const Bytes* adaptation = nullptr,
                  bool payloadUnitStart = false, bool transportError = false,
                  bool priority = false);

// Deterministic per-packet IV derived from the active control word and the
// parsed header context (PID/TSC/AFC/CC/payload length) via HMAC-SHA-256.
Bytes derivePacketIv(const TsHeader& header, const Bytes& cw, size_t payloadLength);
Bytes derivePacketIv(const TsHeader& header, const Bytes& cw);

// Length-preserving AES-128-CBC-CTS scramble/descramble of the payload region.
Bytes scramblePayload(const TsHeader& header, const Bytes& cw, const Bytes& plainPayload);
Bytes descramblePayload(const TsHeader& header, const Bytes& cw, const Bytes& scrambledPayload);

// Return a copy of the 188-byte packet with the payload replaced by plaintext
// and the TSC bits forced to 00 (the descrambled output handed to the host).
Bytes withClearPayload(const TsPacket& packet, const Bytes& plainPayload);

const char* tscName(uint8_t tsc);

} // namespace bissca::ts
