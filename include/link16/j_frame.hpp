#pragma once

#include "types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace link16 {

// Canonical J-series message header (16 bytes, big-endian). The header is
// integrity-protected by both CVLL layers.
struct JSeriesHeader {
    uint8_t family = 0;              // J-message family, 0..7 (J0..J7)
    uint8_t number = 0;               // J-message number, 0..9
    uint16_t sourceTrack = 0;         // source track number (STN)
    uint16_t destinationTrack = 0;   // destination STN (0 = network broadcast)
    uint8_t flags = 0;                // J-level flags (e.g. acknowledgement request)
    uint32_t serial = 0;               // message serial within the source terminal

    static constexpr uint8_t kFlagAckRequested = 0x01;

    bool isValid() const;
    bool encode(std::array<uint8_t, kJHeaderSize>& output) const;
    static bool decode(const uint8_t* input, std::size_t length, JSeriesHeader& output);

    // Canonical label such as "J3.2".
    std::string label() const;
};

// Fixed 32-byte outer timeslot frame header. Routing fields (Epoch/Frame/Slot,
// CVLL period ids, lengths, flags) stay plaintext so the slot frame
// de-capsulation / scheduling module can route before security processing.
struct OuterFrameHeader {
    uint32_t magic = kFrameMagic;
    uint8_t version = kProtocolVersion;
    uint8_t flags = kFlagEncrypted | kFlagAuthenticated | kFlagJSeries;
    uint64_t epoch = 0;
    uint16_t frame = 0;
    uint16_t slot = 0;
    uint32_t transportPeriod = 0;
    uint32_t messagePeriod = 0;
    uint16_t jHeaderLength = kJHeaderSize;
    uint32_t payloadLength = 0;

    void encode(std::array<uint8_t, kOuterHeaderSize>& output) const;
    static bool decode(const uint8_t* input, std::size_t length, OuterFrameHeader& output);
};

// Decoded wire frame with owning byte storage and segment offsets.
struct DecodedFrame {
    std::vector<uint8_t> wire;
    OuterFrameHeader outer{};
    std::size_t jHeaderOffset = kOuterHeaderSize;
    std::size_t payloadOffset = 0;
    std::size_t messageTagOffset = 0;
    std::size_t transportTagOffset = 0;

    const uint8_t* jHeaderBytes() const;
    const uint8_t* payloadBytes() const;
    const uint8_t* messageTagBytes() const;
    const uint8_t* transportTagBytes() const;
};

// Structural parse with precise rejection reason. Performs all bounds checks;
// returns false for any malformed/truncated/garbled framing.
bool parseWireFrame(const std::vector<uint8_t>& wire, DecodedFrame& decoded,
                    RejectReason& reason);

// Assembles the canonical wire layout:
//   OuterHeader(32) || protectedJHeader(16) || encryptedPayload(n)
//   || messageTag(32) || transportTag(32)
std::vector<uint8_t> buildWireFrame(
    const OuterFrameHeader& outer,
    const std::array<uint8_t, kJHeaderSize>& protectedJHeader,
    const std::vector<uint8_t>& encryptedPayload,
    const std::array<uint8_t, kTagSize>& messageTag,
    const std::array<uint8_t, kTagSize>& transportTag);

} // namespace link16
