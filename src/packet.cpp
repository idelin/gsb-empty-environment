#include "tcp_ao/packet.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace tcp_ao {

namespace {

ParseResult failure(TcpAoError error, std::string message) {
    ParseResult result;
    result.ok = false;
    result.error = error;
    result.message = std::move(message);
    return result;
}

void append_bytes(std::vector<uint8_t>& output, const uint8_t* data, std::size_t size) {
    output.insert(output.end(), data, data + size);
}

uint16_t internet_checksum(const uint8_t* data, std::size_t length) {
    uint32_t sum = 0;
    std::size_t i = 0;
    for (; i + 1 < length; i += 2) {
        sum += static_cast<uint32_t>((data[i] << 8) | data[i + 1]);
    }
    if (i < length) {
        sum += static_cast<uint32_t>(data[i] << 8);
    }
    while (sum > 0xFFFFU) {
        sum = (sum & 0xFFFFU) + (sum >> 16);
    }
    return static_cast<uint16_t>(~sum & 0xFFFFU);
}

} // namespace

const char* error_to_string(TcpAoError error) {
    switch (error) {
    case TcpAoError::Ok: return "ok";
    case TcpAoError::PacketTooShort: return "packet is shorter than required header";
    case TcpAoError::InvalidIpHeader: return "invalid IPv4/IPv6 header";
    case TcpAoError::IpLengthMismatch: return "IP total/payload length exceeds packet";
    case TcpAoError::UnsupportedIpProtocol: return "IP protocol is not TCP";
    case TcpAoError::UnsupportedIpExtension: return "unsupported IPv6 extension header";
    case TcpAoError::TruncatedTcpHeader: return "TCP header or segment is truncated";
    case TcpAoError::InvalidDataOffset: return "invalid TCP data offset";
    case TcpAoError::TruncatedOptionLength: return "TCP option length byte is truncated";
    case TcpAoError::InvalidOptionLength: return "TCP option length is out of bounds";
    case TcpAoError::DuplicateTcpAo: return "more than one TCP-AO option";
    case TcpAoError::TcpAoTooShort: return "TCP-AO option length is less than 16";
    case TcpAoError::TcpAoMacLength: return "TCP-AO MAC length is not 12 bytes";
    case TcpAoError::MissingTcpAo: return "TCP segment has no TCP-AO option";
    case TcpAoError::NoMatchingMkt: return "no MKT matches TCP-AO KeyID";
    case TcpAoError::MacMismatch: return "TCP-AO MAC verification failed";
    case TcpAoError::ReplayDetected: return "TCP-AO replay detected";
    case TcpAoError::SneRollback: return "TCP-AO SNE rollback or out-of-window segment";
    case TcpAoError::InvalidDirection: return "packet direction does not match flow";
    case TcpAoError::InvalidKeyLength: return "traffic key has invalid length";
    case TcpAoError::InvalidArgument: return "invalid library argument";
    case TcpAoError::OptionSmuggling: return "non-padding bytes after TCP option EOL";
    }
    return "unknown TCP-AO error";
}

