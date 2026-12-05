#include "someipsec/someip_header.hpp"

#include "someipsec/codec.hpp"

namespace someipsec {
namespace {

bool isValidMessageType(std::uint8_t raw) noexcept {
    switch (raw) {
        case static_cast<std::uint8_t>(SomeIpMessageType::Request):
        case static_cast<std::uint8_t>(SomeIpMessageType::RequestNoReturn):
        case static_cast<std::uint8_t>(SomeIpMessageType::Notification):
        case static_cast<std::uint8_t>(SomeIpMessageType::Response):
        case static_cast<std::uint8_t>(SomeIpMessageType::Error):
        case static_cast<std::uint8_t>(SomeIpMessageType::TpRequest):
        case static_cast<std::uint8_t>(SomeIpMessageType::TpRequestNoReturn):
        case static_cast<std::uint8_t>(SomeIpMessageType::TpNotification):
        case static_cast<std::uint8_t>(SomeIpMessageType::TpResponse):
        case static_cast<std::uint8_t>(SomeIpMessageType::TpError):
            return true;
        default:
            return false;
    }
}

bool returnCodeAllowed(SomeIpMessageType type,
                       std::uint8_t returnCode) noexcept {
    // Request and notification messages must carry E_OK (0x00).
    // Response/Error messages may carry any standardized return code.
    switch (type) {
        case SomeIpMessageType::Request:
        case SomeIpMessageType::RequestNoReturn:
        case SomeIpMessageType::Notification:
        case SomeIpMessageType::TpRequest:
        case SomeIpMessageType::TpRequestNoReturn:
        case SomeIpMessageType::TpNotification:
            return returnCode == 0x00U;
        default:
            return returnCode <= 0x0FU;
    }
}

}  // namespace

Result<SomeIpHeader> parseSomeIpHeader(const Byte* data, std::size_t size) {
    if (data == nullptr || size < 16U) {
        return SecError::Truncated;
    }

    SomeIpHeader header{};
    header.serviceId = readU16(data);
    header.methodId = readU16(data + 2U);
    header.length = readU32(data + 4U);
    header.clientId = readU16(data + 8U);
    header.sessionId = readU16(data + 10U);
    header.protocolVersion = data[12U];
    header.interfaceVersion = data[13U];
    const std::uint8_t messageTypeRaw = data[14U];
    header.returnCode = data[15U];

    if (header.protocolVersion != 0x01U) {
        return SecError::BadProtocolVersion;
    }
    if (!isValidMessageType(messageTypeRaw)) {
        return SecError::BadMessageType;
    }
    header.messageType = static_cast<SomeIpMessageType>(messageTypeRaw);

    if (!returnCodeAllowed(header.messageType, header.returnCode)) {
        return SecError::BadReturnCode;
    }

    // Length covers Request ID, Protocol fields, TP header and payload.
    // The smallest legal value is therefore 8 (no payload at all).
    if (header.length < 8U) {
        return SecError::BadLength;
    }
    const std::uint64_t totalSize =
        static_cast<std::uint64_t>(header.length) + 8U;
    if (totalSize != size) {
        return SecError::BadLength;
    }

    if (header.isTp() && header.length < 12U) {
        // TP message must still have room for its 4-byte TP header.
        return SecError::BadLength;
    }

    return header;
}

std::vector<Byte> serializeSomeIpHeader(const SomeIpHeader& header) {
    std::vector<Byte> out(16U, 0U);
    writeU16(out.data(), header.serviceId);
    writeU16(out.data() + 2U, header.methodId);
    writeU32(out.data() + 4U, header.length);
    writeU16(out.data() + 8U, static_cast<std::uint16_t>(header.clientId));
    writeU16(out.data() + 10U, header.sessionId);
    out[12U] = header.protocolVersion;
    out[13U] = header.interfaceVersion;
    out[14U] = static_cast<Byte>(header.messageType);
    out[15U] = header.returnCode;
    return out;
}

}  // namespace someipsec
