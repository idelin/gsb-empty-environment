#include "sdn/dataplane.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
        ++g_failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

void write_be16(std::vector<std::uint8_t>& bytes, std::size_t offset,
                std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
    bytes[offset + 1U] = static_cast<std::uint8_t>(value & 0xffU);
}

void write_be32(std::vector<std::uint8_t>& bytes, std::size_t offset,
                std::uint32_t value) {
    bytes[offset] = static_cast<std::uint8_t>((value >> 24U) & 0xffU);
    bytes[offset + 1U] = static_cast<std::uint8_t>((value >> 16U) & 0xffU);
    bytes[offset + 2U] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
    bytes[offset + 3U] = static_cast<std::uint8_t>(value & 0xffU);
}

std::uint16_t read_be16(const std::vector<std::uint8_t>& bytes,
                        std::size_t offset) {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(bytes[offset]) << 8U) |
        static_cast<std::uint16_t>(bytes[offset + 1U]));
}

sdn::Ipv4Address address(std::uint32_t value) {
    return sdn::Ipv4Address::from_u32(value);
}

std::vector<std::uint8_t> make_ipv4(std::uint8_t protocol,
                                    sdn::Ipv4Address source,
                                    sdn::Ipv4Address destination,
                                    std::vector<std::uint8_t> transport,
                                    std::uint16_t identification = 1U,
                                    std::uint16_t fragment = 0x4000U) {
    const std::size_t total = 20U + transport.size();
    std::vector<std::uint8_t> packet(total, 0U);
    packet[0U] = 0x45U;
    packet[1U] = 0U;
    write_be16(packet, 2U, static_cast<std::uint16_t>(total));
    write_be16(packet, 4U, identification);
    write_be16(packet, 6U, fragment);
    packet[8U] = 64U;
    packet[9U] = protocol;
    packet[12U] = source.bytes[0];
    packet[13U] = source.bytes[1];
    packet[14U] = source.bytes[2];
    packet[15U] = source.bytes[3];
    packet[16U] = destination.bytes[0];
    packet[17U] = destination.bytes[1];
    packet[18U] = destination.bytes[2];
    packet[19U] = destination.bytes[3];
    write_be16(packet, 10U, sdn::internet_checksum(sdn::ByteView(packet)));
    for (std::size_t index = 0U; index < transport.size(); ++index) {
        packet[20U + index] = transport[index];
    }
    return packet;
}

std::vector<std::uint8_t> tcp_options_window_scale(std::uint8_t shift) {
    return {3U, 3U, shift, 1U};
}

struct TcpSpec {
    std::uint16_t source_port{0};
    std::uint16_t destination_port{0};
    std::uint32_t sequence{0};
    std::uint32_t acknowledgement{0};
    std::uint8_t flags{0};
    std::uint16_t window{65535U};
    std::vector<std::uint8_t> options;
    std::vector<std::uint8_t> payload;
};

std::vector<std::uint8_t> make_tcp_packet(sdn::Ipv4Address source,
                                          sdn::Ipv4Address destination,
                                          const TcpSpec& spec,
                                          std::uint16_t identification = 1U) {
    const std::size_t header_length = 20U + spec.options.size();
    std::vector<std::uint8_t> segment(header_length + spec.payload.size(), 0U);
    write_be16(segment, 0U, spec.source_port);
    write_be16(segment, 2U, spec.destination_port);
    write_be32(segment, 4U, spec.sequence);
    write_be32(segment, 8U, spec.acknowledgement);
    segment[12U] =
        static_cast<std::uint8_t>((header_length / 4U) << 4U);
    segment[13U] = spec.flags;
    write_be16(segment, 14U, spec.window);
    for (std::size_t index = 0U; index < spec.options.size(); ++index) {
        segment[20U + index] = spec.options[index];
    }
    for (std::size_t index = 0U; index < spec.payload.size(); ++index) {
        segment[header_length + index] = spec.payload[index];
    }
    const std::uint16_t checksum = sdn::transport_checksum(
        source, destination, 6U, sdn::ByteView(segment));
    write_be16(segment, 16U, checksum);
    return make_ipv4(6U, source, destination, std::move(segment),
                     identification);
}

