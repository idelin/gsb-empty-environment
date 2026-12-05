#include "eigrpsec/packet.hpp"

#include "eigrpsec/checksum.hpp"

#include <sstream>

namespace eigrpsec {

const char* opcodeName(EigrpOpcode opcode) {
    switch (opcode) {
        case EigrpOpcode::Update: return "Update";
        case EigrpOpcode::Request: return "Request";
        case EigrpOpcode::Query: return "Query";
        case EigrpOpcode::Reply: return "Reply";
        case EigrpOpcode::Hello: return "Hello";
        case EigrpOpcode::SiaQuery: return "SIA-Query";
        case EigrpOpcode::SiaReply: return "SIA-Reply";
    }
    return "Unknown";
}

bool isValidOpcode(uint8_t opcode) {
    return opcode >= 1 && opcode <= 7;
}

const char* parseErrorCodeName(ParseErrorCode code) {
    switch (code) {
        case ParseErrorCode::None: return "None";
        case ParseErrorCode::PacketTooShort: return "PacketTooShort";
        case ParseErrorCode::BadVersion: return "BadVersion";
        case ParseErrorCode::BadOpcode: return "BadOpcode";
        case ParseErrorCode::BadChecksum: return "BadChecksum";
        case ParseErrorCode::TlvHeaderTruncated: return "TlvHeaderTruncated";
        case ParseErrorCode::TlvLengthTooSmall: return "TlvLengthTooSmall";
        case ParseErrorCode::TlvOverrun: return "TlvOverrun";
        case ParseErrorCode::TrailingBytes: return "TrailingBytes";
        case ParseErrorCode::DuplicateAuthenticationTlv: return "DuplicateAuthenticationTlv";
    }
    return "Unknown";
}

uint16_t readBe16(const uint8_t* pointer) {
    return static_cast<uint16_t>((uint32_t(pointer[0]) << 8) | uint32_t(pointer[1]));
}

uint32_t readBe32(const uint8_t* pointer) {
    return (uint32_t(pointer[0]) << 24) | (uint32_t(pointer[1]) << 16) |
           (uint32_t(pointer[2]) << 8) | uint32_t(pointer[3]);
}

void writeBe16(uint8_t* pointer, uint16_t value) {
    pointer[0] = static_cast<uint8_t>(value >> 8);
    pointer[1] = static_cast<uint8_t>(value & 0xff);
}

void writeBe32(uint8_t* pointer, uint32_t value) {
    pointer[0] = static_cast<uint8_t>(value >> 24);
    pointer[1] = static_cast<uint8_t>(value >> 16);
    pointer[2] = static_cast<uint8_t>(value >> 8);
    pointer[3] = static_cast<uint8_t>(value & 0xff);
}

std::vector<uint8_t> encodeEigrpHeader(const EigrpHeader& header) {
    std::vector<uint8_t> bytes(kEigrpHeaderLength, 0);
    bytes[0] = header.version;
    bytes[1] = header.opcode;
    writeBe16(bytes.data() + 2, header.checksum);
    writeBe32(bytes.data() + 4, header.flags);
    writeBe32(bytes.data() + 8, header.sequence);
    writeBe32(bytes.data() + 12, header.ack);
    writeBe16(bytes.data() + 16, header.virtualRouterId);
    writeBe16(bytes.data() + 18, header.autonomousSystem);
    return bytes;
}

std::vector<uint8_t> encodeTlv(uint16_t type, const std::vector<uint8_t>& value) {
    std::vector<uint8_t> bytes;
    bytes.reserve(4 + value.size());
    bytes.push_back(static_cast<uint8_t>(type >> 8));
    bytes.push_back(static_cast<uint8_t>(type & 0xff));
    const uint32_t totalLength = 4u + static_cast<uint32_t>(value.size());
    if (totalLength > 0xffffu) {
        return {};
    }
    bytes.push_back(static_cast<uint8_t>(totalLength >> 8));
    bytes.push_back(static_cast<uint8_t>(totalLength & 0xff));
    bytes.insert(bytes.end(), value.begin(), value.end());
    return bytes;
}

std::vector<uint8_t> buildEigrpPacket(const EigrpHeader& header,
                                      const std::vector<Tlv>& tlvs,
                                      bool computeChecksum) {
    EigrpHeader wireHeader = header;
    if (computeChecksum) {
        wireHeader.checksum = 0;
    }

    std::vector<uint8_t> packet = encodeEigrpHeader(wireHeader);
    for (const Tlv& tlv : tlvs) {
        const uint32_t totalLength = 4u + static_cast<uint32_t>(tlv.value.size());
        if (totalLength > 0xffffu) {
            // TLV exceeds the 16-bit Length field; callers must keep TLVs bounded.
            return {};
        }
        packet.push_back(static_cast<uint8_t>(tlv.type >> 8));
        packet.push_back(static_cast<uint8_t>(tlv.type & 0xff));
        packet.push_back(static_cast<uint8_t>(totalLength >> 8));
        packet.push_back(static_cast<uint8_t>(totalLength & 0xff));
        packet.insert(packet.end(), tlv.value.begin(), tlv.value.end());
    }

    if (computeChecksum) {
        patchEigrpChecksum(packet);
    }
    return packet;
}

bool isInitUpdate(const EigrpHeader& header) {
    return header.opcode == static_cast<uint8_t>(EigrpOpcode::Update) &&
           (header.flags & kFlagInit) != 0;
}

ParseResult parseEigrpPacket(const uint8_t* data, std::size_t length,
                             bool verifyChecksum) {
    ParseResult result;
    result.packet.raw.assign(data, data + length);

    auto fail = [&](ParseErrorCode code, const std::string& message) -> ParseResult {
        result.valid = false;
        result.error = {code, message};
        return result;
    };

    if (data == nullptr || length < kEigrpHeaderLength) {
        return fail(ParseErrorCode::PacketTooShort,
                    "EIGRP packet is shorter than the 20-byte fixed header");
    }

    ParsedPacket& packet = result.packet;
    packet.header.version = data[0];
    packet.header.opcode = data[1];
    packet.header.checksum = readBe16(data + 2);
    packet.header.flags = readBe32(data + 4);
    packet.header.sequence = readBe32(data + 8);
    packet.header.ack = readBe32(data + 12);
    packet.header.virtualRouterId = readBe16(data + 16);
    packet.header.autonomousSystem = readBe16(data + 18);

    if (packet.header.version != kEigrpVersion) {
        std::ostringstream stream;
        stream << "unsupported EIGRP version " << static_cast<unsigned>(packet.header.version)
               << " (required version 2)";
        return fail(ParseErrorCode::BadVersion, stream.str());
    }

    if (!isValidOpcode(packet.header.opcode)) {
        std::ostringstream stream;
        stream << "unknown EIGRP opcode " << static_cast<unsigned>(packet.header.opcode);
        return fail(ParseErrorCode::BadOpcode, stream.str());
    }

    // Walk the TLV sequence with strict bounds and exact end alignment.
    std::size_t offset = kEigrpHeaderLength;
    while (offset < length) {
        const std::size_t remaining = length - offset;
        if (remaining < 4) {
            return fail(ParseErrorCode::TlvHeaderTruncated,
                        "fewer than 4 octets remain for a TLV Type/Length header");
        }

        ParsedTlv tlv;
        tlv.offset = offset;
        tlv.type = readBe16(data + offset);
        tlv.length = readBe16(data + offset + 2);

        if (tlv.length < 4) {
            std::ostringstream stream;
            stream << "TLV type 0x" << std::hex << tlv.type << std::dec
                   << " declares length " << tlv.length << " (< 4)";
            return fail(ParseErrorCode::TlvLengthTooSmall, stream.str());
        }

        const std::size_t tlvEnd = offset + tlv.length;
        if (tlvEnd > length) {
            std::ostringstream stream;
            stream << "TLV type 0x" << std::hex << tlv.type << std::dec
                   << " length " << tlv.length << " overruns packet end at offset " << offset;
            return fail(ParseErrorCode::TlvOverrun, stream.str());
        }

        tlv.value.assign(data + offset + 4, data + tlvEnd);
        packet.tlvs.push_back(std::move(tlv));

        const ParsedTlv& stored = packet.tlvs.back();
        if (stored.type == kTlvAuthentication) {
            if (packet.authenticationTlvIndex != static_cast<std::size_t>(-1)) {
                return fail(ParseErrorCode::DuplicateAuthenticationTlv,
                            "more than one Authentication TLV (type 0x0002) present");
            }
            packet.authenticationTlvIndex = packet.tlvs.size() - 1;
        }

        offset = tlvEnd;
    }

    if (offset != length) {
        return fail(ParseErrorCode::TrailingBytes,
                    "TLV sequence does not align exactly with the packet end");
    }

    if (verifyChecksum) {
        const uint16_t expected = eigrpChecksumWithFieldZeroed(data, length);
        if (expected != packet.header.checksum) {
            std::ostringstream stream;
            stream << "EIGRP checksum mismatch: stored 0x" << std::hex
                   << packet.header.checksum << ", computed 0x" << expected;
            return fail(ParseErrorCode::BadChecksum, stream.str());
        }
    }

    result.valid = true;
    return result;
}

ParseResult parseEigrpPacket(const std::vector<uint8_t>& packet, bool verifyChecksum) {
    return parseEigrpPacket(packet.data(), packet.size(), verifyChecksum);
}

} // namespace eigrpsec
