#ifndef SRV6_TEST_HELPERS_HPP
#define SRV6_TEST_HELPERS_HPP

#include "srv6/srv6.hpp"

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace th {

inline srv6::Ipv6Address v6(const std::string& text) {
    srv6::Ipv6Address address;
    if (!srv6::Ipv6Address::parse(text, address)) {
        std::abort();
    }
    return address;
}

inline srv6::Ipv4Address v4(const std::string& text) {
    srv6::Ipv4Address address;
    if (!srv6::Ipv4Address::parse(text, address)) {
        std::abort();
    }
    return address;
}

inline srv6::Bytes ipv4Packet(const std::string& source, const std::string& destination,
                              std::uint8_t ttl, const srv6::Bytes& payload = {}) {
    srv6::Bytes packet(20u + payload.size(), 0u);
    packet[0] = 0x45u;
    srv6::writeBe16(packet.data() + 2u,
                    static_cast<std::uint16_t>(packet.size()));
    packet[8] = ttl;
    packet[9] = 17u;  // UDP
    v4(source).writeTo(packet.data() + 12u);
    v4(destination).writeTo(packet.data() + 16u);
    for (std::size_t i = 0; i < payload.size(); ++i) {
        packet[20u + i] = payload[i];
    }
    std::uint32_t sum = 0;
    for (std::size_t i = 0; i < 20u; i += 2u) {
        sum += srv6::readBe16(packet.data() + i);
    }
    while ((sum >> 16) != 0u) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    srv6::writeBe16(packet.data() + 10u,
                    static_cast<std::uint16_t>(~sum & 0xFFFFu));
    return packet;
}

inline srv6::Bytes ipv6Packet(const std::string& source, const std::string& destination,
                              std::uint8_t hop_limit, const srv6::Bytes& payload = {}) {
    return srv6::buildIpv6Packet(59u, hop_limit, v6(source), v6(destination), payload);
}

inline srv6::Bytes srh(const std::vector<srv6::Ipv6Address>& wire_order,
                       std::uint8_t next_header, std::uint8_t segments_left,
                       std::uint16_t tag = 0, const srv6::Bytes& tlvs = {}) {
    srv6::SrhSpec spec;
    spec.segments = wire_order;
    spec.next_header = next_header;
    spec.segments_left = segments_left;
    spec.tag = tag;
    spec.tlvs = tlvs;
    return srv6::buildSrh(spec);
}

inline srv6::Bytes outerWithSrh(const srv6::Bytes& srh_bytes, const srv6::Bytes& payload,
                                const std::string& source, const std::string& destination,
                                std::uint8_t hop_limit = 64) {
    srv6::Bytes body = srh_bytes;
    body.insert(body.end(), payload.begin(), payload.end());
    return srv6::buildIpv6Packet(43u, hop_limit, v6(source), v6(destination), body);
}

inline srv6::Bytes outerWithSrh(const srv6::Bytes& srh_bytes, const srv6::Bytes& payload,
                                const std::string& source,
                                const srv6::Ipv6Address& destination,
                                std::uint8_t hop_limit = 64) {
    return outerWithSrh(srh_bytes, payload, source, destination.toString(), hop_limit);
}

inline void setBit(srv6::Ipv6Address& address, unsigned bit_index, bool value) {
    const unsigned shift = 7u - (bit_index % 8u);
    const std::uint8_t mask = static_cast<std::uint8_t>(1u << shift);
    if (value) {
        address.data[bit_index / 8u] =
            static_cast<std::uint8_t>(address.data[bit_index / 8u] | mask);
    } else {
        address.data[bit_index / 8u] = static_cast<std::uint8_t>(
            address.data[bit_index / 8u] & static_cast<std::uint8_t>(~mask));
    }
}

inline bool getBit(const srv6::Ipv6Address& address, unsigned bit_index) {
    const unsigned shift = 7u - (bit_index % 8u);
    return ((address.data[bit_index / 8u] >> shift) & 1u) != 0u;
}

inline srv6::Ipv6Address makeCarrier(const srv6::Ipv6Address& locator,
                                     unsigned locator_bits,
                                     const std::vector<std::uint16_t>& micros) {
    srv6::Ipv6Address address = locator;
    for (unsigned i = locator_bits; i < 128u; ++i) {
        setBit(address, i, false);
    }
    std::size_t micro_index = 0;
    for (unsigned base = locator_bits; base + 16u <= 128u && micro_index < micros.size();
         base += 16u, ++micro_index) {
        const std::uint16_t value = micros[micro_index];
        for (unsigned bit = 0; bit < 16u; ++bit) {
            const bool set = ((value >> (15u - bit)) & 1u) != 0u;
            setBit(address, base + bit, set);
        }
    }
    return address;
}

inline std::vector<std::uint16_t> microsOf(const srv6::Ipv6Address& address,
                                           unsigned locator_bits) {
    std::vector<std::uint16_t> result;
    for (unsigned base = locator_bits; base + 16u <= 128u; base += 16u) {
        std::uint16_t value = 0;
        for (unsigned bit = 0; bit < 16u; ++bit) {
            value = static_cast<std::uint16_t>(
                (value << 1) | (getBit(address, base + bit) ? 1u : 0u));
        }
        result.push_back(value);
    }
    return result;
}

}  // namespace th

#endif  // SRV6_TEST_HELPERS_HPP