std::vector<std::uint8_t> make_udp_packet(
    sdn::Ipv4Address source, sdn::Ipv4Address destination,
    std::uint16_t source_port, std::uint16_t destination_port,
    const std::vector<std::uint8_t>& payload) {
    const std::size_t length = 8U + payload.size();
    std::vector<std::uint8_t> segment(length, 0U);
    write_be16(segment, 0U, source_port);
    write_be16(segment, 2U, destination_port);
    write_be16(segment, 4U, static_cast<std::uint16_t>(length));
    for (std::size_t index = 0U; index < payload.size(); ++index) {
        segment[8U + index] = payload[index];
    }
    const std::uint16_t checksum = sdn::transport_checksum(
        source, destination, 17U, sdn::ByteView(segment));
    write_be16(segment, 6U, checksum == 0U ? 0xffffU : checksum);
    return make_ipv4(17U, source, destination, std::move(segment));
}

std::vector<std::uint8_t> make_icmp_error(
    std::uint8_t type, std::uint8_t code, sdn::Ipv4Address outer_source,
    sdn::Ipv4Address outer_destination,
    const std::vector<std::uint8_t>& quoted) {
    std::vector<std::uint8_t> icmp(8U + quoted.size(), 0U);
    icmp[0U] = type;
    icmp[1U] = code;
    if (type == 3U && code == 4U) {
        write_be16(icmp, 6U, 1400U);
    }
    for (std::size_t index = 0U; index < quoted.size(); ++index) {
        icmp[8U + index] = quoted[index];
    }
    write_be16(icmp, 2U, sdn::internet_checksum(sdn::ByteView(icmp)));
    return make_ipv4(1U, outer_source, outer_destination, std::move(icmp));
}

bool ipv4_checksum_ok(const std::vector<std::uint8_t>& packet,
                      std::size_t ip_offset) {
    const std::size_t header_length =
        static_cast<std::size_t>(packet[ip_offset] & 0x0fU) * 4U;
    return sdn::internet_checksum(
               sdn::ByteView(packet.data() + ip_offset, header_length)) == 0U;
}

bool transport_checksum_ok(const std::vector<std::uint8_t>& packet,
                           std::size_t ip_offset,
                           std::uint8_t protocol) {
    const std::size_t header_length =
        static_cast<std::size_t>(packet[ip_offset] & 0x0fU) * 4U;
    const std::size_t total_length =
        static_cast<std::size_t>(read_be16(packet, ip_offset + 2U));
    const sdn::Ipv4Address source{packet[ip_offset + 12U],
                                  packet[ip_offset + 13U],
                                  packet[ip_offset + 14U],
                                  packet[ip_offset + 15U]};
    const sdn::Ipv4Address destination{packet[ip_offset + 16U],
                                       packet[ip_offset + 17U],
                                       packet[ip_offset + 18U],
                                       packet[ip_offset + 19U]};
    std::size_t segment_length = total_length - header_length;
    if (protocol == 17U && segment_length >= 8U) {
        segment_length =
            static_cast<std::size_t>(read_be16(packet, ip_offset + header_length + 4U));
    }
    return sdn::transport_checksum(
               source, destination, protocol,
               sdn::ByteView(packet.data() + ip_offset + header_length,
                             segment_length)) == 0U;
}

sdn::Endpoint endpoint(std::uint32_t ip, std::uint16_t port) {
    return sdn::Endpoint{address(ip), port};
}

sdn::ConntrackConfig snat_config() {
    sdn::ConntrackConfig config;
    config.enable_snat = true;
    config.snat_address = address(0xcb007105U);
    config.snat_port_min = 40000U;
    config.snat_port_max = 40010U;
    config.preserve_source_port = false;
    return config;
}