ParseResult parse_ip_tcp_packet(ByteView packet) {
    if (packet.empty()) {
        return failure(TcpAoError::PacketTooShort, "empty packet");
    }

    ParsedPacket parsed;
    parsed.packet = packet;
    parsed.ip_version = static_cast<uint8_t>(packet[0] >> 4);

    std::size_t ip_end = 0;

    if (parsed.ip_version == 4) {
        if (packet.size() < 20) {
            return failure(TcpAoError::PacketTooShort, "IPv4 header is truncated");
        }
        const std::size_t ihl = static_cast<std::size_t>(packet[0] & 0x0F) * 4;
        if (ihl < 20 || ihl > 60) {
            return failure(TcpAoError::InvalidIpHeader, "invalid IPv4 IHL");
        }
        const uint16_t total_length = read_be16(packet.data() + 2);
        if (total_length < ihl || total_length > packet.size()) {
            return failure(TcpAoError::IpLengthMismatch, "IPv4 total length is outside buffer");
        }

        parsed.ip_header_length = ihl;
        parsed.ip_total_length = total_length;
        parsed.ip_protocol = packet[9];
        if (parsed.ip_protocol != 6) {
            return failure(TcpAoError::UnsupportedIpProtocol, "IPv4 protocol is not TCP");
        }
        parsed.source_address = make_ipv4(packet.data() + 12);
        parsed.destination_address = make_ipv4(packet.data() + 16);
        parsed.tcp_offset = ihl;
        parsed.tcp_segment_length = total_length - ihl;
        ip_end = total_length;
    } else if (parsed.ip_version == 6) {
        if (packet.size() < 40) {
            return failure(TcpAoError::PacketTooShort, "IPv6 header is truncated");
        }
        const uint16_t payload_length = read_be16(packet.data() + 4);
        parsed.ip_header_length = 40;
        parsed.ip_total_length = 40 + payload_length;
        if (payload_length == 0) {
            parsed.ip_total_length = packet.size();
        } else if (parsed.ip_total_length > packet.size()) {
            return failure(TcpAoError::IpLengthMismatch, "IPv6 payload length is outside buffer");
        }
        ip_end = parsed.ip_total_length;
        parsed.source_address = make_ipv6(packet.data() + 8);
        parsed.destination_address = make_ipv6(packet.data() + 24);

        uint8_t next_header = packet[6];
        std::size_t offset = 40;
        while (next_header != 6) {
            std::size_t extension_length = 0;
            switch (next_header) {
            case 0: // Hop-by-Hop Options
            case 60: // Destination Options
                if (offset + 2 > ip_end) {
                    return failure(TcpAoError::PacketTooShort, "IPv6 options header truncated");
                }
                extension_length = (static_cast<std::size_t>(packet[offset + 1]) + 1) * 8;
                next_header = packet[offset];
                break;
            case 43: // Routing
                if (offset + 2 > ip_end) {
                    return failure(TcpAoError::PacketTooShort, "IPv6 routing header truncated");
                }
                extension_length = (static_cast<std::size_t>(packet[offset + 1]) + 1) * 8;
                next_header = packet[offset];
                break;
            case 44: // Fragment
                extension_length = 8;
                next_header = packet[offset];
                break;
            case 51: // Authentication Header
                if (offset + 2 > ip_end) {
                    return failure(TcpAoError::PacketTooShort, "IPv6 AH truncated");
                }
                extension_length = (static_cast<std::size_t>(packet[offset + 1]) + 2) * 4;
                next_header = packet[offset];
                break;
            default:
                return failure(TcpAoError::UnsupportedIpExtension,
                               "unsupported IPv6 extension header");
            }
            if (extension_length == 0 || offset + extension_length > ip_end) {
                return failure(TcpAoError::PacketTooShort, "IPv6 extension header length invalid");
            }
            offset += extension_length;
            if (offset >= ip_end) {
                return failure(TcpAoError::TruncatedTcpHeader, "IPv6 chain ends before TCP");
            }
        }

        parsed.ip_protocol = 6;
        parsed.tcp_offset = offset;
        parsed.tcp_segment_length = ip_end - offset;
    } else {
        return failure(TcpAoError::InvalidIpHeader, "IP version is neither 4 nor 6");
    }

    if (parsed.tcp_segment_length < 20) {
        return failure(TcpAoError::TruncatedTcpHeader, "TCP header is shorter than 20 bytes");
    }

    const uint8_t* tcp = packet.data() + parsed.tcp_offset;
    parsed.source_port = read_be16(tcp);
    parsed.destination_port = read_be16(tcp + 2);
    parsed.sequence_number = read_be32(tcp + 4);
    parsed.acknowledgment_number = read_be32(tcp + 8);
    parsed.data_offset = static_cast<uint8_t>(tcp[12] >> 4);
    parsed.tcp_header_length = static_cast<std::size_t>(parsed.data_offset) * 4;
    if (parsed.data_offset < 5 || parsed.data_offset > 15) {
        return failure(TcpAoError::InvalidDataOffset, "TCP data offset is outside 5..15");
    }
    if (parsed.tcp_header_length > parsed.tcp_segment_length) {
        return failure(TcpAoError::TruncatedTcpHeader, "TCP data offset exceeds segment length");
    }

    parsed.flags = tcp[13];
    parsed.window = read_be16(tcp + 14);
    parsed.checksum = read_be16(tcp + 16);
    parsed.urgent_pointer = read_be16(tcp + 18);
    parsed.payload_offset = parsed.tcp_offset + parsed.tcp_header_length;
    parsed.payload_length = parsed.tcp_segment_length - parsed.tcp_header_length;

    std::size_t option_position = 20;
    bool eol_seen = false;
    std::size_t eol_position = 0;
    while (option_position < parsed.tcp_header_length) {
        const uint8_t kind = tcp[option_position];
        if (kind == 0) { // End of Option List
            parsed.options.push_back(TcpOptionInfo{kind, 0, option_position});
            eol_seen = true;
            eol_position = option_position;
            break;
        }
        if (kind == 1) { // No-Operation
            parsed.options.push_back(TcpOptionInfo{kind, 1, option_position});
            ++option_position;
            continue;
        }
        if (option_position + 1 >= parsed.tcp_header_length) {
            return failure(TcpAoError::TruncatedOptionLength, "missing TCP option length");
        }
        const uint8_t length = tcp[option_position + 1];
        if (length < 2 || option_position + length > parsed.tcp_header_length) {
            return failure(TcpAoError::InvalidOptionLength, "TCP option length exceeds options area");
        }

        parsed.options.push_back(TcpOptionInfo{kind, length, option_position});
        if (kind == kTcpAoKind) {
            if (parsed.has_ao) {
                return failure(TcpAoError::DuplicateTcpAo, "duplicate TCP-AO option");
            }
            if (length < kTcpAoMinimumLength) {
                return failure(TcpAoError::TcpAoTooShort, "TCP-AO length must be at least 16");
            }
            parsed.has_ao = true;
            parsed.ao.kind = kind;
            parsed.ao.length = length;
            parsed.ao.option_offset = parsed.tcp_offset + option_position;
            parsed.ao.key_id = tcp[option_position + 2];
            parsed.ao.rnext_key_id = tcp[option_position + 3];
            parsed.ao.mac_offset = parsed.ao.option_offset + 4;
            parsed.ao.mac = ByteView(packet.data() + parsed.ao.mac_offset,
                                    static_cast<std::size_t>(length) - 4);
        }
        option_position += length;
    }

    if (eol_seen) {
        for (std::size_t position = eol_position + 1; position < parsed.tcp_header_length;
             ++position) {
            const uint8_t trailing_byte = tcp[position];
            if (trailing_byte != 0x00 && trailing_byte != 0x01) {
                return failure(TcpAoError::OptionSmuggling,
                                "TCP option bytes after EOL are not padding");
            }
        }
    }

    ParseResult result;
    result.ok = true;
    result.error = TcpAoError::Ok;
    result.packet = std::move(parsed);
    return result;
}

