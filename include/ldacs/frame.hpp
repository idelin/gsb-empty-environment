#pragma once

#include "ldacs/common.hpp"

namespace ldacs {

// LDACS control/user plane frame types carried in the low nibble of wire
// byte 0 (high nibble = protocol version).
enum class FrameType : uint8_t {
    BCCH = 0x1, // Broadcast Control Channel (GS -> aircraft)
    CCCH = 0x2, // Common Control Channel (GS -> aircraft, resource allocation)
    DCCH = 0x3, // Dedicated Control Channel (bidirectional)
    DCH = 0x4   // Dedicated Traffic Channel / user plane (bidirectional)
};

// Direction is a security context: keys are derived separately per direction.
enum class Direction : uint8_t {
    Downlink = 0x0, // Ground station -> aircraft
    Uplink = 0x1    // Aircraft -> ground station
};

// Channel class selects the key family: control-plane MAC vs user-plane AEAD.
enum class ChannelClass : uint8_t {
    Control = 0x0,
    Data = 0x1
};

const char* toString(FrameType type);
const char* toString(Direction direction);
ChannelClass channelClassOf(FrameType type);
bool frameTypeFromByte(uint8_t value, FrameType& type);

// Security control byte (wire offset 1) bit layout.
constexpr uint8_t SECCTL_AUTH = 0x80;     // frame carries an authentication tag
constexpr uint8_t SECCTL_ENC = 0x40;     // payload is AEAD encrypted (DCH)
constexpr uint8_t SECCTL_HANDOVER = 0x20; // payload is a handover command
constexpr uint8_t SECCTL_DIR_UL = 0x01;  // direction = uplink
constexpr uint8_t SECCTL_RESERVED_MASK = 0x1E; // bits 1..4 must be zero

// Wire offset 13 flags byte: only the key-epoch bit is defined.
constexpr uint8_t HFLAGS_KEY_EPOCH = 0x01;

struct FrameHeader {
    uint8_t version = PROTOCOL_VERSION;
    FrameType type = FrameType::BCCH;
    Direction direction = Direction::Downlink;
    bool authPresent = true;
    bool encrypted = false;
    bool handover = false;
    uint8_t keyEpoch = 0; // 0 or 1 key-epoch selector
    uint32_t icaoAddress = 0;  // 24-bit ICAO aircraft address
    uint16_t gsId = 0;         // 16-bit ground station identifier
    uint8_t channelId = 0;     // 8-bit LDACS channel/slot identifier
    uint32_t superframe = 0;   // 24-bit superframe counter (wire field)
    uint16_t multiframe = 0;   // 16-bit multiframe counter
    uint16_t payloadLength = 0; // bytes of wire payload following the header
};

struct ParsedFrame {
    FrameHeader header;
    Bytes payload; // wire payload: plaintext for control, ciphertext for DCH
    Bytes tag;     // appended authenticator (32 B HMAC or 16 B GCM)
    Bytes raw;     // complete original frame bytes
};

struct FrameParseResult {
    AuthError error = AuthError::Ok;
    ParsedFrame frame;

    bool ok() const { return error == AuthError::Ok; }
};

// Static codec for the fixed 16-byte LDACS authentication frame header.
class FrameCodec {
public:
    // Serialize the header into exactly FRAME_HEADER_SIZE bytes. Validates the
    // field ranges that cannot be expressed by the wire widths.
    static AuthError encodeHeader(const FrameHeader& header,
                                 uint8_t output[FRAME_HEADER_SIZE]);

    // Build header || payload || tag.
    static Bytes assemble(const uint8_t header[FRAME_HEADER_SIZE],
                         const Bytes& payload, const Bytes& tag);

    // Parse and structurally validate a complete frame. Cryptographic
    // verification is performed by LdacsAuthenticator, not here.
    static FrameParseResult parse(const Bytes& raw);

    static size_t tagSizeFor(const FrameHeader& header);
};

// Unified 40-bit link sequence: superframe (24) << 16 | multiframe (16).
uint64_t frameSequence(const FrameHeader& header);

} // namespace ldacs