void test_geneve() {
    sdn::GenevePacket packet;
    packet.protocol_type = 0x0800U;
    packet.vni = 0x00abcdefU;
    packet.options.push_back(
        sdn::GeneveOption{0x0108U, 1U, false, {1U, 2U, 3U}});
    packet.options.push_back(
        sdn::GeneveOption{0x0108U, 2U, true, {4U, 5U, 6U, 7U, 8U}});
    packet.payload = {0xdeU, 0xadU, 0xbeU, 0xefU};

    std::vector<std::uint8_t> wire;
    CHECK(sdn::encode_geneve(packet, wire) == sdn::Status::Ok);
    CHECK(wire.size() == 8U + 8U + 12U + 4U);
    CHECK((wire[0U] & 0x3fU) == 5U);
    CHECK(wire[7U] == 0U);

    sdn::GeneveOptionRegistry registry;
    registry.allow(0x0108U, 1U);
    registry.allow(0x0108U, 2U);
    const sdn::GeneveDecodeResult decoded =
        sdn::decode_geneve(sdn::ByteView(wire), registry);
    CHECK(decoded.status == sdn::Status::Ok);
    CHECK(decoded.packet.version == 0U);
    CHECK(decoded.packet.vni == 0x00abcdefU);
    CHECK(decoded.packet.protocol_type == 0x0800U);
    CHECK(decoded.packet.options.size() == 2U);
    CHECK(decoded.packet.options[0U].data.size() == 3U);
    CHECK(decoded.packet.options[1U].critical);
    CHECK(decoded.packet.payload == packet.payload);

    sdn::GeneveOptionRegistry only_first;
    only_first.allow(0x0108U, 1U);
    sdn::GeneveDecodeResult filtered =
        sdn::decode_geneve(sdn::ByteView(wire), only_first);
    CHECK(filtered.status == sdn::Status::UnknownCriticalOption);
    CHECK(filtered.rejected_option.option_type == 2U);

    std::vector<std::uint8_t> noncritical;
    CHECK(sdn::encode_geneve(
              sdn::GenevePacket{0U, false, false, 0x0800U, 7U,
                                {sdn::GeneveOption{0x2000U, 9U, false,
                                                   {0xaaU, 0xbbU}}},
                                {1U, 2U}},
              noncritical) == sdn::Status::Ok);
    const sdn::GeneveDecodeResult unknown =
        sdn::decode_geneve(sdn::ByteView(noncritical), only_first);
    CHECK(unknown.status == sdn::Status::Ok);
    CHECK(unknown.packet.options.empty());
    CHECK(unknown.packet.payload == std::vector<std::uint8_t>({1U, 2U}));

    std::vector<std::uint8_t> bad_version = wire;
    bad_version[0U] = static_cast<std::uint8_t>(bad_version[0U] | 0x40U);
    CHECK(sdn::decode_geneve(sdn::ByteView(bad_version), registry).status ==
          sdn::Status::InvalidVersion);

    std::vector<std::uint8_t> bad_length(8U, 0U);
    bad_length[0U] = 4U;
    CHECK(sdn::decode_geneve(sdn::ByteView(bad_length), registry).status ==
          sdn::Status::InvalidOptionLength);

    std::vector<std::uint8_t> bad_tlv(12U, 0U);
    bad_tlv[0U] = 1U;
    bad_tlv[8U] = 0x01U;
    bad_tlv[9U] = 0x08U;
    bad_tlv[10U] = 1U;
    bad_tlv[11U] = 0x81U;
    CHECK(sdn::decode_geneve(sdn::ByteView(bad_tlv), registry).status ==
          sdn::Status::InvalidOptionLength);
}

std::uint64_t establish_connection(sdn::ConntrackTable& table,
                                   std::uint32_t client_sequence,
                                   std::uint8_t client_scale,
                                   std::uint8_t server_scale,
                                   std::uint16_t client_port,
                                   std::vector<std::uint8_t>* last_output,
                                   bool client_uses_ws = true,
                                   bool server_uses_ws = true) {
    const sdn::Ipv4Address client = address(0x0a000002U);
    const sdn::Ipv4Address server = address(0x08080808U);
    std::vector<std::uint8_t> out;

    TcpSpec syn;
    syn.source_port = client_port;
    syn.destination_port = 443U;
    syn.sequence = client_sequence;
    syn.flags = 0x02U;
    if (client_uses_ws) {
        syn.options = tcp_options_window_scale(client_scale);
    }
    sdn::ProcessResult result = table.process_packet(
        sdn::ByteView(make_tcp_packet(client, server, syn)),
        sdn::PacketDirection::FromInternal, out);
    CHECK(result.status == sdn::Status::Ok);
    CHECK(result.state == sdn::TcpState::SynSent);
    CHECK(ipv4_checksum_ok(out, 0U));
    const std::uint64_t id = result.connection_id;

    TcpSpec syn_ack;
    syn_ack.source_port = 443U;
    syn_ack.destination_port = 40000U;
    syn_ack.sequence = 9000U;
    syn_ack.acknowledgement = client_sequence + 1U;
    syn_ack.flags = 0x12U;
    syn_ack.window = 1U;
    if (server_uses_ws) {
        syn_ack.options = tcp_options_window_scale(server_scale);
    }
    result = table.process_packet(
        sdn::ByteView(make_tcp_packet(server, address(0xcb007105U), syn_ack)),
        sdn::PacketDirection::FromExternal, out);
    CHECK(result.status == sdn::Status::Ok);
    CHECK(result.state == sdn::TcpState::SynRecv);
    CHECK(ipv4_checksum_ok(out, 0U));
    CHECK(transport_checksum_ok(out, 0U, 6U));

    TcpSpec ack;
    ack.source_port = client_port;
    ack.destination_port = 443U;
    ack.sequence = client_sequence + 1U;
    ack.acknowledgement = 9001U;
    ack.flags = 0x10U;
    result = table.process_packet(
        sdn::ByteView(make_tcp_packet(client, server, ack)),
        sdn::PacketDirection::FromInternal, out);
    CHECK(result.status == sdn::Status::Ok);
    CHECK(result.state == sdn::TcpState::Established);
    CHECK(result.connection_id == id);
    if (last_output != nullptr) {
        *last_output = out;
    }
    return id;
}

