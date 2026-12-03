// SPDX-License-Identifier: MIT

#include "doe/discovery.hpp"

namespace doe {

Result<DoeDataObject> makeDiscoveryRequest(std::uint8_t index) {
    DoeDataObject request;
    request.header.protocol =
        ProtocolId{spec::kPciSigVendorId, spec::kTypeDiscovery};
    request.header.length_dwords = spec::kHeaderDwords + 1U;
    request.payload.resize(4U, 0);
    request.payload[0] = static_cast<std::uint8_t>(
        index & spec::kDiscReqIndexMask);
    return request;
}

Result<DiscoveryEntry> parseDiscoveryResponse(const DoeDataObject& response) {
    if (response.protocol() !=
        ProtocolId{spec::kPciSigVendorId, spec::kTypeDiscovery}) {
        return Result<DiscoveryEntry>(
            ErrorCode::ProtocolNotAllowed,
            "Discovery response uses unexpected protocol " +
                response.protocol().str());
    }
    if (response.payload.size() < 4U) {
        return Result<DiscoveryEntry>(
            ErrorCode::TruncatedObject,
            "Discovery response missing protocol entry DW");
    }

    const std::uint32_t entry_dw =
        static_cast<std::uint32_t>(response.payload[0]) |
        (static_cast<std::uint32_t>(response.payload[1]) << 8) |
        (static_cast<std::uint32_t>(response.payload[2]) << 16) |
        (static_cast<std::uint32_t>(response.payload[3]) << 24);

    DiscoveryEntry entry;
    entry.protocol.vendor_id =
        static_cast<std::uint16_t>(entry_dw & spec::kDiscRspVendorMask);
    entry.protocol.type = static_cast<std::uint8_t>(
        (entry_dw & spec::kDiscRspProtocolMask) >>
        spec::kDiscRspProtocolShift);
    entry.next_index = static_cast<std::uint8_t>(
        (entry_dw & spec::kDiscRspNextIndexMask) >>
        spec::kDiscRspNextIndexShift);
    return entry;
}

DoeDataObject makeDiscoveryResponse(const std::vector<ProtocolId>& protocols,
                                    std::uint8_t requested_index) {
    DoeDataObject response;
    response.header.protocol =
        ProtocolId{spec::kPciSigVendorId, spec::kTypeDiscovery};
    response.header.length_dwords = spec::kHeaderDwords + 1U;
    response.payload.assign(4U, 0);

    std::uint32_t entry_dw = 0;
    const std::size_t index = static_cast<std::size_t>(requested_index);
    if (index < protocols.size()) {
        const ProtocolId& protocol = protocols[index];
        entry_dw = static_cast<std::uint32_t>(protocol.vendor_id) &
                   spec::kDiscRspVendorMask;
        entry_dw |= (static_cast<std::uint32_t>(protocol.type) <<
                     spec::kDiscRspProtocolShift) &
                    spec::kDiscRspProtocolMask;
        const std::uint8_t next =
            (index + 1U < protocols.size())
                ? static_cast<std::uint8_t>(index + 1U)
                : spec::kDiscEndIndex;
        entry_dw |= (static_cast<std::uint32_t>(next) <<
                     spec::kDiscRspNextIndexShift) &
                    spec::kDiscRspNextIndexMask;
    } else {
        entry_dw = static_cast<std::uint32_t>(spec::kDiscEndIndex) <<
                   spec::kDiscRspNextIndexShift;
    }

    response.payload[0] = static_cast<std::uint8_t>(entry_dw & 0xFFU);
    response.payload[1] =
        static_cast<std::uint8_t>((entry_dw >> 8) & 0xFFU);
    response.payload[2] =
        static_cast<std::uint8_t>((entry_dw >> 16) & 0xFFU);
    response.payload[3] =
        static_cast<std::uint8_t>((entry_dw >> 24) & 0xFFU);
    return response;
}

} // namespace doe
