#include "mioty/frame.hpp"

#include "mioty/cmac.hpp"
#include "mioty/ctr.hpp"

#include <cstring>

namespace mioty {

const char* frameTypeName(FrameType type) {
    switch (type) {
        case FrameType::AttachRequest: return "ATTACH_REQUEST";
        case FrameType::AttachAccept: return "ATTACH_ACCEPT";
        case FrameType::AttachReject: return "ATTACH_REJECT";
        case FrameType::UplinkData: return "UPLINK_DATA";
        case FrameType::DownlinkData: return "DOWNLINK_DATA";
        case FrameType::Detach: return "DETACH";
    }
    return "UNKNOWN";
}

bool knownFrameType(std::uint8_t raw) {
    switch (static_cast<FrameType>(raw)) {
        case FrameType::AttachRequest:
        case FrameType::AttachAccept:
        case FrameType::AttachReject:
        case FrameType::UplinkData:
        case FrameType::DownlinkData:
        case FrameType::Detach:
            return true;
    }
    return false;
}

Direction directionOfFrameType(FrameType type) {
    switch (type) {
        case FrameType::AttachAccept:
        case FrameType::AttachReject:
        case FrameType::DownlinkData:
            return Direction::Downlink;
        case FrameType::AttachRequest:
        case FrameType::UplinkData:
        case FrameType::Detach:
            return Direction::Uplink;
    }
    return Direction::Uplink;
}

bool isDataFrameType(FrameType type) {
    return type == FrameType::UplinkData || type == FrameType::DownlinkData;
}

Bytes serializeHeader(const FrameHeader& header) {
    Bytes wire(FRAME_HEADER_SIZE, 0);
    wire[0] = header.version;
    wire[1] = static_cast<std::uint8_t>(header.type);
    wire[2] = header.flags;
    storeBe16(wire.data() + 3, header.shortAddress);
    for (std::size_t i = 0; i < EUI64_SIZE; ++i) wire[5 + i] = header.eui[i];
    storeBe32(wire.data() + 13, header.counter);
    storeBe16(wire.data() + 17, header.payloadLength);
    return wire;
}

Error parseFrameHeader(const Bytes& wire, FrameHeader& out) {
    if (wire.size() < FRAME_HEADER_SIZE) return Error::FrameTooShort;
    out.version = wire[0];
    out.type = static_cast<FrameType>(wire[1]);
    out.flags = wire[2];
    out.shortAddress = loadBe16(wire.data() + 3);
    for (std::size_t i = 0; i < EUI64_SIZE; ++i) out.eui[i] = wire[5 + i];
    out.counter = loadBe32(wire.data() + 13);
    out.payloadLength = loadBe16(wire.data() + 17);
    return Error::Ok;
}

FrameHeader makeHeader(FrameType type, Direction direction, const Eui64& eui,
                       std::uint16_t shortAddress, std::uint32_t counter) {
    FrameHeader header;
    header.version = PROTOCOL_VERSION;
    header.type = type;
    header.eui = eui;
    header.shortAddress = shortAddress;
    header.counter = counter;
    header.setDirection(direction);
    return header;
}

Error validateHeaderRules(const FrameHeader& header) {
    if (header.version != PROTOCOL_VERSION) return Error::BadVersion;
    if (!knownFrameType(static_cast<std::uint8_t>(header.type))) {
        return Error::UnknownFrameType;
    }
    if (!header.reservedBitsZero()) return Error::ReservedBitsSet;
    if (header.direction() != directionOfFrameType(header.type)) {
        return Error::DirectionReflection;
    }
    return Error::Ok;
}

Result<Bytes> sealFrame(const Bytes& key, FrameHeader header, const Bytes& plaintext) {
    if (key.size() != AES_KEY_SIZE) return Result<Bytes>(Error::BadKeyLength);
    if (plaintext.size() > MAX_FRAME_PAYLOAD) return Result<Bytes>(Error::PayloadTooLarge);
    if (plaintext.size() > 0xFFFFu) return Result<Bytes>(Error::PayloadTooLarge);

    header.payloadLength = static_cast<std::uint16_t>(plaintext.size());

    Bytes ciphertext;
    Error cryptoError = aes128CtrCrypt(key, header.eui, header.counter,
                                        header.direction(), plaintext, ciphertext);
    if (cryptoError != Error::Ok) return Result<Bytes>(cryptoError);

    Bytes wire = serializeHeader(header);
    wire.insert(wire.end(), ciphertext.begin(), ciphertext.end());

    const Tag32 tag = aes128CmacTag32(key, wire);
    wire.insert(wire.end(), tag.begin(), tag.end());
    return wire;
}

Result<Bytes> sealFrame(const Bytes& key, FrameType type, Direction direction,
                        const Eui64& eui, std::uint16_t shortAddress,
                        std::uint32_t counter, const Bytes& plaintext) {
    return sealFrame(key, makeHeader(type, direction, eui, shortAddress, counter),
                     plaintext);
}

Result<DecodedFrame> openFrame(const Bytes& key, const Bytes& wire) {
    if (key.size() != AES_KEY_SIZE) return Result<DecodedFrame>(Error::BadKeyLength);
    if (wire.size() < FRAME_HEADER_SIZE + FRAME_TAG_SIZE) {
        return Result<DecodedFrame>(Error::FrameTooShort);
    }

    FrameHeader header;
    Error parseError = parseFrameHeader(wire, header);
    if (parseError != Error::Ok) return Result<DecodedFrame>(parseError);

    const std::size_t payloadLength = header.payloadLength;
    if (payloadLength > MAX_FRAME_PAYLOAD) return Result<DecodedFrame>(Error::PayloadTooLarge);
    const std::size_t expectedSize = FRAME_HEADER_SIZE + payloadLength + FRAME_TAG_SIZE;
    if (wire.size() != expectedSize) return Result<DecodedFrame>(Error::FrameLengthMismatch);

    // CMAC covers the canonical header plus ciphertext (everything before tag).
    const std::size_t authenticatedLength = FRAME_HEADER_SIZE + payloadLength;
    const Tag32 expectedTag = aes128CmacTag32(key, Bytes(wire.begin(), wire.begin() +
                                                             static_cast<std::ptrdiff_t>(
                                                                 authenticatedLength)));
    Tag32 receivedTag{};
    for (std::size_t i = 0; i < FRAME_TAG_SIZE; ++i) {
        receivedTag[i] = wire[authenticatedLength + i];
    }
    if (!tag32Equal(expectedTag, receivedTag)) {
        return Result<DecodedFrame>(Error::CmacInvalid);
    }

    // Semantic header rules are enforced only after the tag proves the header
    // was produced by a holder of the key.
    Error ruleError = validateHeaderRules(header);
    if (ruleError != Error::Ok) return Result<DecodedFrame>(ruleError);

    Bytes ciphertext(wire.begin() + static_cast<std::ptrdiff_t>(FRAME_HEADER_SIZE),
                     wire.begin() + static_cast<std::ptrdiff_t>(
                                        FRAME_HEADER_SIZE + payloadLength));
    Bytes plaintext;
    Error cryptoError = aes128CtrCrypt(key, header.eui, header.counter,
                                        header.direction(), ciphertext, plaintext);
    if (cryptoError != Error::Ok) return Result<DecodedFrame>(cryptoError);

    DecodedFrame decoded;
    decoded.header = header;
    decoded.plaintext = std::move(plaintext);
    decoded.tag = receivedTag;
    return decoded;
}

} // namespace mioty
