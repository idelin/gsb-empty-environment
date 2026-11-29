#include "conntrack/conntrack.hpp"

#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>

namespace {

int failures = 0;

void check(bool condition, const char* expression, const char* file, int line)
{
    if (!condition) {
        std::cerr << file << ":" << line << ": check failed: " << expression << '\n';
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __FILE__, __LINE__)

conntrack::IpAddress ip(const char* text)
{
    const std::optional<conntrack::IpAddress> parsed = conntrack::IpAddress::parse(text);
    if (!parsed.has_value()) {
        std::cerr << "invalid test address: " << text << '\n';
        ++failures;
        return conntrack::IpAddress::ipv4(0, 0, 0, 0);
    }
    return *parsed;
}

conntrack::Endpoint endpoint(const char* address, std::uint16_t port)
{
    conntrack::Endpoint value;
    value.address = ip(address);
    value.port = port;
    return value;
}

conntrack::FiveTuple tcp_tuple(const char* source,
                               std::uint16_t source_port,
                               const char* destination,
                               std::uint16_t destination_port)
{
    conntrack::FiveTuple tuple;
    tuple.source = endpoint(source, source_port);
    tuple.destination = endpoint(destination, destination_port);
    tuple.protocol = conntrack::TransportProtocol::TCP;
    return tuple;
}

conntrack::FiveTuple udp_tuple(const char* source,
                               std::uint16_t source_port,
                               const char* destination,
                               std::uint16_t destination_port)
{
    conntrack::FiveTuple tuple = tcp_tuple(source, source_port, destination, destination_port);
    tuple.protocol = conntrack::TransportProtocol::UDP;
    return tuple;
}

conntrack::Packet packet(const conntrack::FiveTuple& tuple,
                         std::uint8_t flags,
                         std::uint32_t sequence,
                         std::uint32_t acknowledgment,
                         std::uint16_t window,
                         std::uint32_t payload_length = 0)
{
    conntrack::Packet value;
    value.tuple = tuple;
    value.tcp_flags = flags;
    value.sequence = sequence;
    value.acknowledgment = acknowledgment;
    value.window = window;
    value.payload_length = payload_length;
    return value;
}

struct Handshake {
    std::uint64_t connection_id = 0;
    conntrack::FiveTuple original{};
    conntrack::FiveTuple reply{};
    std::uint32_t client_isn = 0;
    std::uint32_t server_isn = 0;
    std::uint32_t client_next = 0;
    std::uint32_t server_next = 0;
};

Handshake establish(conntrack::ConntrackTable& table,
                    const conntrack::FiveTuple& original,
                    std::uint32_t client_isn,
                    std::uint32_t server_isn,
                    std::uint16_t client_window,
                    std::uint16_t server_window,
                    conntrack::NatRule nat_rule,
                    std::uint64_t now_ms = 0,
                    bool client_scale = false,
                    std::uint8_t client_scale_value = 0,
                    bool server_scale = false,
                    std::uint8_t server_scale_value = 0)
{
    Handshake result;
    result.original = original;
    result.reply = original.reverse();
    result.client_isn = client_isn;
    result.server_isn = server_isn;
    result.client_next = client_isn + 1U;
    result.server_next = server_isn + 1U;

    conntrack::Packet syn = packet(original, conntrack::tcp_flag::SYN, client_isn, 0, client_window);
    syn.tcp_options.has_window_scale = client_scale;
    syn.tcp_options.window_scale = client_scale_value;
    const conntrack::ProcessResult first = table.process(syn, now_ms, nat_rule);
    CHECK(first.created);
    CHECK(first.accepted);
    result.connection_id = first.connection_id;

    conntrack::Packet syn_ack = packet(result.reply,
                                       static_cast<std::uint8_t>(conntrack::tcp_flag::SYN
                                                                 | conntrack::tcp_flag::ACK),
                                       server_isn,
                                       client_isn + 1U,
                                       server_window);
    syn_ack.tcp_options.has_window_scale = server_scale;
    syn_ack.tcp_options.window_scale = server_scale_value;
    const conntrack::ProcessResult second = table.process(syn_ack, now_ms);
    CHECK(second.accepted);
    CHECK(!second.created);
    CHECK(second.connection_id == result.connection_id);

    conntrack::Packet ack = packet(original,
                                   conntrack::tcp_flag::ACK,
                                   client_isn + 1U,
                                   server_isn + 1U,
                                   client_window);
    const conntrack::ProcessResult third = table.process(ack, now_ms);
    CHECK(third.accepted);
    CHECK(third.connection_id == result.connection_id);
    const conntrack::Connection* connection = table.find(result.connection_id);
    CHECK(connection != nullptr);
    if (connection != nullptr) {
        CHECK(connection->tcp_state() == conntrack::TcpState::ESTABLISHED);
    }
    return result;
}

void close_to_time_wait(conntrack::ConntrackTable& table,
                        const Handshake& handshake,
                        std::uint64_t now_ms)
{
    conntrack::Packet fin = packet(handshake.original,
                                   static_cast<std::uint8_t>(conntrack::tcp_flag::FIN
                                                             | conntrack::tcp_flag::ACK),
                                   handshake.client_next,
                                   handshake.server_next,
                                   65535);
    const conntrack::ProcessResult first = table.process(fin, now_ms);
    CHECK(first.accepted);

    conntrack::Packet ack = packet(handshake.reply,
                                   conntrack::tcp_flag::ACK,
                                   handshake.server_next,
                                   handshake.client_next + 1U,
                                   65535);
    const conntrack::ProcessResult second = table.process(ack, now_ms);
    CHECK(second.accepted);

    conntrack::Packet peer_fin = packet(handshake.reply,
                                        static_cast<std::uint8_t>(conntrack::tcp_flag::FIN
                                                                  | conntrack::tcp_flag::ACK),
                                        handshake.server_next,
                                        handshake.client_next + 1U,
                                        65535);
    const conntrack::ProcessResult third = table.process(peer_fin, now_ms);
    CHECK(third.accepted);
    const conntrack::Connection* connection = table.find(handshake.connection_id);
    CHECK(connection != nullptr);
    if (connection != nullptr) {
        CHECK(connection->tcp_state() == conntrack::TcpState::TIME_WAIT);
    }
}

void test_address_and_tuple_basics()
{
    CHECK(ip("192.0.2.1").to_string() == "192.0.2.1");
    CHECK(ip("2001:db8::1").to_string() == "2001:db8::1");
    CHECK(ip("::1").to_string() == "::1");
    CHECK(ip("::ffff:192.0.2.128") == ip("::ffff:c000:280"));
    CHECK(!conntrack::IpAddress::parse("999.1.1.1").has_value());
    CHECK(!conntrack::IpAddress::parse("2001::db8::1").has_value());

    const conntrack::FiveTuple v6 = tcp_tuple("2001:db8::2", 443, "2001:db8::9", 49152);
    const conntrack::FiveTuple reversed = v6.reverse();
    CHECK(reversed.source == v6.destination);
    CHECK(reversed.destination == v6.source);
}

void test_snat_port_collision_and_bidirectional_rewrite()
{
    conntrack::Config config;
    config.max_connections = 32;
    conntrack::ConntrackTable table(config);

    const conntrack::NatRule snat =
        conntrack::NatRule::snat(ip("203.0.113.10"), conntrack::PortRange{40000, 40010});
    const conntrack::FiveTuple first_flow = tcp_tuple("192.168.1.10", 40000, "198.51.100.20", 443);
    const conntrack::FiveTuple second_flow = tcp_tuple("192.168.1.11", 40000, "198.51.100.20", 443);
    const conntrack::FiveTuple third_flow = tcp_tuple("192.168.1.12", 40000, "198.51.100.20", 443);
    const conntrack::FiveTuple fourth_flow = tcp_tuple("192.168.1.13", 40000, "198.51.100.20", 443);

    const Handshake first = establish(table, first_flow, 1000, 5000, 65535, 65535, snat, 0);
    const conntrack::Connection* first_connection = table.find(first.connection_id);
    CHECK(first_connection != nullptr);
    if (first_connection != nullptr) {
        CHECK(first_connection->translated_original_tuple().source
              == endpoint("203.0.113.10", 40000));
    }

    const conntrack::ProcessResult second_result =
        table.process(packet(second_flow, conntrack::tcp_flag::SYN, 2000, 0, 65535), 1, snat);
    const conntrack::ProcessResult third_result =
        table.process(packet(third_flow, conntrack::tcp_flag::SYN, 3000, 0, 65535), 2, snat);
    const conntrack::ProcessResult fourth_result =
        table.process(packet(fourth_flow, conntrack::tcp_flag::SYN, 4000, 0, 65535), 3, snat);
    CHECK(second_result.created);
    CHECK(third_result.created);
    CHECK(fourth_result.created);
    CHECK(second_result.translated.tuple.source == endpoint("203.0.113.10", 40001));
    CHECK(third_result.translated.tuple.source == endpoint("203.0.113.10", 40002));
    CHECK(fourth_result.translated.tuple.source == endpoint("203.0.113.10", 40003));
    CHECK(table.stats().port_collisions >= 3U);

    conntrack::Packet reply_data = packet(
        conntrack::FiveTuple{endpoint("198.51.100.20", 443),
                             endpoint("203.0.113.10", 40001),
                             conntrack::TransportProtocol::TCP},
        static_cast<std::uint8_t>(conntrack::tcp_flag::ACK | conntrack::tcp_flag::PSH),
        5001,
        1001,
        65535,
        10);
    const conntrack::ProcessResult reply_result = table.process(reply_data, 4);
    CHECK(reply_result.accepted);
    CHECK(reply_result.direction == conntrack::Direction::REPLY);
    CHECK(reply_result.translated.tuple.source == endpoint("198.51.100.20", 443));
    CHECK(reply_result.translated.tuple.destination == endpoint("192.168.1.11", 40000));

    CHECK(table.destroy(first.connection_id));
    const conntrack::ProcessResult reused =
        table.process(packet(first_flow, conntrack::tcp_flag::SYN, 9000, 0, 65535), 5, snat);
    CHECK(reused.created);
    CHECK(reused.translated.tuple.source == endpoint("203.0.113.10", 40000));
}

void test_dnat_bidirectional_rewrite()
{
    conntrack::ConntrackTable table;
    const conntrack::NatRule dnat =
        conntrack::NatRule::dnat(ip("10.0.0.8"), conntrack::PortRange{8080, 8080});
    const conntrack::FiveTuple flow = tcp_tuple("198.51.100.44", 50000, "203.0.113.80", 80);
    const Handshake handshake = establish(table, flow, 777, 888, 65535, 65535, dnat, 0);

    const conntrack::Connection* connection = table.find(handshake.connection_id);
    CHECK(connection != nullptr);
    if (connection != nullptr) {
        CHECK(connection->translated_original_tuple().destination == endpoint("10.0.0.8", 8080));
        CHECK((connection->reply_tuple()
               == conntrack::FiveTuple{endpoint("10.0.0.8", 8080),
                                       endpoint("198.51.100.44", 50000),
                                       conntrack::TransportProtocol::TCP}));
    }

    conntrack::Packet reply = packet(
        conntrack::FiveTuple{endpoint("10.0.0.8", 8080),
                             endpoint("198.51.100.44", 50000),
                             conntrack::TransportProtocol::TCP},
        static_cast<std::uint8_t>(conntrack::tcp_flag::ACK | conntrack::tcp_flag::PSH),
        889,
        778,
        65535,
        32);
    const conntrack::ProcessResult result = table.process(reply, 1);
    CHECK(result.accepted);
    CHECK(result.direction == conntrack::Direction::REPLY);
    CHECK(result.translated.tuple.source == endpoint("203.0.113.80", 80));
    CHECK(result.translated.tuple.destination == endpoint("198.51.100.44", 50000));
}

void test_tcp_sequence_wrap_and_window_scale()
{
    conntrack::ConntrackTable table;
    const conntrack::FiveTuple flow = tcp_tuple("192.0.2.10", 32000, "192.0.2.20", 443);
    const Handshake handshake =
        establish(table, flow, 0xFFFFFFF0U, 100, 65535, 65535, conntrack::NatRule{}, 0, true, 3, true, 2);

    conntrack::Connection* connection = table.find(handshake.connection_id);
    CHECK(connection != nullptr);
    if (connection == nullptr) {
        return;
    }
    CHECK(connection->tcp_direction(conntrack::Direction::ORIGINAL).wscale_seen);
    CHECK(connection->tcp_direction(conntrack::Direction::ORIGINAL).wscale == 3U);
    CHECK(connection->tcp_direction(conntrack::Direction::REPLY).wscale_seen);
    CHECK(connection->tcp_direction(conntrack::Direction::REPLY).wscale == 2U);

    conntrack::Packet data = packet(flow,
                                    static_cast<std::uint8_t>(conntrack::tcp_flag::ACK
                                                              | conntrack::tcp_flag::PSH),
                                    0xFFFFFFF1U,
                                    handshake.server_next,
                                    65535,
                                    32);
    const conntrack::ProcessResult wrapped = table.process(data, 1);
    CHECK(wrapped.accepted);
    connection = table.find(handshake.connection_id);
    CHECK(connection != nullptr);
    if (connection != nullptr) {
        CHECK(connection->tcp_direction(conntrack::Direction::ORIGINAL).rcv_nxt == 0x00000011U);
        CHECK(connection->tcp_direction(conntrack::Direction::ORIGINAL).td_end == 0x00000011U);
    }

    conntrack::Packet outside = packet(flow,
                                       static_cast<std::uint8_t>(conntrack::tcp_flag::ACK
                                                                 | conntrack::tcp_flag::PSH),
                                       0x00000011U + (65535U << 2U),
                                       handshake.server_next,
                                       65535,
                                       1);
    const conntrack::ProcessResult rejected = table.process(outside, 2);
    CHECK(!rejected.accepted);
    CHECK(rejected.reason == conntrack::Reason::OUT_OF_WINDOW);

    conntrack::Packet stray_option = packet(flow,
                                            conntrack::tcp_flag::ACK,
                                            0x00000011U,
                                            handshake.server_next,
                                            65535);
    stray_option.tcp_options.has_window_scale = true;
    stray_option.tcp_options.window_scale = 14;
    CHECK(table.process(stray_option, 3).accepted);
    connection = table.find(handshake.connection_id);
    CHECK(connection != nullptr);
    if (connection != nullptr) {
        CHECK(connection->tcp_direction(conntrack::Direction::ORIGINAL).wscale == 3U);
    }
}

void test_blind_reset_rejection()
{
    conntrack::ConntrackTable table;
    const conntrack::FiveTuple flow = tcp_tuple("192.0.2.30", 21000, "192.0.2.40", 22);
    const Handshake handshake = establish(table, flow, 5000, 9000, 65535, 65535, conntrack::NatRule{});

    conntrack::Connection* connection = table.find(handshake.connection_id);
    CHECK(connection != nullptr);
    if (connection == nullptr) {
        return;
    }
    const std::uint32_t expected = connection->tcp_direction(conntrack::Direction::ORIGINAL).rcv_nxt;

    conntrack::Packet blind = packet(flow,
                                     static_cast<std::uint8_t>(conntrack::tcp_flag::RST
                                                               | conntrack::tcp_flag::ACK),
                                     expected + 1U,
                                     handshake.server_next,
                                     65535);
    const conntrack::ProcessResult rejected = table.process(blind, 1);
    CHECK(!rejected.accepted);
    CHECK(rejected.reset_rejected);
    CHECK(rejected.reason == conntrack::Reason::BLIND_RESET);
    connection = table.find(handshake.connection_id);
    CHECK(connection != nullptr);
    if (connection != nullptr) {
        CHECK(connection->tcp_state() == conntrack::TcpState::ESTABLISHED);
    }
    CHECK(table.stats().blind_resets == 1U);

    conntrack::Packet reset = packet(flow,
                                     static_cast<std::uint8_t>(conntrack::tcp_flag::RST
                                                               | conntrack::tcp_flag::ACK),
                                     expected,
                                     handshake.server_next,
                                     65535);
    const conntrack::ProcessResult accepted = table.process(reset, 2);
    CHECK(accepted.accepted);
    CHECK(accepted.connection_closed);
    connection = table.find(handshake.connection_id);
    CHECK(connection != nullptr);
    if (connection != nullptr) {
        CHECK(connection->tcp_state() == conntrack::TcpState::CLOSED);
    }
}

void test_zero_window_probe()
{
    conntrack::ConntrackTable table;
    const conntrack::FiveTuple flow = tcp_tuple("192.0.2.31", 22000, "192.0.2.41", 22);
    const Handshake handshake =
        establish(table, flow, 6000, 7000, 65535, 0, conntrack::NatRule{});

    conntrack::Packet invalid =
        packet(flow, conntrack::tcp_flag::ACK, handshake.client_next, handshake.server_next, 65535, 1);
    const conntrack::ProcessResult rejected = table.process(invalid, 1);
    CHECK(!rejected.accepted);
    CHECK(rejected.reason == conntrack::Reason::OUT_OF_WINDOW);

    conntrack::Packet probe = packet(flow,
                                     conntrack::tcp_flag::ACK,
                                     handshake.client_next - 1U,
                                     handshake.server_next,
                                     65535,
                                     1);
    const conntrack::ProcessResult accepted = table.process(probe, 2);
    CHECK(accepted.accepted);
    const conntrack::Connection* connection = table.find(handshake.connection_id);
    CHECK(connection != nullptr);
    if (connection != nullptr) {
        CHECK(connection->tcp_direction(conntrack::Direction::ORIGINAL).rcv_nxt
              == handshake.client_next);
    }
}

void test_simultaneous_open()
{
    conntrack::ConntrackTable table;
    const conntrack::FiveTuple flow = tcp_tuple("192.0.2.50", 12345, "192.0.2.60", 23456);
    const conntrack::ProcessResult first =
        table.process(packet(flow, conntrack::tcp_flag::SYN, 500, 0, 65535), 0);
    CHECK(first.created);
    CHECK(first.accepted);

    const conntrack::FiveTuple reverse = flow.reverse();
    const conntrack::ProcessResult second =
        table.process(packet(reverse, conntrack::tcp_flag::SYN, 900, 0, 65535), 1);
    CHECK(second.accepted);
    CHECK(second.direction == conntrack::Direction::REPLY);
    const conntrack::Connection* connection = table.find(first.connection_id);
    CHECK(connection != nullptr);
    if (connection != nullptr) {
        CHECK(connection->tcp_state() == conntrack::TcpState::SYN_RECV);
    }

    const conntrack::ProcessResult third =
        table.process(packet(flow, conntrack::tcp_flag::ACK, 501, 901, 65535), 2);
    CHECK(third.accepted);
    connection = table.find(first.connection_id);
    CHECK(connection != nullptr);
    if (connection != nullptr) {
        CHECK(connection->tcp_state() == conntrack::TcpState::ESTABLISHED);
    }
}

void test_half_close_and_time_wait()
{
    conntrack::ConntrackTable table;
    const conntrack::FiveTuple flow = tcp_tuple("192.0.2.70", 33333, "192.0.2.80", 80);
    const Handshake handshake = establish(table, flow, 100, 200, 65535, 65535, conntrack::NatRule{});

    conntrack::Packet fin = packet(flow,
                                   static_cast<std::uint8_t>(conntrack::tcp_flag::FIN
                                                             | conntrack::tcp_flag::ACK),
                                   handshake.client_next,
                                   handshake.server_next,
                                   65535);
    CHECK(table.process(fin, 1).accepted);
    const conntrack::Connection* connection = table.find(handshake.connection_id);
    CHECK(connection != nullptr);
    if (connection != nullptr) {
        CHECK(connection->tcp_state() == conntrack::TcpState::FIN_WAIT_1);
    }

    conntrack::Packet ack = packet(handshake.reply,
                                   conntrack::tcp_flag::ACK,
                                   handshake.server_next,
                                   handshake.client_next + 1U,
                                   65535);
    CHECK(table.process(ack, 2).accepted);
    connection = table.find(handshake.connection_id);
    CHECK(connection != nullptr);
    if (connection != nullptr) {
        CHECK(connection->tcp_state() == conntrack::TcpState::FIN_WAIT_2);
    }

    conntrack::Packet peer_fin = packet(handshake.reply,
                                        static_cast<std::uint8_t>(conntrack::tcp_flag::FIN
                                                                  | conntrack::tcp_flag::ACK),
                                        handshake.server_next,
                                        handshake.client_next + 1U,
                                        65535);
    CHECK(table.process(peer_fin, 3).accepted);
    connection = table.find(handshake.connection_id);
    CHECK(connection != nullptr);
    if (connection != nullptr) {
        CHECK(connection->tcp_state() == conntrack::TcpState::TIME_WAIT);
    }
}

void test_state_timeouts()
{
    conntrack::Config config;
    config.timeouts.udp_unreplied_ms = 100;
    config.timeouts.udp_replied_ms = 500;
    config.timeouts.syn_sent_ms = 50;
    conntrack::ConntrackTable table(config);

    const conntrack::FiveTuple udp_flow = udp_tuple("192.0.2.90", 5353, "192.0.2.91", 53);
    conntrack::Packet query;
    query.tuple = udp_flow;
    const conntrack::ProcessResult udp = table.process(query, 0);
    CHECK(udp.created);
    CHECK(table.expire(99) == 0U);
    CHECK(table.size() == 1U);
    CHECK(table.expire(100) == 1U);
    CHECK(table.size() == 0U);

    const conntrack::FiveTuple tcp_flow = tcp_tuple("192.0.2.92", 4444, "192.0.2.93", 443);
    const conntrack::ProcessResult syn =
        table.process(packet(tcp_flow, conntrack::tcp_flag::SYN, 1, 0, 65535), 200);
    CHECK(syn.created);
    CHECK(table.expire(249) == 0U);
    CHECK(table.expire(250) == 1U);
}

void test_half_close_timeout_switch()
{
    conntrack::Config config;
    config.timeouts.established_ms = 1000;
    config.timeouts.fin_wait_ms = 100;
    config.timeouts.close_wait_ms = 200;
    config.timeouts.time_wait_ms = 300;
    conntrack::ConntrackTable table(config);

    const conntrack::FiveTuple flow = tcp_tuple("192.0.2.94", 45000, "192.0.2.95", 443);
    const Handshake handshake = establish(table, flow, 1000, 2000, 65535, 65535, conntrack::NatRule{}, 0);

    conntrack::Packet peer_fin = packet(handshake.reply,
                                        static_cast<std::uint8_t>(conntrack::tcp_flag::FIN
                                                                  | conntrack::tcp_flag::ACK),
                                        handshake.server_next,
                                        handshake.client_next,
                                        65535);
    CHECK(table.process(peer_fin, 10).accepted);
    conntrack::Connection* connection = table.find(handshake.connection_id);
    CHECK(connection != nullptr);
    if (connection != nullptr) {
        CHECK(connection->tcp_state() == conntrack::TcpState::CLOSE_WAIT);
        CHECK(connection->expires_at_ms() == 210U);
    }

    conntrack::Packet local_fin = packet(flow,
                                         static_cast<std::uint8_t>(conntrack::tcp_flag::FIN
                                                                   | conntrack::tcp_flag::ACK),
                                         handshake.client_next,
                                         handshake.server_next + 1U,
                                         65535);
    CHECK(table.process(local_fin, 20).accepted);
    connection = table.find(handshake.connection_id);
    CHECK(connection != nullptr);
    if (connection != nullptr) {
        CHECK(connection->tcp_state() == conntrack::TcpState::LAST_ACK);
        CHECK(connection->expires_at_ms() == 120U);
    }

    conntrack::Packet final_ack = packet(handshake.reply,
                                         conntrack::tcp_flag::ACK,
                                         handshake.server_next + 1U,
                                         handshake.client_next + 1U,
                                         65535);
    CHECK(table.process(final_ack, 30).accepted);
    connection = table.find(handshake.connection_id);
    CHECK(connection != nullptr);
    if (connection != nullptr) {
        CHECK(connection->tcp_state() == conntrack::TcpState::TIME_WAIT);
        CHECK(connection->expires_at_ms() == 330U);
    }
    CHECK(table.expire(329) == 0U);
    CHECK(table.expire(330) == 1U);
    CHECK(table.find(handshake.connection_id) == nullptr);
}

void test_expectations()
{
    conntrack::Config config;
    config.max_connections = 8;
    conntrack::ConntrackTable table(config);

    const conntrack::FiveTuple master_flow = udp_tuple("192.0.2.100", 4000, "192.0.2.101", 69);
    conntrack::Packet master_packet;
    master_packet.tuple = master_flow;
    const conntrack::ProcessResult master = table.process(master_packet, 0);
    CHECK(master.created);

    const conntrack::FiveTuple child_flow = tcp_tuple("192.0.2.100", 50000, "192.0.2.101", 20);
    conntrack::ExpectationRequest request;
    request.pattern.tuple = child_flow;
    request.nat_rule = conntrack::NatRule::snat(ip("203.0.113.100"),
                                                conntrack::PortRange{45000, 45010});
    request.ttl_ms = 1000;
    request.single_use = true;

    const std::optional<std::uint64_t> expectation_id =
        table.add_expectation(master.connection_id, request, 10);
    CHECK(expectation_id.has_value());
    CHECK(table.expectation_count() == 1U);

    const conntrack::ProcessResult child =
        table.process(packet(child_flow, conntrack::tcp_flag::SYN, 123, 0, 65535), 20);
    CHECK(child.created);
    CHECK(child.reason == conntrack::Reason::MATCHED_EXPECTATION);
    CHECK(table.expectation_count() == 0U);
    const conntrack::Connection* child_connection = table.find(child.connection_id);
    CHECK(child_connection != nullptr);
    if (child_connection != nullptr) {
        CHECK(child_connection->master_connection_id() == master.connection_id);
        CHECK(child_connection->translated_original_tuple().source
              == endpoint("203.0.113.100", 45000));
    }

    conntrack::ExpectationRequest expiring;
    expiring.pattern.tuple = tcp_tuple("192.0.2.100", 50001, "192.0.2.101", 21);
    expiring.ttl_ms = 10;
    const std::optional<std::uint64_t> expiring_id =
        table.add_expectation(master.connection_id, expiring, 30);
    CHECK(expiring_id.has_value());
    CHECK(table.expire(39) == 0U);
    CHECK(table.expectation_count() == 1U);
    CHECK(table.expire(40) == 1U);
    CHECK(table.expectation_count() == 0U);

    conntrack::ExpectationRequest wildcard = expiring;
    wildcard.pattern.tuple = tcp_tuple("192.0.2.100", 1, "192.0.2.101", 1);
    wildcard.pattern.wildcard_source_port = true;
    wildcard.pattern.wildcard_destination_port = true;
    wildcard.ttl_ms = 100;
    CHECK(table.add_expectation(master.connection_id, wildcard, 50).has_value());
    const conntrack::ProcessResult wildcard_child =
        table.process(packet(tcp_tuple("192.0.2.100", 61000, "192.0.2.101", 22),
                             conntrack::tcp_flag::SYN,
                             999,
                             0,
                             65535),
                      60);
    CHECK(wildcard_child.created);
    CHECK(wildcard_child.reason == conntrack::Reason::MATCHED_EXPECTATION);
}

void test_early_drop_protects_established()
{
    conntrack::Config config;
    config.max_connections = 2;
    config.eviction_policy = conntrack::EvictionPolicy::LRU;
    conntrack::ConntrackTable table(config);

    const conntrack::FiveTuple established_flow =
        tcp_tuple("192.0.2.110", 12000, "192.0.2.120", 443);
    const Handshake established =
        establish(table, established_flow, 10, 20, 65535, 65535, conntrack::NatRule{}, 0);
    const conntrack::FiveTuple time_wait_flow =
        tcp_tuple("192.0.2.111", 13000, "192.0.2.121", 443);
    const Handshake time_wait =
        establish(table, time_wait_flow, 30, 40, 65535, 65535, conntrack::NatRule{}, 10);
    close_to_time_wait(table, time_wait, 20);
    CHECK(table.size() == 2U);

    const conntrack::FiveTuple udp_flow = udp_tuple("192.0.2.112", 14000, "192.0.2.122", 53);
    conntrack::Packet udp_packet;
    udp_packet.tuple = udp_flow;
    const conntrack::ProcessResult replacement = table.process(udp_packet, 30);
    CHECK(replacement.created);
    CHECK(replacement.early_drop);
    CHECK(replacement.evicted_connection_id == time_wait.connection_id);
    CHECK(table.find(established.connection_id) != nullptr);
    CHECK(table.find(time_wait.connection_id) == nullptr);

    CHECK(table.destroy(replacement.connection_id));
    const conntrack::FiveTuple syn_flow = tcp_tuple("192.0.2.113", 15000, "192.0.2.123", 443);
    const conntrack::ProcessResult syn =
        table.process(packet(syn_flow, conntrack::tcp_flag::SYN, 50, 0, 65535), 40);
    CHECK(syn.created);
    CHECK(table.size() == 2U);

    const conntrack::FiveTuple another_udp = udp_tuple("192.0.2.114", 16000, "192.0.2.124", 53);
    conntrack::Packet another_packet;
    another_packet.tuple = another_udp;
    const conntrack::ProcessResult evicted_syn = table.process(another_packet, 50);
    CHECK(evicted_syn.created);
    CHECK(evicted_syn.early_drop);
    CHECK(evicted_syn.evicted_connection_id == syn.connection_id);
    CHECK(table.find(established.connection_id) != nullptr);
}

void test_table_full_without_evictable_entries()
{
    conntrack::Config config;
    config.max_connections = 1;
    config.early_drop = true;
    conntrack::ConntrackTable table(config);

    const conntrack::FiveTuple flow = tcp_tuple("192.0.2.130", 17000, "192.0.2.140", 443);
    const Handshake handshake =
        establish(table, flow, 60, 70, 65535, 65535, conntrack::NatRule{}, 0);

    conntrack::Packet udp_packet;
    udp_packet.tuple = udp_tuple("192.0.2.131", 18000, "192.0.2.141", 53);
    const conntrack::ProcessResult result = table.process(udp_packet, 1);
    CHECK(!result.created);
    CHECK(!result.accepted);
    CHECK(result.reason == conntrack::Reason::TABLE_FULL);
    CHECK(table.size() == 1U);
    CHECK(table.find(handshake.connection_id) != nullptr);
    CHECK(table.stats().table_full_drops == 1U);
}

void test_early_drop_fifo_between_candidates()
{
    conntrack::Config config;
    config.max_connections = 3;
    config.eviction_policy = conntrack::EvictionPolicy::FIFO;
    conntrack::ConntrackTable table(config);

    const conntrack::FiveTuple established_flow =
        tcp_tuple("192.0.2.150", 19000, "192.0.2.160", 443);
    const Handshake established =
        establish(table, established_flow, 100, 200, 65535, 65535, conntrack::NatRule{}, 0);

    const conntrack::FiveTuple syn_flow = tcp_tuple("192.0.2.151", 19100, "192.0.2.161", 443);
    const conntrack::ProcessResult syn =
        table.process(packet(syn_flow, conntrack::tcp_flag::SYN, 300, 0, 65535), 1);
    CHECK(syn.created);

    const conntrack::FiveTuple time_wait_flow =
        tcp_tuple("192.0.2.152", 19200, "192.0.2.162", 443);
    const Handshake time_wait =
        establish(table, time_wait_flow, 400, 500, 65535, 65535, conntrack::NatRule{}, 2);
    close_to_time_wait(table, time_wait, 3);
    CHECK(table.size() == 3U);

    conntrack::Packet replacement;
    replacement.tuple = udp_tuple("192.0.2.153", 19300, "192.0.2.163", 53);
    const conntrack::ProcessResult first = table.process(replacement, 4);
    CHECK(first.created);
    CHECK(first.early_drop);
    CHECK(first.evicted_connection_id == syn.connection_id);
    CHECK(table.find(established.connection_id) != nullptr);
    CHECK(table.find(time_wait.connection_id) != nullptr);

    replacement.tuple = udp_tuple("192.0.2.154", 19400, "192.0.2.164", 53);
    const conntrack::ProcessResult second = table.process(replacement, 5);
    CHECK(second.created);
    CHECK(second.early_drop);
    CHECK(second.evicted_connection_id == time_wait.connection_id);
    CHECK(table.find(established.connection_id) != nullptr);
}

void test_udp_bidirectional_and_ipv6()
{
    conntrack::ConntrackTable table;
    const conntrack::NatRule snat =
        conntrack::NatRule::masquerade(ip("2001:db8:ffff::1"), conntrack::PortRange{60000, 60010});
    const conntrack::FiveTuple flow = udp_tuple("2001:db8:1::2", 60000, "2001:db8:2::9", 53);

    conntrack::Packet query;
    query.tuple = flow;
    const conntrack::ProcessResult created = table.process(query, 0, snat);
    CHECK(created.created);
    CHECK(created.translated.tuple.source == endpoint("2001:db8:ffff::1", 60000));

    conntrack::Packet response;
    response.tuple = conntrack::FiveTuple{endpoint("2001:db8:2::9", 53),
                                          endpoint("2001:db8:ffff::1", 60000),
                                          conntrack::TransportProtocol::UDP};
    const conntrack::ProcessResult reply = table.process(response, 1);
    CHECK(reply.accepted);
    CHECK(reply.direction == conntrack::Direction::REPLY);
    CHECK(reply.translated.tuple.destination == endpoint("2001:db8:1::2", 60000));
    const conntrack::Connection* connection = table.find(created.connection_id);
    CHECK(connection != nullptr);
    if (connection != nullptr) {
        CHECK(connection->udp_state() == conntrack::UdpState::REPLIED);
    }
}

} // namespace

int main()
{
    test_address_and_tuple_basics();
    test_snat_port_collision_and_bidirectional_rewrite();
    test_dnat_bidirectional_rewrite();
    test_tcp_sequence_wrap_and_window_scale();
    test_blind_reset_rejection();
    test_zero_window_probe();
    test_simultaneous_open();
    test_half_close_and_time_wait();
    test_state_timeouts();
    test_half_close_timeout_switch();
    test_expectations();
    test_early_drop_protects_established();
    test_table_full_without_evictable_entries();
    test_early_drop_fifo_between_candidates();
    test_udp_bidirectional_and_ipv6();

    if (failures != 0) {
        std::cerr << failures << " test check(s) failed\n";
        return 1;
    }
    std::cout << "all conntrack tests passed\n";
    return 0;
}
