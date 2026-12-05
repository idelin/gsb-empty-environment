#ifndef SOMEIPSEC_TEST_BUILDERS_HPP
#define SOMEIPSEC_TEST_BUILDERS_HPP

#include <cassert>
#include <cstdint>
#include <vector>

#include "someipsec/codec.hpp"
#include "someipsec/hmac_sha256.hpp"
#include "someipsec/sd_message.hpp"
#include "someipsec/security_gateway.hpp"
#include "someipsec/someip_header.hpp"

namespace someipsec_test {

using someipsec::Byte;
using someipsec::HmacKey;
using someipsec::Sha256Digest;
using someipsec::SomeIpHeader;
using someipsec::SomeIpMessageType;

inline std::vector<Byte> buildSomeIp(const SomeIpHeader& header,
                                     const std::vector<Byte>& payload) {
    SomeIpHeader copy = header;
    copy.length = static_cast<std::uint32_t>(payload.size() + 8U);
    std::vector<Byte> out = someipsec::serializeSomeIpHeader(copy);
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

inline SomeIpHeader makeHeader(
    std::uint16_t serviceId, std::uint16_t methodId,
    std::uint32_t clientId, std::uint16_t sessionId,
    SomeIpMessageType type = SomeIpMessageType::Request,
    std::uint8_t returnCode = 0U,
    std::uint8_t interfaceVersion = 1U) {
    return SomeIpHeader{serviceId, methodId, 0U, clientId, sessionId, 1U,
                        interfaceVersion, type, returnCode};
}

inline std::vector<Byte> makeSdEntry(
    std::uint8_t type, std::uint16_t serviceId, std::uint16_t instanceId,
    std::uint32_t ttl, std::uint32_t minorVersion = 0xFFFFFFFFU,
    std::uint8_t majorVersion = 0xFFU, std::uint8_t index1 = 0U,
    std::uint8_t num1 = 0U, std::uint8_t index2 = 0U,
    std::uint8_t num2 = 0U) {
    std::vector<Byte> entry(16U, 0U);
    entry[0] = type;
    entry[1] = index1;
    entry[2] = num1;
    entry[3] = index2;
    entry[4] = num2;
    someipsec::writeU16(entry.data() + 5U, serviceId);
    someipsec::writeU16(entry.data() + 7U, instanceId);
    entry[8] = majorVersion;
    entry[9] = static_cast<Byte>(ttl >> 16);
    entry[10] = static_cast<Byte>(ttl >> 8);
    entry[11] = static_cast<Byte>(ttl);
    someipsec::writeU32(entry.data() + 12U, minorVersion);
    return entry;
}

// Build one option from its Type byte and payload. The wire Length field
// covers the Type byte plus payload, excluding its own two bytes.
inline std::vector<Byte> makeOption(Byte type,
                                    const std::vector<Byte>& payload) {
    std::vector<Byte> option;
    const std::uint16_t length =
        static_cast<std::uint16_t>(payload.size() + 1U);
    someipsec::appendU16(option, length);
    option.push_back(type);
    option.insert(option.end(), payload.begin(), payload.end());
    return option;
}

struct SdBuildResult {
    std::vector<Byte> payload;  // SD payload without SOME/IP header.
};

inline std::vector<Byte> buildSdPayload(
    bool reboot, bool unicast, const std::vector<Byte>& entries,
    const std::vector<Byte>& options, std::uint32_t freshnessCounter) {
    std::vector<Byte> payload;
    Byte flags = 0U;
    if (reboot) {
        flags = static_cast<Byte>(flags | someipsec::kSdFlagReboot);
    }
    if (unicast) {
        flags = static_cast<Byte>(flags | someipsec::kSdFlagUnicast);
    }
    payload.push_back(flags);
    payload.push_back(0U);
    payload.push_back(0U);
    payload.push_back(0U);
    someipsec::appendU32(
        payload, static_cast<std::uint32_t>(entries.size()));
    someipsec::appendU32(
        payload, static_cast<std::uint32_t>(options.size()));
    payload.insert(payload.end(), entries.begin(), entries.end());
    payload.insert(payload.end(), options.begin(), options.end());
    someipsec::appendU32(payload, freshnessCounter);
    payload.resize(payload.size() + 32U, 0U);  // Tag placeholder.
    return payload;
}

// Build a complete, authenticated SD datagram.
inline std::vector<Byte> buildSdDatagram(
    const HmacKey& key, std::uint32_t clientId, std::uint16_t sessionId,
    bool reboot, std::uint32_t freshnessCounter,
    const std::vector<Byte>& entries,
    const std::vector<Byte>& options = {}, bool unicast = true) {
    std::vector<Byte> payload = buildSdPayload(
        reboot, unicast, entries, options, freshnessCounter);

    SomeIpHeader header = makeHeader(
        someipsec::kSdServiceId, someipsec::kSdMethodId, clientId,
        sessionId, SomeIpMessageType::Notification);
    std::vector<Byte> datagram = buildSomeIp(header, payload);

    const Sha256Digest tag = someipsec::computeSdTag(
        key, datagram.data(), datagram.size() - 32U);
    for (std::size_t i = 0; i < tag.size(); ++i) {
        datagram[datagram.size() - 32U + i] = tag[i];
    }
    return datagram;
}

// Split a complete datagram's payload into SOME/IP-TP fragments.
inline std::vector<std::vector<Byte>> splitIntoTp(
    const std::vector<Byte>& completeDatagram,
    std::uint32_t fragmentPayloadSize) {
    assert(fragmentPayloadSize % 16U == 0U);
    assert(completeDatagram.size() >= 16U);

    const std::vector<Byte> fullPayload(
        completeDatagram.begin() + 16U, completeDatagram.end());
    SomeIpHeader header =
        someipsec::parseSomeIpHeader(completeDatagram.data(),
                                     completeDatagram.size())
            .value();

    std::vector<std::vector<Byte>> fragments;
    std::uint32_t offset = 0U;
    while (offset < fullPayload.size()) {
        const std::uint32_t remaining = static_cast<std::uint32_t>(
            fullPayload.size() - offset);
        const std::uint32_t chunk =
            remaining < fragmentPayloadSize ? remaining
                                            : fragmentPayloadSize;
        const bool more = (offset + chunk) < fullPayload.size();

        SomeIpHeader fragmentHeader = header;
        fragmentHeader.messageType = static_cast<SomeIpMessageType>(
            static_cast<std::uint8_t>(header.messageType) | 0x20U);
        fragmentHeader.length = chunk + 12U;  // Includes 4-byte TP header.

        std::vector<Byte> fragment =
            someipsec::serializeSomeIpHeader(fragmentHeader);
        const std::uint32_t tpWord =
            (offset & 0xFFFFFFF0U) | (more ? 0x1U : 0x0U);
        someipsec::appendU32(fragment, tpWord);
        fragment.insert(fragment.end(), fullPayload.begin() + offset,
                        fullPayload.begin() + offset + chunk);
        fragments.push_back(std::move(fragment));
        offset += chunk;
    }
    return fragments;
}

}  // namespace someipsec_test

#endif