void test_tcp_nat_window_and_port_pool() {
    sdn::ConntrackTable table(snat_config());
    std::vector<std::uint8_t> out;
    const std::uint64_t id =
        establish_connection(table, 1000U, 7U, 5U, 5555U, &out);

    const std::optional<sdn::ConntrackEntryInfo> info = table.entry(id);
    CHECK(info.has_value());
    CHECK(info->wscale_internal_seen);
    CHECK(info->wscale_external_seen);
    CHECK(info->wscale_negotiated);
    CHECK(info->wscale_internal == 7U);
    CHECK(info->wscale_external == 5U);
    CHECK(info->translated_local_endpoint.port == 40000U);
    CHECK(info->translated_local_endpoint.address ==
          address(0xcb007105U));

    std::vector<std::uint8_t> first_out;
    TcpSpec first;
    first.source_port = 5555U;
    first.destination_port = 443U;
    first.sequence = 1001U;
    first.acknowledgement = 9001U;
    first.flags = 0x18U;
    first.payload.assign(1U, 0x41U);
    CHECK(table.process_packet(
              sdn::ByteView(make_tcp_packet(address(0x0a000002U),
                                             address(0x08080808U), first)),
              sdn::PacketDirection::FromInternal, first_out)
              .status == sdn::Status::Ok);
    CHECK(ipv4_checksum_ok(first_out, 0U));
    CHECK(transport_checksum_ok(first_out, 0U, 6U));

    TcpSpec scaled;
    scaled.source_port = 443U;
    scaled.destination_port = 40000U;
    scaled.sequence = 9001U;
    scaled.acknowledgement = 1002U;
    scaled.flags = 0x10U;
    scaled.window = 1U;
    CHECK(table.process_packet(
              sdn::ByteView(make_tcp_packet(address(0x08080808U),
                                             address(0xcb007105U), scaled)),
              sdn::PacketDirection::FromExternal, out)
              .status == sdn::Status::Ok);
    const std::optional<sdn::ConntrackEntryInfo> scaled_info = table.entry(id);
    CHECK(scaled_info.has_value());
    CHECK(scaled_info->max_window_external == 32U);

    TcpSpec forged;
    forged.source_port = 5555U;
    forged.destination_port = 443U;
    forged.sequence = 200000U;
    forged.acknowledgement = 9002U;
    forged.flags = 0x10U;
    const sdn::ProcessResult forged_result = table.process_packet(
        sdn::ByteView(make_tcp_packet(address(0x0a000002U),
                                       address(0x08080808U), forged)),
        sdn::PacketDirection::FromInternal, out);
    CHECK(forged_result.status == sdn::Status::OutOfWindow);
    CHECK(out.empty());

    TcpSpec second_syn;
    second_syn.source_port = 5556U;
    second_syn.destination_port = 443U;
    second_syn.sequence = 2000U;
    second_syn.flags = 0x02U;
    const sdn::ProcessResult second = table.process_packet(
        sdn::ByteView(make_tcp_packet(address(0x0a000002U),
                                       address(0x08080808U), second_syn)),
        sdn::PacketDirection::FromInternal, out);
    CHECK(second.status == sdn::Status::Ok);
    CHECK(second.connection_id != id);
    const std::optional<sdn::ConntrackEntryInfo> second_info =
        table.entry(second.connection_id);
    CHECK(second_info.has_value());
    CHECK(second_info->translated_local_endpoint.port == 40001U);

    sdn::ConntrackConfig exhausted_config = snat_config();
    exhausted_config.snat_port_max = 40000U;
    sdn::ConntrackTable exhausted(exhausted_config);
    TcpSpec first_syn;
    first_syn.source_port = 5558U;
    first_syn.destination_port = 443U;
    first_syn.sequence = 2500U;
    first_syn.flags = 0x02U;
    CHECK(exhausted.process_packet(
              sdn::ByteView(make_tcp_packet(address(0x0a000002U),
                                             address(0x08080808U),
                                             first_syn)),
              sdn::PacketDirection::FromInternal, out)
              .status == sdn::Status::Ok);
    TcpSpec third_syn;
    third_syn.source_port = 5557U;
    third_syn.destination_port = 443U;
    third_syn.sequence = 3000U;
    third_syn.flags = 0x02U;
    CHECK(exhausted.process_packet(
              sdn::ByteView(make_tcp_packet(address(0x0a000002U),
                                             address(0x08080808U),
                                             third_syn)),
              sdn::PacketDirection::FromInternal, out)
              .status == sdn::Status::PortPoolExhausted);
}

