#ifndef QUIC_GATEWAY_TEST_SUPPORT_HPP
#define QUIC_GATEWAY_TEST_SUPPORT_HPP

#include "quic_gateway/common.hpp"
#include "quic_gateway/quic.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace test_support {

using quic_gateway::Byte;
using quic_gateway::ByteView;
using quic_gateway::ConnectionId;

inline int failures = 0;

inline void check(bool condition, const char* expression,
                  const char* file, int line) {
    if (!condition) {
        ++failures;
        std::cerr << "[FAIL] " << file << ':' << line << "  " << expression
                  << '\n';
    }
}

inline ByteView string_view_bytes(const std::string& text) {
    return ByteView(reinterpret_cast<const Byte*>(text.data()), text.size());
}

inline ConnectionId make_cid(std::initializer_list<Byte> values) {
    const std::vector<Byte> bytes(values);
    return *ConnectionId::from_bytes(
        ByteView(bytes.data(), bytes.size()));
}

inline void append_u32(std::vector<Byte>& output, std::uint32_t value) {
    output.push_back(static_cast<Byte>((value >> 24U) & 0xffU));
    output.push_back(static_cast<Byte>((value >> 16U) & 0xffU));
    output.push_back(static_cast<Byte>((value >> 8U) & 0xffU));
    output.push_back(static_cast<Byte>(value & 0xffU));
}

inline void append_cid(std::vector<Byte>& output,
                       const ConnectionId& cid) {
    output.push_back(static_cast<Byte>(cid.size()));
    for (std::size_t i = 0; i < cid.size(); ++i) {
        output.push_back(cid.data()[i]);
    }
}

inline std::vector<Byte> encode_varint(std::uint64_t value) {
    const Byte length = quic_gateway::varint_encoded_length(value);
    std::vector<Byte> output;
    switch (length) {
        case 1:
            output.push_back(static_cast<Byte>(value));
            break;
        case 2:
            output.push_back(static_cast<Byte>(0x40U |
                                               ((value >> 8U) & 0x3fU)));
            output.push_back(static_cast<Byte>(value & 0xffU));
            break;
        case 4:
            output.push_back(static_cast<Byte>(0x80U |
                                               ((value >> 24U) & 0x3fU)));
            output.push_back(static_cast<Byte>((value >> 16U) & 0xffU));
            output.push_back(static_cast<Byte>((value >> 8U) & 0xffU));
            output.push_back(static_cast<Byte>(value & 0xffU));
            break;
        default:
            output.push_back(static_cast<Byte>(0xc0U |
                                               ((value >> 56U) & 0x3fU)));
            for (std::size_t i = 1; i < 8U; ++i) {
                const std::uint32_t shift =
                    static_cast<std::uint32_t>(56U - i * 8U);
                output.push_back(
                    static_cast<Byte>((value >> shift) & 0xffU));
            }
            break;
    }
    return output;
}

inline Byte packet_type_bits(quic_gateway::QuicVersion version,
                             quic_gateway::PacketType type) {
    const bool v2 =
        version == quic_gateway::QuicVersion::Version2;
    if (!v2) {
        switch (type) {
            case quic_gateway::PacketType::Initial:
                return 0;
            case quic_gateway::PacketType::ZeroRtt:
                return 1;
            case quic_gateway::PacketType::Handshake:
                return 2;
            case quic_gateway::PacketType::Retry:
                return 3;
            default:
                return 0;
        }
    }
    switch (type) {
        case quic_gateway::PacketType::Retry:
            return 0;
        case quic_gateway::PacketType::Initial:
            return 1;
        case quic_gateway::PacketType::ZeroRtt:
            return 2;
        case quic_gateway::PacketType::Handshake:
            return 3;
        default:
            return 0;
    }
}

inline std::vector<Byte> build_long_packet(
    quic_gateway::QuicVersion version, quic_gateway::PacketType type,
    const ConnectionId& dcid, const ConnectionId& scid,
    std::vector<Byte> token, std::size_t payload_size,
    bool fixed_bit = true) {
    std::vector<Byte> packet;
    Byte first_byte = static_cast<Byte>(
        0x80U |
        (static_cast<std::uint32_t>(packet_type_bits(version, type)) << 4U) |
        0x0aU);
    if (fixed_bit) {
        first_byte = static_cast<Byte>(first_byte | 0x40U);
    }
    packet.push_back(first_byte);
    append_u32(packet, static_cast<std::uint32_t>(version));
    append_cid(packet, dcid);
    append_cid(packet, scid);

    if (type == quic_gateway::PacketType::Retry) {
        const std::vector<Byte> token_length =
            encode_varint(static_cast<std::uint64_t>(token.size()));
        packet.insert(packet.end(), token_length.begin(), token_length.end());
        packet.insert(packet.end(), token.begin(), token.end());
        packet.insert(packet.end(), 16U, 0U);
        return packet;
    }

    if (type == quic_gateway::PacketType::Initial) {
        const std::vector<Byte> token_length =
            encode_varint(static_cast<std::uint64_t>(token.size()));
        packet.insert(packet.end(), token_length.begin(), token_length.end());
        packet.insert(packet.end(), token.begin(), token.end());
    }

    const std::vector<Byte> length =
        encode_varint(static_cast<std::uint64_t>(payload_size));
    packet.insert(packet.end(), length.begin(), length.end());
    packet.insert(packet.end(), payload_size, 0U);
    return packet;
}

inline std::vector<Byte> build_short_packet(const ConnectionId& dcid,
                                            std::size_t payload_size) {
    std::vector<Byte> packet;
    packet.push_back(0x51U);
    for (std::size_t i = 0; i < dcid.size(); ++i) {
        packet.push_back(dcid.data()[i]);
    }
    packet.insert(packet.end(), payload_size, 0U);
    return packet;
}

inline std::vector<Byte> build_initial(quic_gateway::QuicVersion version,
                                       const ConnectionId& dcid,
                                       const ConnectionId& scid,
                                       std::vector<Byte> token,
                                       std::size_t payload_size) {
    return build_long_packet(version, quic_gateway::PacketType::Initial,
                             dcid, scid, std::move(token), payload_size);
}

inline quic_gateway::ParseResult parse_packet(const std::vector<Byte>& bytes,
                                              bool from_client = false) {
    quic_gateway::ParseOptions options;
    options.from_client = from_client;
    options.enforce_client_initial_datagram_size = from_client;
    return quic_gateway::parse_udp_datagram(
        ByteView(bytes.data(), bytes.size()), options);
}

}  // namespace test_support

#define CHECK(condition)                                                     \
    ::test_support::check((condition), #condition, __FILE__, __LINE__)

#endif
