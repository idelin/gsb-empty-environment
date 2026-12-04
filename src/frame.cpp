#include "ldacs/frame.hpp"

#include <cstring>

namespace ldacs {

const char* toString(FrameType type) {
    switch (type) {
        case FrameType::BCCH: return "BCCH";
        case FrameType::CCCH: return "CCCH";
        case FrameType::DCCH: return "DCCH";
        case FrameType::DCH: return "DCH";
    }
    return "UNKNOWN";
}

const char* toString(Direction direction) {
    return direction == Direction::Uplink ? "UL" : "DL";
}

ChannelClass channelClassOf(FrameType type) {
    return type == FrameType::DCH ? ChannelClass::Data : ChannelClass::Control;
}

bool frameTypeFromByte(uint8_t value, FrameType& type) {
    switch (value) {
        case static_cast<uint8_t>(FrameType::BCCH):
            type = FrameType::BCCH;
            return true;
        case static_cast<uint8_t>(FrameType::CCCH):
            type = FrameType::CCCH;
            return true;
        case static_cast<uint8_t>(FrameType::DCCH):
            type = FrameType::DCCH;
            return true;
        case static_cast<uint8_t>(FrameType::DCH):
            type = FrameType::DCH;
            return true;
        default:
            return false;
    }
}

size_t FrameCodec::tagSizeFor(const FrameHeader& header) {
    if (!header.authPresent) {
        return 0;
    }
    return header.type == FrameType::DCH ? GCM_TAG_SIZE : HMAC_TAG_SIZE;
}

AuthError FrameCodec::encodeHeader(const FrameHeader& header,
                                  uint8_t output[FRAME_HEADER_SIZE]) {
    if (header.version != PROTOCOL_VERSION) {
        return AuthError::InvalidArgument;
    }
    if (header.superframe > 0xFFFFFFu) {
        return AuthError::InvalidArgument;
    }
    if (header.keyEpoch > 1) {
        return AuthError::InvalidArgument;
    }
    if (header.payloadLength > MAX_PAYLOAD_SIZE) {
        return AuthError::InvalidArgument;
    }
    if (header.icaoAddress == 0 || header.icaoAddress > 0xFFFFFFu) {
        return AuthError::InvalidArgument;
    }

    FrameType validatedType;
    uint8_t typeByte = static_cast<uint8_t>(header.type);
    if (!frameTypeFromByte(typeByte, validatedType) || validatedType != header.type) {
        return AuthError::InvalidArgument;
    }

    output[0] = static_cast<uint8_t>((header.version << 4) | typeByte);

    uint8_t secctl = 0;
    if (header.authPresent) {
        secctl |= SECCTL_AUTH;
    }
    if (header.encrypted) {
        secctl |= SECCTL_ENC;
    }
    if (header.handover) {
        secctl |= SECCTL_HANDOVER;
    }
    if (header.direction == Direction::Uplink) {
        secctl |= SECCTL_DIR_UL;
    }
    output[1] = secctl;

    putBe24(output + 2, header.icaoAddress);
    putBe16(output + 5, header.gsId);
    output[7] = header.channelId;
    putBe24(output + 8, header.superframe);
    putBe16(output + 11, header.multiframe);
    output[13] = static_cast<uint8_t>(header.keyEpoch & HFLAGS_KEY_EPOCH);
    putBe16(output + 14, header.payloadLength);
    return AuthError::Ok;
}

Bytes FrameCodec::assemble(const uint8_t header[FRAME_HEADER_SIZE],
                          const Bytes& payload, const Bytes& tag) {
    Bytes frame;
    frame.reserve(FRAME_HEADER_SIZE + payload.size() + tag.size());
    frame.insert(frame.end(), header, header + FRAME_HEADER_SIZE);
    frame.insert(frame.end(), payload.begin(), payload.end());
    frame.insert(frame.end(), tag.begin(), tag.end());
    return frame;
}

FrameParseResult FrameCodec::parse(const Bytes& raw) {
    FrameParseResult result;
    ParsedFrame& parsed = result.frame;
    parsed.raw = raw;

    if (raw.size() < FRAME_HEADER_SIZE) {
        result.error = AuthError::MalformedFrame;
        return result;
    }

    const uint8_t* h = raw.data();
    FrameHeader& header = parsed.header;

    uint8_t versionNibble = static_cast<uint8_t>(h[0] >> 4);
    uint8_t typeNibble = static_cast<uint8_t>(h[0] & 0x0Fu);
    if (versionNibble != PROTOCOL_VERSION) {
        result.error = AuthError::MalformedFrame;
        return result;
    }
    if (!frameTypeFromByte(typeNibble, header.type)) {
        result.error = AuthError::MalformedFrame;
        return result;
    }

    uint8_t secctl = h[1];
    if ((secctl & SECCTL_RESERVED_MASK) != 0) {
        result.error = AuthError::MalformedFrame;
        return result;
    }
    if ((h[13] & static_cast<uint8_t>(~HFLAGS_KEY_EPOCH)) != 0) {
        result.error = AuthError::MalformedFrame;
        return result;
    }

    header.version = versionNibble;
    header.authPresent = (secctl & SECCTL_AUTH) != 0;
    header.encrypted = (secctl & SECCTL_ENC) != 0;
    header.handover = (secctl & SECCTL_HANDOVER) != 0;
    header.direction = (secctl & SECCTL_DIR_UL) != 0 ? Direction::Uplink
                                                     : Direction::Downlink;
    header.icaoAddress = getBe24(h + 2);
    header.gsId = getBe16(h + 5);
    header.channelId = h[7];
    header.superframe = getBe24(h + 8);
    header.multiframe = getBe16(h + 11);
    header.keyEpoch = static_cast<uint8_t>(h[13] & HFLAGS_KEY_EPOCH);
    header.payloadLength = getBe16(h + 14);

    size_t tagSize = tagSizeFor(header);
    size_t expectedSize = FRAME_HEADER_SIZE + header.payloadLength + tagSize;
    if (raw.size() != expectedSize) {
        result.error = AuthError::MalformedFrame;
        return result;
    }

    if (header.icaoAddress == 0) {
        result.error = AuthError::MalformedFrame;
        return result;
    }

    parsed.payload.assign(raw.begin() + FRAME_HEADER_SIZE,
                          raw.begin() + FRAME_HEADER_SIZE + header.payloadLength);
    if (tagSize > 0) {
        parsed.tag.assign(raw.begin() + FRAME_HEADER_SIZE + header.payloadLength,
                          raw.end());
    }
    return result;
}

uint64_t frameSequence(const FrameHeader& header) {
    return (static_cast<uint64_t>(header.superframe & 0xFFFFFFu) << 16) |
           static_cast<uint64_t>(header.multiframe);
}

} // namespace ldacs
