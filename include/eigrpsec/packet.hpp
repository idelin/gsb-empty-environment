// eigrpsec/packet.hpp - RFC 7868 EIGRP wire framing: 20-byte fixed header
// plus Type/Length/Value TLV sequence, strict bounds and checksum rules.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace eigrpsec {

constexpr uint8_t kEigrpVersion = 2;
constexpr std::size_t kEigrpHeaderLength = 20;

// EIGRP opcodes (RFC 7868 Section 3.1).
enum class EigrpOpcode : uint8_t {
    Update = 1,
    Request = 2,
    Query = 3,
    Reply = 4,
    Hello = 5,
    SiaQuery = 6,
    SiaReply = 7,
};

const char* opcodeName(EigrpOpcode opcode);
bool isValidOpcode(uint8_t opcode);

// Header flags (RFC 7868 Section 3.1).
constexpr uint32_t kFlagInit = 0x00000001u;  // Init
constexpr uint32_t kFlagCr = 0x00000002u;    // Conditional Receive
constexpr uint32_t kFlagRs = 0x00000004u;    // Restart
constexpr uint32_t kFlagEot = 0x00000008u;   // End of Table

// Well-known TLV types.
constexpr uint16_t kTlvParameters = 0x0001;
constexpr uint16_t kTlvAuthentication = 0x0002;
constexpr uint16_t kTlvSequence = 0x0003;
constexpr uint16_t kTlvSoftwareVersion = 0x0004;
constexpr uint16_t kTlvMulticastSequence = 0x0005;
constexpr uint16_t kTlvIpv4InternalRoutes = 0x0102;
constexpr uint16_t kTlvIpv4ExternalRoutes = 0x0103;
constexpr uint16_t kTlvIpv6InternalRoutes = 0x0402;
constexpr uint16_t kTlvIpv6ExternalRoutes = 0x0403;

struct EigrpHeader {
    uint8_t version = kEigrpVersion;
    uint8_t opcode = static_cast<uint8_t>(EigrpOpcode::Hello);
    uint16_t checksum = 0;
    uint32_t flags = 0;
    uint32_t sequence = 0;
    uint32_t ack = 0;
    uint16_t virtualRouterId = 0;
    uint16_t autonomousSystem = 0;
};

// Logical TLV for building packets (Length is derived from value.size()).
struct Tlv {
    uint16_t type = 0;
    std::vector<uint8_t> value;
};

// A TLV as found on the wire, with its exact offsets.
struct ParsedTlv {
    uint16_t type = 0;
    uint16_t length = 0; // Total TLV length including the 4-byte Type/Length header.
    std::vector<uint8_t> value;
    std::size_t offset = 0; // Offset of the Type field inside the packet.
};

enum class ParseErrorCode {
    None,
    PacketTooShort,
    BadVersion,
    BadOpcode,
    BadChecksum,
    TlvHeaderTruncated,
    TlvLengthTooSmall,
    TlvOverrun,
    TrailingBytes,
    DuplicateAuthenticationTlv,
};

struct ParseError {
    ParseErrorCode code = ParseErrorCode::None;
    std::string message;
};

const char* parseErrorCodeName(ParseErrorCode code);

struct ParsedPacket {
    EigrpHeader header{};
    std::vector<ParsedTlv> tlvs;
    std::vector<uint8_t> raw;
    std::size_t authenticationTlvIndex = static_cast<std::size_t>(-1);
};

struct ParseResult {
    bool valid = false;
    ParsedPacket packet;
    ParseError error;
};

// Strictly parses a complete EIGRP datagram. When verifyChecksum is true the
// RFC 1071 checksum over the whole packet (checksum field treated as zero)
// is verified. On failure `result.packet` may still contain the decoded
// header/TLVs for diagnostics.
ParseResult parseEigrpPacket(const uint8_t* data, std::size_t length,
                             bool verifyChecksum = true);
ParseResult parseEigrpPacket(const std::vector<uint8_t>& packet,
                             bool verifyChecksum = true);

// Big-endian wire helpers.
uint16_t readBe16(const uint8_t* pointer);
uint32_t readBe32(const uint8_t* pointer);
void writeBe16(uint8_t* pointer, uint16_t value);
void writeBe32(uint8_t* pointer, uint32_t value);

std::vector<uint8_t> encodeEigrpHeader(const EigrpHeader& header);
std::vector<uint8_t> encodeTlv(uint16_t type, const std::vector<uint8_t>& value);

// Serializes the header and TLVs. If computeChecksum is true the checksum
// field is filled (RFC 1071 over the whole packet). Otherwise the header's
// checksum value is written verbatim (used while constructing a signed
// packet whose checksum must stay zero during MAC computation).
std::vector<uint8_t> buildEigrpPacket(const EigrpHeader& header,
                                      const std::vector<Tlv>& tlvs,
                                      bool computeChecksum = true);

// Returns true when the opcode/flags describe an Init-flagged Update.
bool isInitUpdate(const EigrpHeader& header);

} // namespace eigrpsec
