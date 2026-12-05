#pragma once

#include "mioty/common.hpp"

#include <cstdint>

namespace mioty {

constexpr std::uint8_t PROTOCOL_VERSION = 1;

// flags byte layout:
//   bit 7    : direction (1 = downlink, 0 = uplink)
//   bits 6..0: reserved, MUST be zero
constexpr std::uint8_t FLAG_DIRECTION_DOWNLINK = 0x80u;
constexpr std::uint8_t FLAG_RESERVED_MASK = 0x7Fu;

constexpr std::size_t FRAME_HEADER_SIZE = 19;
constexpr std::size_t FRAME_TAG_SIZE = TAG32_SIZE;
constexpr std::size_t MAX_FRAME_PAYLOAD = 1024;

enum class FrameType : std::uint8_t {
    AttachRequest = 0x01,
    AttachAccept = 0x02,
    AttachReject = 0x03,
    UplinkData = 0x04,
    DownlinkData = 0x05,
    Detach = 0x06,
};

const char* frameTypeName(FrameType type);
bool knownFrameType(std::uint8_t raw);

// Canonical direction implied by a frame type.
Direction directionOfFrameType(FrameType type);
bool isDataFrameType(FrameType type);

struct FrameHeader {
    std::uint8_t version = PROTOCOL_VERSION;
    FrameType type = FrameType::UplinkData;
    std::uint8_t flags = 0;
    Eui64 eui{};
    std::uint16_t shortAddress = 0;
    std::uint32_t counter = 0;
    std::uint16_t payloadLength = 0;

    Direction direction() const {
        return (flags & FLAG_DIRECTION_DOWNLINK) != 0 ? Direction::Downlink
                                                     : Direction::Uplink;
    }
    void setDirection(Direction direction) {
        flags = (direction == Direction::Downlink) ? FLAG_DIRECTION_DOWNLINK : 0x00u;
    }
    bool reservedBitsZero() const { return (flags & FLAG_RESERVED_MASK) == 0; }
};

// Serialize the 19-byte fixed header (big-endian).
Bytes serializeHeader(const FrameHeader& header);

// Parse only the fixed header from a wire buffer. Requires at least
// FRAME_HEADER_SIZE bytes; does not validate semantics or the tag.
Error parseFrameHeader(const Bytes& wire, FrameHeader& out);

// Build a header with the common fields filled in.
FrameHeader makeHeader(FrameType type, Direction direction, const Eui64& eui,
                       std::uint16_t shortAddress, std::uint32_t counter);

// Seal a frame: CTR-encrypt plaintext, compute truncated CMAC over the
// canonical header followed by the ciphertext, append the 4-byte tag.
Result<Bytes> sealFrame(const Bytes& key, FrameHeader header, const Bytes& plaintext);
Result<Bytes> sealFrame(const Bytes& key, FrameType type, Direction direction,
                        const Eui64& eui, std::uint16_t shortAddress,
                        std::uint32_t counter, const Bytes& plaintext);

struct DecodedFrame {
    FrameHeader header;
    Bytes plaintext;
    Tag32 tag{};
};

// Full ingress: structural checks, CMAC verification (constant time) and CTR
// decryption. Stateful replay/session checks are performed by SecureLink.
Result<DecodedFrame> openFrame(const Bytes& key, const Bytes& wire);

// Validate version / reserved / type / type-direction consistency.
Error validateHeaderRules(const FrameHeader& header);

} // namespace mioty
