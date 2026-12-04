#pragma once

#include "teap/bytes.hpp"
#include "teap/protocol.hpp"
#include "teap/status.hpp"

namespace teap {

struct EapHeader {
    std::uint8_t code = 0;
    std::uint8_t identifier = 0;
    std::uint16_t length = 0;
};

struct TeapHeader {
    std::uint8_t flags = 0;
    std::uint8_t version = 0;
    std::uint8_t reserved = 0;
    bool length_included = false;
    bool more_fragments = false;
    bool start = false;
    std::uint32_t message_length = 0;
};

struct TeapPacket {
    Bytes wire;
    EapHeader eap;
    TeapHeader teap;
    ByteView payload;
};

struct PacketParseOptions {
    bool strict_flag_reserved_bits = true;
    bool strict_header_reserved_byte = true;
    bool require_exact_eap_length = true;
    bool enforce_l_only_on_first_fragment = true;
    std::size_t max_wire_bytes = 65535;
};

Status parse_teap_packet(ByteView wire, TeapPacket& packet,
                         const PacketParseOptions& options = {});

Bytes build_teap_packet(std::uint8_t code, std::uint8_t identifier, ByteView payload,
                        std::uint8_t flags = 0, std::uint32_t message_length = 0,
                        std::uint8_t version = TEAP_VERSION_1);

} // namespace teap
