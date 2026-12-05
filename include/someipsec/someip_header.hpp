#ifndef SOMEIPSEC_SOMEIP_HEADER_HPP
#define SOMEIPSEC_SOMEIP_HEADER_HPP

#include <cstdint>
#include <vector>

#include "someipsec/types.hpp"

namespace someipsec {

// SOME/IP message type values from AUTOSAR FO R22-11 Table 7.11.
enum class SomeIpMessageType : std::uint8_t {
    Request = 0x00,
    RequestNoReturn = 0x01,
    Notification = 0x02,
    Response = 0x80,
    Error = 0x81,
    TpRequest = 0x20,
    TpRequestNoReturn = 0x21,
    TpNotification = 0x22,
    TpResponse = 0xA0,
    TpError = 0xA1
};

struct SomeIpHeader {
    std::uint16_t serviceId;
    std::uint16_t methodId;
    std::uint32_t length;       // Raw Length field (includes 8 trailing bytes).
    std::uint32_t clientId;
    std::uint16_t sessionId;
    std::uint8_t protocolVersion;
    std::uint8_t interfaceVersion;
    SomeIpMessageType messageType;
    std::uint8_t returnCode;

    bool isTp() const noexcept {
        const std::uint8_t raw = static_cast<std::uint8_t>(messageType);
        return (raw & 0x20U) != 0U;
    }

    bool isServiceDiscovery() const noexcept {
        return serviceId == 0xFFFFU && methodId == 0x8100U;
    }
};

// Parse exactly the fixed 16-byte SOME/IP header.
Result<SomeIpHeader> parseSomeIpHeader(const Byte* data, std::size_t size);

// Serialize a header into the 16-byte network-order representation.
std::vector<Byte> serializeSomeIpHeader(const SomeIpHeader& header);

}  // namespace someipsec

#endif