void test_sequence_wraparound() {
    sdn::ConntrackTable table(snat_config());
    const sdn::Ipv4Address client = address(0x0a000002U);
    const sdn::Ipv4Address server = address(0x08080808U);
    std::vector<std::uint8_t> out;

    TcpSpec syn;
    syn.source_port = 6000U;
    syn.destination_port = 443U;
    syn.sequence = 0xfffffff0U;
    syn.flags = 0x02U;
    sdn::ProcessResult result = table.process_packet(
        sdn::ByteView(make_tcp_packet(client, server, syn)),
        sdn::PacketDirection::FromInternal, out);
    CHECK(result.status == sdn::Status::Ok);
    const std::uint64_t id = result.connection_id;

    TcpSpec syn_ack;
    syn_ack.source_port = 443U;
    syn_ack.destination_port = 40000U;
    syn_ack.sequence = 0x100U;
    syn_ack.acknowledgement = 0xfffffff1U;
    syn_ack.flags = 0x12U;
    result = table.process_packet(
        sdn::ByteView(make_tcp_packet(server, address(0xcb007105U), syn_ack)),
        sdn::PacketDirection::FromExternal, out);
    CHECK(result.status == sdn::Status::Ok);

    TcpSpec ack;
    ack.source_port = 6000U;
    ack.destination_port = 443U;
    ack.sequence = 0xfffffff1U;
    ack.acknowledgement = 0x101U;
    ack.flags = 0x10U;
    result = table.process_packet(
        sdn::ByteView(make_tcp_packet(client, server, ack)),
        sdn::PacketDirection::FromInternal, out);
    CHECK(result.status == sdn::Status::Ok);
    CHECK(result.state == sdn::TcpState::Established);

    TcpSpec wrapped;
    wrapped.source_port = 6000U;
    wrapped.destination_port = 443U;
    wrapped.sequence = 0xfffffff1U;
    wrapped.acknowledgement = 0x101U;
    wrapped.flags = 0x18U;
    wrapped.payload.assign(32U, 0x42U);
    result = table.process_packet(
        sdn::ByteView(make_tcp_packet(client, server, wrapped)),
        sdn::PacketDirection::FromInternal, out);
    CHECK(result.status == sdn::Status::Ok);
    const std::optional<sdn::ConntrackEntryInfo> info = table.entry(id);
    CHECK(info.has_value());
    CHECK(info->highest_end_internal == 0x11U);

    TcpSpec continued;
    continued.source_port = 6000U;
    continued.destination_port = 443U;
    continued.sequence = 0x11U;
    continued.acknowledgement = 0x101U;
    continued.flags = 0x18U;
    continued.payload.assign(8U, 0x43U);
    result = table.process_packet(
        sdn::ByteView(make_tcp_packet(client, server, continued)),
        sdn::PacketDirection::FromInternal, out);
    CHECK(result.status == sdn::Status::Ok);
    CHECK(table.entry(id)->highest_end_internal == 0x19U);

    TcpSpec forged;
    forged.source_port = 6000U;
    forged.destination_port = 443U;
    forged.sequence = 0x00010020U;
    forged.acknowledgement = 0x101U;
    forged.flags = 0x10U;
    result = table.process_packet(
        sdn::ByteView(make_tcp_packet(client, server, forged)),
        sdn::PacketDirection::FromInternal, out);
    CHECK(result.status == sdn::Status::OutOfWindow);
}

