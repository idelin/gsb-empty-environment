#include "knx_firewall/cemi.hpp"

namespace knxfw {

bool CemiFrame::isLDataFamily() const {
    return messageCode == kCemiMessageCodeLDataInd ||
           messageCode == kCemiMessageCodeLDataReq ||
           messageCode == kCemiMessageCodeLDataCon;
}

CemiParseResult parseCemiFrame(ByteView payload) {
    CemiParseResult result;
    CemiFrame& frame = result.frame;

    // Minimum fixed prefix: Message Code + Additional Info Length.
    if (payload.size() < 2) {
        result.error = ErrorCode::CemiTruncated;
        return result;
    }

    frame.messageCode = payload[0];
    const Byte additionalInfoLength = payload[1];

    std::size_t position = 2;

    // The declared Additional Information chain must fit inside the payload.
    if (static_cast<std::size_t>(additionalInfoLength) >
        payload.size() - position) {
        result.error = ErrorCode::CemiAdditionalInfoTruncated;
        return result;
    }

    const std::size_t chainEnd = position + additionalInfoLength;

    // Parse the variable-length TLV chain strictly within [position, chainEnd).
    while (position < chainEnd) {
        if (chainEnd - position < 2) {
            result.error = ErrorCode::CemiAdditionalInfoTruncated;
            return result;
        }

        CemiAdditionalInfo item;
        item.type = payload[position];
        const Byte tlvLength = payload[position + 1];
        position += 2;

        if (static_cast<std::size_t>(tlvLength) > chainEnd - position) {
            result.error = ErrorCode::CemiAdditionalInfoTruncated;
            return result;
        }

        item.data.assign(payload.data() + position,
                         payload.data() + position + tlvLength);
        position += tlvLength;
        frame.additionalInfo.push_back(std::move(item));
    }

    // Fixed L_Data tail: Control1, Control2, Source(2), Destination(2),
    // NPDU Length = 7 octets.
    constexpr std::size_t kFixedTailSize = 1 + 1 + 2 + 2 + 1;
    if (payload.size() - position < kFixedTailSize) {
        result.error = ErrorCode::CemiTruncated;
        return result;
    }

    frame.controlField1 = payload[position++];
    frame.controlField2 = payload[position++];
    frame.sourceAddress = beLoadU16(payload.data() + position);
    position += 2;
    frame.destinationAddress = beLoadU16(payload.data() + position);
    position += 2;
    frame.npduLength = payload[position++];

    const std::size_t npduStart = position;
    if (static_cast<std::size_t>(frame.npduLength) >
        payload.size() - npduStart) {
        result.error = ErrorCode::CemiTruncated;
        return result;
    }
    frame.npdu = payload.subview(npduStart, frame.npduLength);

    // Reserved control bits must be zero (tampering with them is rejected).
    if (!frame.control1ReservedBitsClear()) {
        result.error = ErrorCode::ReservedFieldViolation;
        return result;
    }

    result.error = ErrorCode::Ok;
    return result;
}

std::uint16_t encodePhysicalAddress(Byte area, Byte line, Byte device) {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(area & 0x0F) << 12) |
        (static_cast<std::uint16_t>(line & 0x0F) << 8) |
        static_cast<std::uint16_t>(device));
}

void decodePhysicalAddress(std::uint16_t address, Byte& area, Byte& line,
                          Byte& device) {
    area = static_cast<Byte>((address >> 12) & 0x0F);
    line = static_cast<Byte>((address >> 8) & 0x0F);
    device = static_cast<Byte>(address & 0xFF);
}

std::uint16_t encodeGroupAddress3Level(Byte mainGroup, Byte middleGroup,
                                        Byte subGroup) {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(mainGroup & 0x1F) << 11) |
        (static_cast<std::uint16_t>(middleGroup & 0x07) << 8) |
        static_cast<std::uint16_t>(subGroup));
}

void decodeGroupAddress3Level(std::uint16_t address, Byte& mainGroup,
                              Byte& middleGroup, Byte& subGroup) {
    mainGroup = static_cast<Byte>((address >> 11) & 0x1F);
    middleGroup = static_cast<Byte>((address >> 8) & 0x07);
    subGroup = static_cast<Byte>(address & 0xFF);
}

}  // namespace knxfw
