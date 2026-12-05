// tests/test_helpers.hpp - Shared builders for the EIGRP security tests.
#pragma once

#include "eigrpsec/eigrpsec.hpp"

#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace eigrpsec_test {

using namespace eigrpsec;

inline EigrpHeader makeHeader(uint8_t opcode, uint32_t flags = 0, uint32_t sequence = 0,
                              uint32_t ack = 0, uint16_t asn = 100, uint16_t vrid = 0) {
    EigrpHeader header;
    header.version = kEigrpVersion;
    header.opcode = opcode;
    header.flags = flags;
    header.sequence = sequence;
    header.ack = ack;
    header.virtualRouterId = vrid;
    header.autonomousSystem = asn;
    return header;
}

inline Tlv makeParametersTlv(const KValues& values) {
    std::vector<uint8_t> value(18, 0);
    for (int index = 0; index < 6; ++index) {
        value[static_cast<std::size_t>(index)] = values.k[static_cast<std::size_t>(index)];
    }
    writeBe16(value.data() + 6, values.holdTimeSeconds);
    return Tlv{kTlvParameters, value};
}

inline Tlv makeParametersTlv(uint8_t k1 = 1, uint8_t k2 = 0, uint8_t k3 = 1, uint8_t k4 = 0,
                             uint8_t k5 = 0, uint8_t k6 = 0, uint16_t holdSeconds = 15) {
    KValues values;
    values.k = {k1, k2, k3, k4, k5, k6};
    values.holdTimeSeconds = holdSeconds;
    return makeParametersTlv(values);
}

inline Tlv makeRouteTlv(uint16_t type = kTlvIpv4InternalRoutes,
                        std::vector<uint8_t> payload = {0x0a, 0x00, 0x00, 0x00, 24}) {
    return Tlv{type, std::move(payload)};
}

// Builds a raw TLV with an explicit Length field (for malformed-frame tests).
inline std::vector<uint8_t> rawTlv(uint16_t type, uint16_t length,
                                    const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> bytes;
    bytes.reserve(4 + payload.size());
    bytes.push_back(static_cast<uint8_t>(type >> 8));
    bytes.push_back(static_cast<uint8_t>(type & 0xff));
    bytes.push_back(static_cast<uint8_t>(length >> 8));
    bytes.push_back(static_cast<uint8_t>(length & 0xff));
    bytes.insert(bytes.end(), payload.begin(), payload.end());
    return bytes;
}

inline std::vector<uint8_t> concatBytes(std::vector<std::vector<uint8_t>> parts) {
    std::vector<uint8_t> result;
    for (auto& part : parts) {
        result.insert(result.end(), part.begin(), part.end());
    }
    return result;
}

inline Key makeKey(uint32_t id, const std::string& secret,
                   int64_t acceptFromMs = 0,
                   int64_t acceptUntilMs = std::numeric_limits<int64_t>::max()) {
    Key key;
    key.id = id;
    key.secret.assign(secret.data(), secret.data() + secret.size());
    key.acceptFromMs = acceptFromMs;
    key.acceptUntilMs = acceptUntilMs;
    key.sendFromMs = acceptFromMs;
    key.sendUntilMs = acceptUntilMs;
    return key;
}

inline const IpAddress& srcA() {
    static const IpAddress address = IpAddress::ipv4({10, 0, 0, 2});
    return address;
}

inline const IpAddress& srcB() {
    static const IpAddress address = IpAddress::ipv4({10, 0, 0, 9});
    return address;
}

inline const IpAddress& srcV6() {
    static const IpAddress address =
        IpAddress::ipv6({0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x01});
    return address;
}

// Signs a packet with the library signer using the standard test key.
inline std::vector<uint8_t> signHello(const EigrpHeader& header,
                                      const std::vector<Tlv>& tlvs,
                                      const IpAddress& source,
                                      const Key& key,
                                      uint32_t keySequence = 1) {
    return signEigrpPacket(header, tlvs, source, key, keySequence);
}

} // namespace eigrpsec_test