std::vector<uint8_t> build_mac_message(const ParsedPacket& packet, uint32_t sne,
                                       bool include_other_options) {
    std::vector<uint8_t> message;
    message.reserve(4 + (packet.ip_version == 4 ? 12 : 40) + packet.tcp_segment_length +
                    packet.payload_length);

    const std::size_t sne_offset = message.size();
    message.resize(sne_offset + 4);
    write_be32(message.data() + sne_offset, sne);

    if (packet.ip_version == 4) {
        append_bytes(message, packet.source_address.bytes.data(), 4);
        append_bytes(message, packet.destination_address.bytes.data(), 4);
        message.push_back(0);
        message.push_back(6);
        const std::size_t length_offset = message.size();
        message.resize(length_offset + 2);
        write_be16(message.data() + length_offset,
                   static_cast<uint16_t>(packet.tcp_segment_length));
    } else {
        append_bytes(message, packet.source_address.bytes.data(), 16);
        append_bytes(message, packet.destination_address.bytes.data(), 16);
        const std::size_t length_offset = message.size();
        message.resize(length_offset + 4);
        write_be32(message.data() + length_offset,
                   static_cast<uint32_t>(packet.tcp_segment_length));
        message.push_back(0);
        message.push_back(0);
        message.push_back(0);
        message.push_back(6);
    }

    const std::size_t tcp_message_offset = message.size();
    const uint8_t* tcp = packet.packet.data() + packet.tcp_offset;

    if (include_other_options) {
        append_bytes(message, tcp, packet.tcp_segment_length);
        const std::size_t checksum_offset = tcp_message_offset + 16;
        message[checksum_offset] = 0;
        message[checksum_offset + 1] = 0;
        if (packet.has_ao) {
            const std::size_t mac_relative = packet.ao.mac_offset - packet.tcp_offset;
            std::fill(message.begin() + tcp_message_offset + mac_relative,
                      message.begin() + tcp_message_offset + mac_relative + packet.ao.mac.size(),
                      static_cast<uint8_t>(0));
        }
    } else {
        uint8_t fixed_header[20];
        std::memcpy(fixed_header, tcp, sizeof(fixed_header));
        fixed_header[16] = 0;
        fixed_header[17] = 0;
        append_bytes(message, fixed_header, sizeof(fixed_header));

        if (packet.has_ao) {
            append_bytes(message, packet.packet.data() + packet.ao.option_offset, 4);
            message.insert(message.end(), packet.ao.length - 4, 0);
        }
        if (packet.payload_length > 0) {
            append_bytes(message, packet.packet.data() + packet.payload_offset,
                         packet.payload_length);
        }
    }

    return message;
}

