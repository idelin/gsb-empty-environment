#include "tcg_opal/packet.hpp"

namespace tcg::opal {

Result<ParsedComPacket> parseComPacket(ByteView buffer, bool strict) {
    if (buffer.size() < kComPacketHeaderSize) {
        return Result<ParsedComPacket>(OpalError::BufferTruncated,
                                        "ComPacket smaller than 20-byte header");
    }

    ParsedComPacket parsed{};
    const Byte* com = buffer.data();
    parsed.com.reserved = beLoad32(com + 0);
    parsed.com.comId = beLoad16(com + 4);
    parsed.com.comIdExtension = beLoad16(com + 6);
    parsed.com.outstandingData = beLoad32(com + 8);
    parsed.com.minTransfer = beLoad32(com + 12);
    parsed.com.length = beLoad32(com + 16);

    if (strict && parsed.com.reserved != 0) {
        return Result<ParsedComPacket>(OpalError::InvalidComPacket,
                                        "ComPacket Reserved field is non-zero");
    }
    if (strict && (parsed.com.length % 4u) != 0) {
        return Result<ParsedComPacket>(OpalError::FrameAlignment,
                                        "ComPacket Length is not a multiple of 4");
    }
    if (parsed.com.length > buffer.size() - kComPacketHeaderSize) {
        return Result<ParsedComPacket>(OpalError::ComPacketLengthMismatch,
                                        "ComPacket Length exceeds available bytes");
    }

    parsed.packetBytes = buffer.subspan(kComPacketHeaderSize, parsed.com.length);
    ByteView packetBuffer = parsed.packetBytes;
    if (packetBuffer.size() < kPacketHeaderSize) {
        return Result<ParsedComPacket>(OpalError::InvalidPacket,
                                        "Packet smaller than 24-byte header");
    }

    const Byte* pkt = packetBuffer.data();
    parsed.packet.tperSessionNumber = beLoad32(pkt + 0);
    parsed.packet.hostSessionNumber = beLoad32(pkt + 4);
    parsed.packet.sequenceNumber = beLoad32(pkt + 8);
    parsed.packet.reserved = beLoad16(pkt + 12);
    parsed.packet.ackType = beLoad16(pkt + 14);
    parsed.packet.acknowledgement = beLoad32(pkt + 16);
    parsed.packet.length = beLoad32(pkt + 20);

    if (strict && parsed.packet.reserved != 0) {
        return Result<ParsedComPacket>(OpalError::InvalidPacket,
                                        "Packet Reserved field is non-zero");
    }
    if (strict && (parsed.packet.length % 4u) != 0) {
        return Result<ParsedComPacket>(OpalError::FrameAlignment,
                                        "Packet Length is not a multiple of 4");
    }
    if (parsed.packet.length > packetBuffer.size() - kPacketHeaderSize) {
        return Result<ParsedComPacket>(OpalError::PacketLengthMismatch,
                                        "Packet Length exceeds available bytes");
    }

    parsed.packetPayload = packetBuffer.subspan(kPacketHeaderSize, parsed.packet.length);
    ByteView subBuffer = parsed.packetPayload;
    if (subBuffer.size() < kSubPacketHeaderSize) {
        return Result<ParsedComPacket>(OpalError::InvalidSubPacket,
                                        "SubPacket smaller than 8-byte header");
    }

    parsed.sub.kind = subBuffer[0];
    parsed.sub.reserved = {subBuffer[1], subBuffer[2], subBuffer[3]};
    parsed.sub.length = beLoad32(subBuffer.data() + 4);

    if (strict && parsed.sub.kind != kSubPacketKindData) {
        return Result<ParsedComPacket>(OpalError::InvalidSubPacket,
                                        "SubPacket Kind is not the data kind (0x00)");
    }
    if (strict && (parsed.sub.reserved[0] != 0 || parsed.sub.reserved[1] != 0 ||
                   parsed.sub.reserved[2] != 0)) {
        return Result<ParsedComPacket>(OpalError::InvalidSubPacket,
                                        "SubPacket Reserved bytes are non-zero");
    }
    if (parsed.sub.length > subBuffer.size() - kSubPacketHeaderSize) {
        return Result<ParsedComPacket>(OpalError::SubPacketLengthMismatch,
                                        "SubPacket Length exceeds its payload");
    }

    parsed.tokens = subBuffer.subspan(kSubPacketHeaderSize, parsed.sub.length);

    if (strict) {
        const std::size_t subPacketWire = kSubPacketHeaderSize + parsed.sub.length;
        for (std::size_t i = subPacketWire; i < subBuffer.size(); ++i) {
            if (subBuffer[i] != 0) {
                return Result<ParsedComPacket>(OpalError::NonZeroPadding,
                                                "Packet padding contains non-zero bytes");
            }
        }
    }

    return parsed;
}

std::vector<Byte> buildSubPacket(ByteView tokens, Byte kind) {
    ByteWriter writer;
    writer.writeU8(kind);
    writer.writeU8(0);
    writer.writeU8(0);
    writer.writeU8(0);
    writer.writeU32Be(static_cast<std::uint32_t>(tokens.size()));
    writer.writeView(tokens);
    return writer.takeBuffer();
}

std::vector<Byte> buildPacket(const PacketFields& fields, ByteView subPacket) {
    ByteWriter writer;
    writer.writeU32Be(fields.tperSessionNumber);
    writer.writeU32Be(fields.hostSessionNumber);
    writer.writeU32Be(fields.sequenceNumber);
    writer.writeU16Be(fields.reserved);
    writer.writeU16Be(fields.ackType);
    writer.writeU32Be(fields.acknowledgement);

    const std::size_t payloadLength = alignUp4(subPacket.size());
    writer.writeU32Be(static_cast<std::uint32_t>(payloadLength));

    writer.writeView(subPacket);
    writer.padTo4();
    return writer.takeBuffer();
}

std::vector<Byte> buildComPacket(const ComPacketFields& fields, ByteView packet) {
    ByteWriter writer;
    writer.writeU32Be(fields.reserved);
    writer.writeU16Be(fields.comId);
    writer.writeU16Be(fields.comIdExtension);
    writer.writeU32Be(fields.outstandingData);
    writer.writeU32Be(fields.minTransfer);
    writer.writeU32Be(static_cast<std::uint32_t>(packet.size()));
    writer.writeView(packet);
    return writer.takeBuffer();
}

std::vector<Byte> buildLayeredComPacket(std::uint16_t comId,
                                        const PacketFields& packetFields,
                                        ByteView tokens) {
    const std::vector<Byte> subPacket = buildSubPacket(tokens);
    const std::vector<Byte> packet = buildPacket(packetFields, ByteView(subPacket));
    ComPacketFields comFields;
    comFields.comId = comId;
    return buildComPacket(comFields, ByteView(packet));
}

} // namespace tcg::opal