void test_ws_negotiation_and_closed_reuse() {
    sdn::ConntrackTable table(snat_config());
    std::vector<std::uint8_t> out;
    const std::uint64_t id = establish_connection(
        table, 4000U, 7U, 5U, 6100U, &out, true, false);
    const std::optional<sdn::ConntrackEntryInfo> info = table.entry(id);
    CHECK(info.has_value());
    CHECK(info->wscale_internal_seen);
    CHECK(!info->wscale_external_seen);
    CHECK(!info->wscale_negotiated);

    TcpSpec rst;
    rst.source_port = 6100U;
    rst.destination_port = 443U;
    rst.sequence = 4001U;
    rst.acknowledgement = 9001U;
    rst.flags = 0x14U;
    sdn::ProcessResult result = table.process_packet(
        sdn::ByteView(make_tcp_packet(address(0x0a000002U),
                                       address(0x08080808U), rst)),
        sdn::PacketDirection::FromInternal, out);
    CHECK(result.status == sdn::Status::Ok);
    CHECK(result.state == sdn::TcpState::Closed);

    TcpSpec new_syn;
    new_syn.source_port = 6100U;
    new_syn.destination_port = 443U;
    new_syn.sequence = 5000U;
    new_syn.flags = 0x02U;
    result = table.process_packet(
        sdn::ByteView(make_tcp_packet(address(0x0a000002U),
                                       address(0x08080808U), new_syn)),
        sdn::PacketDirection::FromInternal, out);
    CHECK(result.status == sdn::Status::Ok);
    CHECK(result.state == sdn::TcpState::SynSent);
    CHECK(result.connection_id != id);
    CHECK(table.size() == 1U);
}

void test_udp_and_dnat() {
    sdn::ConntrackTable table(snat_config());
    const sdn::Ipv4Address client = address(0x0a000002U);
    const sdn::Ipv4Address server = address(0x08080808U);
    std::vector<std::uint8_t> out;

    sdn::ProcessResult result = table.process_packet(
        sdn::ByteView(make_udp_packet(client, server, 7000U, 53U,
                                      {1U, 2U, 3U, 4U})),
        sdn::PacketDirection::FromInternal, out);
    CHECK(result.status == sdn::Status::Ok);
    CHECK(result.translated);
    CHECK(read_be16(out, 20U) == 40000U);
    CHECK(ipv4_checksum_ok(out, 0U));
    CHECK(transport_checksum_ok(out, 0U, 17U));

    result = table.process_packet(
        sdn::ByteView(make_udp_packet(server, address(0xcb007105U), 53U,
                                      40000U, {5U, 6U})),
        sdn::PacketDirection::FromExternal, out);
    CHECK(result.status == sdn::Status::Ok);
    CHECK(read_be16(out, 20U) == 53U);
    CHECK(read_be16(out, 22U) == 7000U);
    CHECK(ipv4_checksum_ok(out, 0U));
    CHECK(transport_checksum_ok(out, 0U, 17U));

    sdn::ConntrackTable dnat_table(snat_config());
    sdn::DnatRule rule;
    rule.protocol = sdn::TransportProtocol::Tcp;
    rule.external_service = endpoint(0xc633640aU, 8080U);
    rule.internal_destination = endpoint(0x0a000005U, 80U);
    CHECK(dnat_table.add_dnat_rule(rule) == sdn::Status::Ok);

    TcpSpec syn;
    syn.source_port = 32000U;
    syn.destination_port = 8080U;
    syn.sequence = 500U;
    syn.flags = 0x02U;
    result = dnat_table.process_packet(
        sdn::ByteView(make_tcp_packet(address(0x0a000063U),
                                       address(0xc633640aU), syn)),
        sdn::PacketDirection::FromExternal, out);
    CHECK(result.status == sdn::Status::Ok);
    CHECK(read_be16(out, 20U) == 32000U);
    CHECK(read_be16(out, 22U) == 80U);
    CHECK(out[16U] == 10U && out[17U] == 0U && out[18U] == 0U &&
          out[19U] == 5U);
    CHECK(transport_checksum_ok(out, 0U, 6U));
    const std::uint64_t id = result.connection_id;

    TcpSpec syn_ack;
    syn_ack.source_port = 80U;
    syn_ack.destination_port = 32000U;
    syn_ack.sequence = 700U;
    syn_ack.acknowledgement = 501U;
    syn_ack.flags = 0x12U;
    result = dnat_table.process_packet(
        sdn::ByteView(make_tcp_packet(address(0x0a000005U),
                                       address(0x0a000063U), syn_ack)),
        sdn::PacketDirection::FromInternal, out);
    CHECK(result.status == sdn::Status::Ok);
    CHECK(read_be16(out, 20U) == 8080U);
    CHECK(out[12U] == 198U && out[13U] == 51U && out[14U] == 100U &&
          out[15U] == 10U);
    CHECK(transport_checksum_ok(out, 0U, 6U));

    TcpSpec ack;
    ack.source_port = 32000U;
    ack.destination_port = 8080U;
    ack.sequence = 501U;
    ack.acknowledgement = 701U;
    ack.flags = 0x10U;
    result = dnat_table.process_packet(
        sdn::ByteView(make_tcp_packet(address(0x0a000063U),
                                       address(0xc633640aU), ack)),
        sdn::PacketDirection::FromExternal, out);
    CHECK(result.status == sdn::Status::Ok);
    CHECK(result.state == sdn::TcpState::Established);
    CHECK(dnat_table.entry(id)->internal_initiator == false);
}