std::array<uint8_t, kTcpAoMacLength> compute_tcp_ao_mac(const ParsedPacket& packet,
                                                        ByteView traffic_key,
                                                        MacAlgorithm algorithm,
                                                        uint32_t sne,
                                                        bool include_other_options) {
    const std::vector<uint8_t> message =
        build_mac_message(packet, sne, include_other_options);
    return compute_mac_96(algorithm, traffic_key, ByteView(message.data(), message.size()));
}

void sign_tcp_ao_packet_in_place(std::vector<uint8_t>& packet, ByteView traffic_key,
                                 MacAlgorithm algorithm, uint32_t sne,
                                 bool include_other_options) {
    const ParseResult parsed_result = parse_ip_tcp_packet(ByteView(packet.data(), packet.size()));
    if (!parsed_result.ok || !parsed_result.packet.has_ao) {
        throw std::runtime_error(parsed_result.ok ? "packet has no TCP-AO option"
                                                   : parsed_result.message);
    }
    const ParsedPacket& parsed = parsed_result.packet;
    if (parsed.ao.mac.size() != kTcpAoMacLength) {
        throw std::runtime_error("TCP-AO MAC field must contain 12 bytes");
    }
    const auto mac = compute_tcp_ao_mac(parsed, traffic_key, algorithm, sne,
                                        include_other_options);
    std::copy(mac.begin(), mac.end(), packet.begin() + parsed.ao.mac_offset);
}

uint16_t compute_tcp_checksum(const ParsedPacket& packet) {
    std::vector<uint8_t> pseudo;
    if (packet.ip_version == 4) {
        append_bytes(pseudo, packet.source_address.bytes.data(), 4);
        append_bytes(pseudo, packet.destination_address.bytes.data(), 4);
        pseudo.push_back(0);
        pseudo.push_back(6);
        pseudo.resize(pseudo.size() + 2);
        write_be16(pseudo.data() + pseudo.size() - 2,
                   static_cast<uint16_t>(packet.tcp_segment_length));
    } else {
        append_bytes(pseudo, packet.source_address.bytes.data(), 16);
        append_bytes(pseudo, packet.destination_address.bytes.data(), 16);
        pseudo.resize(pseudo.size() + 4);
        write_be32(pseudo.data() + pseudo.size() - 4,
                   static_cast<uint32_t>(packet.tcp_segment_length));
        pseudo.insert(pseudo.end(), {0, 0, 0, 6});
    }

    std::vector<uint8_t> tcp(packet.packet.data() + packet.tcp_offset,
                             packet.packet.data() + packet.tcp_offset + packet.tcp_segment_length);
    if (tcp.size() >= 18) {
        tcp[16] = 0;
        tcp[17] = 0;
    }
    std::vector<uint8_t> combined;
    combined.reserve(pseudo.size() + tcp.size());
    append_bytes(combined, pseudo.data(), pseudo.size());
    append_bytes(combined, tcp.data(), tcp.size());
    return internet_checksum(combined.data(), combined.size());
}

} // namespace tcp_ao
