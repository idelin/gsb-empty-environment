// eigrpsec/kvalues.hpp - EIGRP Parameters TLV (Type 0x0001): K1-K6 and
// Hold Time, plus the Cisco Goodbye marker (all K octets set to 0xFF).
#pragma once

#include "eigrpsec/packet.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace eigrpsec {

struct KValues {
    // K1..K6 in wire order. The sixth octet is the historical reserved/K6
    // byte in the RFC 7868 Parameters TLV. Defaults match classic EIGRP:
    // K1=1, K2=0, K3=1, K4=0, K5=0, K6=0.
    std::array<uint8_t, 6> k{1, 0, 1, 0, 0, 0};
    uint16_t holdTimeSeconds = 15;

    bool operator==(const KValues& other) const {
        return k == other.k && holdTimeSeconds == other.holdTimeSeconds;
    }
    bool operator!=(const KValues& other) const { return !(*this == other); }

    // Cisco graceful-shutdown Goodbye is a Hello whose K-values are all 255
    // (an impossible operational configuration).
    bool isGoodbyeMarker() const;

    // Returns indices (0-based) of K values that differ from `other`.
    std::vector<int> differingKIndices(const KValues& other) const;

    std::string describe() const;
};

// Extracts K-values/Hold Time from the first Parameters TLV. Returns false
// when the packet carries no Parameters TLV; sets error on malformed data.
bool extractParameters(const ParsedPacket& packet, KValues& output, std::string& error);
bool hasParametersTlv(const ParsedPacket& packet);

// Encodes a canonical 22-octet Parameters TLV (18-octet value: six K bytes,
// Hold Time u16 and ten reserved zero octets).
std::vector<uint8_t> encodeParametersValue(const KValues& values);
std::vector<uint8_t> encodeParametersTlv(const KValues& values);

} // namespace eigrpsec