void test_icmp_frag_needed_related() {
    sdn::ConntrackTable table(snat_config());
    const sdn::Ipv4Address client = address(0x0a000002U);
    const sdn::Ipv4Address server = address(0x08080808U);
    std::vector<std::uint8_t> out;

    TcpSpec syn;
    syn.source_port = 8088U;
    syn.destination_port = 443U;
    syn.sequence = 3000U;
    syn.flags = 0x02U;
    sdn::ProcessResult result = table.process_packet(
        sdn::ByteView(make_tcp_packet(client, server, syn)),
        sdn::PacketDirection::FromInternal, out);
    CHECK(result.status == sdn::Status::Ok);
    const std::uint64_t id = result.connection_id;
    CHECK(table.entry(id)->translated_local_endpoint.port == 40000U);

    TcpSpec original;
    original.source_port = 40000U;
    original.destination_port = 443U;
    original.sequence = 3001U;
    original.acknowledgement = 0U;
    original.flags = 0x18U;
    original.payload.assign(120U, 0x5aU);
    const std::vector<std::uint8_t> quoted = make_tcp_packet(
        address(0xcb007105U), server, original);
    const std::vector<std::uint8_t> icmp = make_icmp_error(
        3U, 4U, address(0xc0000201U), address(0xcb007105U), quoted);

    result = table.process_packet(sdn::ByteView(icmp),
                                  sdn::PacketDirection::FromExternal, out);
    CHECK(result.status == sdn::Status::Ok);
    CHECK(result.related);
    CHECK(result.translated);
    CHECK(result.connection_id == id);
    CHECK(table.entry(id)->related_icmp_seen);
    CHECK(ipv4_checksum_ok(out, 0U));

    const std::size_t outer_header =
        static_cast<std::size_t>(out[0U] & 0x0fU) * 4U;
    const std::size_t inner_offset = outer_header + 8U;
    CHECK(read_be16(out, outer_header + 6U) == 1400U);
    CHECK(sdn::internet_checksum(
              sdn::ByteView(out.data() + outer_header,
                            static_cast<std::size_t>(
                                read_be16(out, 2U)) -
                                outer_header)) == 0U);
    CHECK(out[16U] == 10U && out[17U] == 0U && out[18U] == 0U &&
          out[19U] == 2U);
    CHECK(out[inner_offset + 12U] == 10U &&
          out[inner_offset + 13U] == 0U &&
          out[inner_offset + 14U] == 0U &&
          out[inner_offset + 15U] == 2U);
    CHECK(read_be16(out, inner_offset + 20U) == 8088U);
    CHECK(read_be16(out, inner_offset + 22U) == 443U);
    CHECK(ipv4_checksum_ok(out, inner_offset));
    CHECK(transport_checksum_ok(out, inner_offset, 6U));

    const std::vector<std::uint8_t> time_exceeded =
        make_icmp_error(11U, 0U, address(0xc0000201U),
                        address(0xcb007105U), quoted);
    result = table.process_packet(sdn::ByteView(time_exceeded),
                                  sdn::PacketDirection::FromExternal, out);
    CHECK(result.status == sdn::Status::Ok);
    CHECK(result.related);
    CHECK(ipv4_checksum_ok(out, 0U));
    CHECK(transport_checksum_ok(out, inner_offset, 6U));

    std::vector<std::uint8_t> partial_quote = quoted;
    partial_quote.resize(28U);
    const std::vector<std::uint8_t> partial_error =
        make_icmp_error(3U, 4U, address(0xc0000201U),
                        address(0xcb007105U), partial_quote);
    result = table.process_packet(sdn::ByteView(partial_error),
                                  sdn::PacketDirection::FromExternal, out);
    CHECK(result.status == sdn::Status::Ok);
    CHECK(result.related);
    CHECK(read_be16(out, inner_offset + 20U) == 8088U);
    CHECK(read_be16(out, inner_offset + 22U) == 443U);
    CHECK(ipv4_checksum_ok(out, inner_offset));
    CHECK(sdn::internet_checksum(
              sdn::ByteView(out.data() + outer_header,
                            static_cast<std::size_t>(
                                read_be16(out, 2U)) -
                                outer_header)) == 0U);
}

void test_timeouts_and_capacity() {
    sdn::ConntrackConfig config = snat_config();
    config.max_connections = 1U;
    config.tcp_syn_timeout_ms = 1000U;
    config.tcp_established_timeout_ms = 5000U;
    config.tcp_fin_wait_timeout_ms = 2000U;
    config.tcp_time_wait_timeout_ms = 1000U;
    config.tcp_closed_timeout_ms = 500U;
    sdn::ConntrackTable table(config);
    table.set_time(10000U);

    const sdn::Ipv4Address client = address(0x0a000002U);
    const sdn::Ipv4Address server = address(0x08080808U);
    std::vector<std::uint8_t> out;

    TcpSpec syn;
    syn.source_port = 9000U;
    syn.destination_port = 443U;
    syn.sequence = 100U;
    syn.flags = 0x02U;
    sdn::ProcessResult result = table.process_packet(
        sdn::ByteView(make_tcp_packet(client, server, syn)),
        sdn::PacketDirection::FromInternal, out);
    CHECK(result.status == sdn::Status::Ok);
    const std::uint64_t id = result.connection_id;

    TcpSpec other = syn;
    other.source_port = 9001U;
    result = table.process_packet(
        sdn::ByteView(make_tcp_packet(client, server, other)),
        sdn::PacketDirection::FromInternal, out);
    CHECK(result.status == sdn::Status::CapacityExceeded);
    CHECK(table.size() == 1U);

    table.advance_time(1001U);
    CHECK(table.expire() == 1U);
    CHECK(table.size() == 0U);

    result = table.process_packet(
        sdn::ByteView(make_tcp_packet(client, server, syn)),
        sdn::PacketDirection::FromInternal, out);
    CHECK(result.status == sdn::Status::Ok);
    const std::uint64_t second_id = result.connection_id;

    TcpSpec syn_ack;
    syn_ack.source_port = 443U;
    syn_ack.destination_port = 40000U;
    syn_ack.sequence = 500U;
    syn_ack.acknowledgement = 101U;
    syn_ack.flags = 0x12U;
    CHECK(table.process_packet(
              sdn::ByteView(make_tcp_packet(server, address(0xcb007105U),
                                             syn_ack)),
              sdn::PacketDirection::FromExternal, out)
              .status == sdn::Status::Ok);

    TcpSpec ack;
    ack.source_port = 9000U;
    ack.destination_port = 443U;
    ack.sequence = 101U;
    ack.acknowledgement = 501U;
    ack.flags = 0x10U;
    CHECK(table.process_packet(
              sdn::ByteView(make_tcp_packet(client, server, ack)),
              sdn::PacketDirection::FromInternal, out)
              .status == sdn::Status::Ok);
    CHECK(table.entry(second_id)->state == sdn::TcpState::Established);

    TcpSpec fin_client = ack;
    fin_client.flags = 0x11U;
    CHECK(table.process_packet(
              sdn::ByteView(make_tcp_packet(client, server, fin_client)),
              sdn::PacketDirection::FromInternal, out)
              .status == sdn::Status::Ok);
    CHECK(table.entry(second_id)->state == sdn::TcpState::FinWait);

    TcpSpec fin_server;
    fin_server.source_port = 443U;
    fin_server.destination_port = 40000U;
    fin_server.sequence = 501U;
    fin_server.acknowledgement = 102U;
    fin_server.flags = 0x11U;
    CHECK(table.process_packet(
              sdn::ByteView(make_tcp_packet(server, address(0xcb007105U),
                                             fin_server)),
              sdn::PacketDirection::FromExternal, out)
              .status == sdn::Status::Ok);
    CHECK(table.entry(second_id)->state == sdn::TcpState::TimeWait);

    table.advance_time(1001U);
    CHECK(table.expire() == 0U);
    CHECK(table.entry(second_id)->state == sdn::TcpState::Closed);
    table.advance_time(501U);
    CHECK(table.expire() == 1U);
    CHECK(!table.entry(second_id).has_value());

    (void)id;
}

}  // namespace

int main() {
    test_geneve();
    test_tcp_nat_window_and_port_pool();
    test_sequence_wraparound();
    test_ws_negotiation_and_closed_reuse();
    test_udp_and_dnat();
    test_icmp_frag_needed_related();
    test_timeouts_and_capacity();

    if (g_failures != 0) {
        std::cerr << g_failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "all dataplane tests passed\n";
    return 0;
}
