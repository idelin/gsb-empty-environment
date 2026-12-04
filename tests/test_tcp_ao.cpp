#include "tcp_ao/tcp_ao.hpp"

#include <cctype>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tcp_ao;

namespace {

int g_check_count = 0;
int g_failure_count = 0;

#define TCP_AO_CHECK(condition)                                                                   \
    do {                                                                                          \
        ++g_check_count;                                                                          \
        if (!(condition)) {                                                                       \
            ++g_failure_count;                                                                    \
            std::cerr << "CHECK failed: " << __FILE__ << ':' << __LINE__ << " " #condition "\n";  \
        }                                                                                         \
    } while (0)

#define TCP_AO_CHECK_EQ(actual, expected)                                                        \
    do {                                                                                          \
        auto tcp_ao_actual = (actual);                                                           \
        auto tcp_ao_expected = (expected);                                                        \
        ++g_check_count;                                                                          \
        if (!(tcp_ao_actual == tcp_ao_expected)) {                                                \
            ++g_failure_count;                                                                    \
            std::cerr << "CHECK_EQ failed: " << __FILE__ << ':' << __LINE__ << " " #actual        \
                      << " != " #expected << '\n';                                               \
        }                                                                                         \
    } while (0)

using TestFunction = std::function<void()>;

struct TestCase {
    std::string name;
    TestFunction function;
};

std::vector<TestCase> g_tests;

struct TestRegistrar {
    TestRegistrar(const char* name, TestFunction function) {
        g_tests.push_back({name, std::move(function)});
    }
};

#define TCP_AO_TEST(name)                                                                         \
    static void name();                                                                           \
    static TestRegistrar registrar_##name(#name, name);                                           \
    static void name()

std::vector<uint8_t> from_hex(const std::string& text) {
    std::string digits;
    for (char c : text) {
        if (std::isxdigit(static_cast<unsigned char>(c))) {
            digits.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
    }
    std::vector<uint8_t> result;
    result.reserve(digits.size() / 2);
    for (std::size_t i = 0; i + 1 < digits.size(); i += 2) {
        const auto high = static_cast<uint8_t>(std::stoi(digits.substr(i, 1), nullptr, 16));
        const auto low = static_cast<uint8_t>(std::stoi(digits.substr(i + 1, 1), nullptr, 16));
        result.push_back(static_cast<uint8_t>((high << 4) | low));
    }
    return result;
}

std::vector<uint8_t> ascii_bytes(const std::string& text) {
    return std::vector<uint8_t>(text.begin(), text.end());
}

std::string hex_bytes(const std::vector<uint8_t>& bytes) {
    return to_hex(ByteView(bytes));
}

template <std::size_t N>
std::string hex_array(const std::array<uint8_t, N>& bytes) {
    return to_hex(ByteView(bytes));
}

std::array<uint8_t, 16> ipv6_address(const std::string& hex) {
    const std::vector<uint8_t> bytes = from_hex(hex);
    std::array<uint8_t, 16> result{};
    std::copy(bytes.begin(), bytes.end(), result.begin());
    return result;
}

void append_be16(std::vector<uint8_t>& output, uint16_t value) {
    output.push_back(static_cast<uint8_t>(value >> 8));
    output.push_back(static_cast<uint8_t>(value));
}

void append_be32(std::vector<uint8_t>& output, uint32_t value) {
    output.push_back(static_cast<uint8_t>(value >> 24));
    output.push_back(static_cast<uint8_t>(value >> 16));
    output.push_back(static_cast<uint8_t>(value >> 8));
    output.push_back(static_cast<uint8_t>(value));
}

uint16_t ip_checksum(const uint8_t* data, std::size_t length) {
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

const std::vector<uint8_t> kDefaultOptions =
    from_hex("02 04 05 b4 01 03 03 08 04 02 08 0a 84 a5 0b eb 00 15 5a b7");

struct PacketSpec {
    bool ipv6 = false;
    std::array<uint8_t, 16> src6 = ipv6_address("20010db800000000000000000000000a");
    std::array<uint8_t, 16> dst6 = ipv6_address("20010db800000000000000000000001d");

    uint32_t src4 = 0x0a0b0c0dU;
    uint32_t dst4 = 0xac1b1c1dU;
    uint16_t source_port = 0xe9d7U;
    uint16_t destination_port = 179;
    uint32_t sequence = 0;
    uint32_t acknowledgment = 0;
    uint8_t flags = 0x02;
    uint16_t window = 0xFFFFU;
    uint16_t checksum = 0;
    uint16_t urgent = 0;

    std::vector<uint8_t> options;
    bool include_ao = true;
    uint8_t ao_key_id = 61;
    uint8_t ao_rnext_key_id = 84;
    std::size_t ao_mac_length = 12;
    std::vector<uint8_t> payload;
};

std::vector<uint8_t> build_packet(const PacketSpec& spec) {
    std::vector<uint8_t> tcp;
    tcp.reserve(20 + spec.options.size() + 16 + spec.payload.size());
    append_be16(tcp, spec.source_port);
    append_be16(tcp, spec.destination_port);
    append_be32(tcp, spec.sequence);
    append_be32(tcp, spec.acknowledgment);

    std::size_t option_bytes = spec.options.size();
    if (spec.include_ao) {
        option_bytes += 4 + spec.ao_mac_length;
    }
    const std::size_t unpadded_header = 20 + option_bytes;
    const std::size_t tcp_header_length = (unpadded_header + 3) & ~static_cast<std::size_t>(3);
    const uint8_t data_offset = static_cast<uint8_t>(tcp_header_length / 4);
    tcp.push_back(static_cast<uint8_t>((data_offset << 4) & 0xF0U));
    tcp.push_back(spec.flags);
    append_be16(tcp, spec.window);
    append_be16(tcp, spec.checksum);
    append_be16(tcp, spec.urgent);

    tcp.insert(tcp.end(), spec.options.begin(), spec.options.end());
    if (spec.include_ao) {
        tcp.push_back(kTcpAoKind);
        tcp.push_back(static_cast<uint8_t>(4 + spec.ao_mac_length));
        tcp.push_back(spec.ao_key_id);
        tcp.push_back(spec.ao_rnext_key_id);
        tcp.insert(tcp.end(), spec.ao_mac_length, 0);
    }
    while (tcp.size() < tcp_header_length) {
        tcp.push_back(1); // NOP padding
    }
    tcp.insert(tcp.end(), spec.payload.begin(), spec.payload.end());

    std::vector<uint8_t> packet;
    if (!spec.ipv6) {
        packet.resize(20);
        packet[0] = 0x45;
        write_be16(packet.data() + 2, static_cast<uint16_t>(20 + tcp.size()));
        packet[6] = 0x40;
        packet[8] = 64;
        packet[9] = 6;
        write_be32(packet.data() + 12, spec.src4);
        write_be32(packet.data() + 16, spec.dst4);
        write_be16(packet.data() + 10, ip_checksum(packet.data(), 20));
    } else {
        packet.resize(40);
        packet[0] = 0x60;
        write_be16(packet.data() + 4, static_cast<uint16_t>(tcp.size()));
        packet[6] = 6;
        packet[7] = 64;
        std::copy(spec.src6.begin(), spec.src6.end(), packet.begin() + 8);
        std::copy(spec.dst6.begin(), spec.dst6.end(), packet.begin() + 24);
    }
    packet.insert(packet.end(), tcp.begin(), tcp.end());
    return packet;
}

FlowTuple client_flow_ipv4() {
    return {make_ipv4(0x0a0b0c0dU), make_ipv4(0xac1b1c1dU), 0xe9d7U, 179};
}

FlowTuple server_flow_ipv4() {
    return {make_ipv4(0xac1b1c1dU), make_ipv4(0x0a0b0c0dU), 179, 0xe9d7U};
}

void sign_client_packet(std::vector<uint8_t>& packet, const TrafficKeys& keys, uint32_t sne,
                        MacAlgorithm algorithm = MacAlgorithm::HmacSha1_96,
                        bool include_other_options = true) {
    const ParseResult parsed = parse_ip_tcp_packet(ByteView(packet.data(), packet.size()));
    if (!parsed.ok) {
        throw std::runtime_error(parsed.message);
    }
    const std::vector<uint8_t>& key =
        select_traffic_key(keys, Direction::Send, parsed.packet.pure_syn());
    sign_tcp_ao_packet_in_place(packet, ByteView(key.data(), key.size()), algorithm, sne,
                               include_other_options);
}

MasterKeyTuple make_mkt(uint8_t key_id, uint8_t rnext_id, const std::string& secret,
                       MacAlgorithm algorithm = MacAlgorithm::HmacSha1_96,
                       bool include_options = true) {
    return {key_id, rnext_id, ascii_bytes(secret), algorithm, include_options};
}

} // namespace

TCP_AO_TEST(crypto_known_answers_and_rfc5926_kdf) {
    const std::vector<uint8_t> hmac_key(20, 0x0B);
    const auto hmac_digest = hmac_sha1(ByteView(hmac_key), ascii_bytes("Hi There"));
    TCP_AO_CHECK_EQ(hex_bytes(std::vector<uint8_t>(hmac_digest.begin(), hmac_digest.end())),
                    std::string("b617318655057264e28bc0b6fb378c8ef146be00"));

    const std::vector<uint8_t> aes_key = from_hex("2b7e151628aed2a6abf7158809cf4f3c");
    TCP_AO_CHECK_EQ(hex_array(aes128_cmac(ByteView(aes_key), ByteView())),
                    std::string("bb1d6929e95937287fa37d129b756746"));

    const std::vector<uint8_t> message_16 =
        from_hex("6bc1bee22e409f96e93d7e117393172a");
    TCP_AO_CHECK_EQ(
        hex_array(aes128_cmac(ByteView(aes_key), ByteView(message_16))),
        std::string("070a16b46b4d4144f79bdd9dd04a287c"));

    const std::vector<uint8_t> message_40 = from_hex(
        "6bc1bee22e409f96e93d7e117393172a ae2d8a571e03ac9c9eb76fac45af8e51 30c81c46a35ce411");
    TCP_AO_CHECK_EQ(hex_array(compute_mac_96(MacAlgorithm::Aes128Cmac_96, ByteView(aes_key),
                                            ByteView(message_40))),
                    std::string("dfa66747de9ae63030ca3261"));

    const std::vector<uint8_t> context =
        from_hex("0a0b0c0d ac1b1c1d e9d7 00b3 fbfbab5a 00000000");
    const std::vector<uint8_t> sha1_key =
        derive_rfc5926_traffic_key(MacAlgorithm::HmacSha1_96, ascii_bytes("testvector"),
                                   ByteView(context));
    TCP_AO_CHECK_EQ(hex_bytes(sha1_key),
                    std::string("6d63ef1b02fe1509d4b1402707fd7b0416abb74f"));
    TCP_AO_CHECK_EQ(sha1_key.size(), 20U);

    const std::vector<uint8_t> aes_key_derived =
        derive_rfc5926_traffic_key(MacAlgorithm::Aes128Cmac_96, ascii_bytes("testvector"),
                                   ByteView(context));
    TCP_AO_CHECK_EQ(aes_key_derived.size(), 16U);
    TCP_AO_CHECK(aes_key_derived != sha1_key);
}

TCP_AO_TEST(rfc9235_sha1_server_synack_known_vector) {
    PacketSpec spec;
    spec.src4 = 0xac1b1c1dU;
    spec.dst4 = 0x0a0b0c0dU;
    spec.source_port = 0x00b3U;
    spec.destination_port = 0xe9d7U;
    spec.sequence = 0x11c14261U;
    spec.acknowledgment = 0xfbfbab5bU;
    spec.flags = 0x12; // SYN + ACK
    spec.options = kDefaultOptions;
    spec.ao_key_id = 0x54;
    spec.ao_rnext_key_id = 0x3d;

    std::vector<uint8_t> packet = build_packet(spec);
    const FlowTuple client_flow = client_flow_ipv4();
    const FlowTuple server_flow = server_flow_ipv4();
    const IsnPair client_isns{0xfbfbab5aU, 0x11c14261U};
    const IsnPair server_isns{0x11c14261U, 0xfbfbab5aU};
    const TrafficKeys server_keys =
        derive_traffic_keys(server_flow, server_isns, MacAlgorithm::HmacSha1_96,
                            ByteView(ascii_bytes("testvector")));

    const ParseResult parsed = parse_ip_tcp_packet(ByteView(packet.data(), packet.size()));
    TCP_AO_CHECK(parsed.ok);
    TCP_AO_CHECK(parsed.packet.has_ao);
    const auto expected_mac = compute_tcp_ao_mac(
        parsed.packet, ByteView(server_keys.send_other.data(), server_keys.send_other.size()),
        MacAlgorithm::HmacSha1_96, 0, true);
    TCP_AO_CHECK_EQ(hex_bytes(std::vector<uint8_t>(expected_mac.begin(), expected_mac.end())),
                    std::string("eeab0fe24c3010815116b3be"));

    sign_tcp_ao_packet_in_place(packet,
                                ByteView(server_keys.send_other.data(),
                                         server_keys.send_other.size()),
                                MacAlgorithm::HmacSha1_96, 0, true);

    const ParseResult signed_parsed =
        parse_ip_tcp_packet(ByteView(packet.data(), packet.size()));
    TCP_AO_CHECK(signed_parsed.ok);
    TCP_AO_CHECK_EQ(compute_tcp_checksum(signed_parsed.packet), static_cast<uint16_t>(0x86cb));

    TcpAoSession alice(TcpAoSessionConfig{client_flow, client_isns, true, 128});
    TCP_AO_CHECK(alice.add_mkt(make_mkt(0x54, 0x3d, "testvector")));
    const VerifyResult verified = alice.verify_incoming(ByteView(packet.data(), packet.size()));
    TCP_AO_CHECK(verified.valid);
    TCP_AO_CHECK_EQ(verified.sne, 0U);
    TCP_AO_CHECK_EQ(verified.key_id, static_cast<uint8_t>(0x54));

    const VerifyResult replay = alice.verify_incoming(ByteView(packet.data(), packet.size()));
    TCP_AO_CHECK(!replay.valid);
    TCP_AO_CHECK_EQ(static_cast<int>(replay.error),
                    static_cast<int>(TcpAoError::ReplayDetected));
}

TCP_AO_TEST(handshake_four_traffic_keys_are_directional) {
    const FlowTuple client_flow = client_flow_ipv4();
    const FlowTuple server_flow = server_flow_ipv4();
    const IsnPair client_isns{0xfbfbab5aU, 0x11c14261U};
    const IsnPair server_isns{0x11c14261U, 0xfbfbab5aU};
    const auto master = ascii_bytes("testvector");

    const TrafficKeys client_keys =
        derive_traffic_keys(client_flow, client_isns, MacAlgorithm::HmacSha1_96, ByteView(master));
    const TrafficKeys server_keys =
        derive_traffic_keys(server_flow, server_isns, MacAlgorithm::HmacSha1_96, ByteView(master));

    TCP_AO_CHECK_EQ(hex_bytes(client_keys.send_syn),
                    std::string("6d63ef1b02fe1509d4b1402707fd7b0416abb74f"));
    TCP_AO_CHECK_EQ(hex_bytes(client_keys.receive_other),
                    std::string("d9e217e4834a80ca2f3fd8de2e41b8e6797fea96"));
    TCP_AO_CHECK(client_keys.receive_other == server_keys.send_other);
    TCP_AO_CHECK(client_keys.send_syn != client_keys.receive_syn);
    TCP_AO_CHECK(client_keys.send_other != client_keys.receive_other);
    TCP_AO_CHECK_EQ(client_keys.send_syn.size(), 20U);
    TCP_AO_CHECK_EQ(client_keys.send_other.size(), 20U);

    TCP_AO_CHECK(&select_traffic_key(client_keys, Direction::Send, true) ==
                 &client_keys.send_syn);
    TCP_AO_CHECK(&select_traffic_key(client_keys, Direction::Receive, true) ==
                 &client_keys.receive_syn);
    TCP_AO_CHECK(&select_traffic_key(client_keys, Direction::Send, false) ==
                 &client_keys.send_other);
    TCP_AO_CHECK(&select_traffic_key(client_keys, Direction::Receive, false) ==
                 &client_keys.receive_other);

    const TrafficKeys aes_keys =
        derive_traffic_keys(client_flow, client_isns, MacAlgorithm::Aes128Cmac_96, ByteView(master));
    TCP_AO_CHECK_EQ(aes_keys.send_syn.size(), 16U);
    TCP_AO_CHECK_EQ(aes_keys.receive_other.size(), 16U);
}

TCP_AO_TEST(ipv4_handshake_and_bgp_data_roundtrip) {
    const FlowTuple client_flow = client_flow_ipv4();
    const FlowTuple server_flow = server_flow_ipv4();
    const IsnPair client_isns{0x12345678U, 0x9abcdef0U};
    const IsnPair server_isns{0x9abcdef0U, 0x12345678U};
    const std::string secret = "testvector";

    TcpAoSession alice(TcpAoSessionConfig{client_flow, client_isns, true, 4096});
    TcpAoSession bob(TcpAoSessionConfig{server_flow, server_isns, true, 4096});
    TCP_AO_CHECK(alice.add_mkt(make_mkt(61, 84, secret)));
    TCP_AO_CHECK(alice.add_mkt(make_mkt(84, 61, secret)));
    TCP_AO_CHECK(bob.add_mkt(make_mkt(61, 84, secret)));
    TCP_AO_CHECK(bob.add_mkt(make_mkt(84, 61, secret)));
    TCP_AO_CHECK(alice.set_active_send_key(61));
    TCP_AO_CHECK(bob.set_active_send_key(84));

    PacketSpec syn_spec;
    syn_spec.sequence = client_isns.local_isn;
    syn_spec.flags = 0x02;
    syn_spec.options = kDefaultOptions;
    syn_spec.ao_key_id = 61;
    syn_spec.ao_rnext_key_id = 84;
    std::vector<uint8_t> syn = build_packet(syn_spec);
    TCP_AO_CHECK(alice.sign_outgoing(syn));
    const VerifyResult syn_result = bob.verify_incoming(ByteView(syn.data(), syn.size()));
    TCP_AO_CHECK(syn_result.valid);
    TCP_AO_CHECK_EQ(syn_result.sne, 0U);
    TCP_AO_CHECK_EQ(syn_result.key_id, 61U);

    PacketSpec synack_spec;
    synack_spec.src4 = 0xac1b1c1dU;
    synack_spec.dst4 = 0x0a0b0c0dU;
    synack_spec.source_port = 179;
    synack_spec.destination_port = 0xe9d7U;
    synack_spec.sequence = server_isns.local_isn;
    synack_spec.acknowledgment = client_isns.local_isn + 1;
    synack_spec.flags = 0x12;
    synack_spec.options = kDefaultOptions;
    synack_spec.ao_key_id = 84;
    synack_spec.ao_rnext_key_id = 61;
    std::vector<uint8_t> synack = build_packet(synack_spec);
    TCP_AO_CHECK(bob.sign_outgoing(synack));
    const VerifyResult synack_result = alice.verify_incoming(ByteView(synack.data(), synack.size()));
    TCP_AO_CHECK(synack_result.valid);
    TCP_AO_CHECK_EQ(synack_result.key_id, 84U);

    PacketSpec client_data_spec;
    client_data_spec.sequence = client_isns.local_isn + 1;
    client_data_spec.acknowledgment = server_isns.local_isn + 1;
    client_data_spec.flags = 0x18;
    client_data_spec.options = kDefaultOptions;
    client_data_spec.ao_key_id = 61;
    client_data_spec.ao_rnext_key_id = 84;
    client_data_spec.payload = ascii_bytes("BGP-OPEN");
    std::vector<uint8_t> client_data = build_packet(client_data_spec);
    TCP_AO_CHECK(alice.sign_outgoing(client_data));
    const VerifyResult data_result = bob.verify_incoming(ByteView(client_data.data(), client_data.size()));
    TCP_AO_CHECK(data_result.valid);
    TCP_AO_CHECK_EQ(data_result.sne, 0U);

    PacketSpec server_data_spec;
    server_data_spec.src4 = 0xac1b1c1dU;
    server_data_spec.dst4 = 0x0a0b0c0dU;
    server_data_spec.source_port = 179;
    server_data_spec.destination_port = 0xe9d7U;
    server_data_spec.sequence = server_isns.local_isn + 1;
    server_data_spec.acknowledgment =
        client_isns.local_isn + 1 + static_cast<uint32_t>(client_data_spec.payload.size());
    server_data_spec.flags = 0x18;
    server_data_spec.options = kDefaultOptions;
    server_data_spec.ao_key_id = 84;
    server_data_spec.ao_rnext_key_id = 61;
    server_data_spec.payload = ascii_bytes("BGP-KEEPALIVE");
    std::vector<uint8_t> server_data = build_packet(server_data_spec);
    TCP_AO_CHECK(bob.sign_outgoing(server_data));
    const VerifyResult server_data_result =
        alice.verify_incoming(ByteView(server_data.data(), server_data.size()));
    TCP_AO_CHECK(server_data_result.valid);
}

TCP_AO_TEST(sne_wrap_out_of_order_attribution_and_replay) {
    const FlowTuple client_flow = client_flow_ipv4();
    const FlowTuple server_flow = server_flow_ipv4();
    const IsnPair isns{0x10000000U, 0x20000000U};
    const IsnPair server_isns{0x20000000U, 0x10000000U};
    const auto master = ascii_bytes("sne-wrap-secret");
    const TrafficKeys client_keys =
        derive_traffic_keys(client_flow, isns, MacAlgorithm::HmacSha1_96, ByteView(master));

    TcpAoSession bob(TcpAoSessionConfig{server_flow, server_isns, true, 256});
    TCP_AO_CHECK(bob.add_mkt(make_mkt(61, 84, "sne-wrap-secret")));

    PacketSpec before_wrap;
    before_wrap.sequence = 0xFFFFFFFCU;
    before_wrap.flags = 0x18;
    before_wrap.options = kDefaultOptions;
    before_wrap.payload = from_hex("41424344");
    before_wrap.ao_key_id = 61;
    before_wrap.ao_rnext_key_id = 84;
    std::vector<uint8_t> old_segment = build_packet(before_wrap);
    sign_client_packet(old_segment, client_keys, 0);

    PacketSpec after_wrap;
    after_wrap.sequence = 0x00000000U;
    after_wrap.flags = 0x18;
    after_wrap.options = kDefaultOptions;
    after_wrap.payload = from_hex("77726170");
    after_wrap.ao_key_id = 61;
    after_wrap.ao_rnext_key_id = 84;
    std::vector<uint8_t> new_segment = build_packet(after_wrap);
    sign_client_packet(new_segment, client_keys, 1);

    // Post-wrap segment arrives first.
    const VerifyResult new_result =
        bob.verify_incoming(ByteView(new_segment.data(), new_segment.size()));
    TCP_AO_CHECK(new_result.valid);
    TCP_AO_CHECK_EQ(new_result.sne, 1U);

    // Pre-wrap segment is late but belongs to SNE 0.
    const VerifyResult old_result =
        bob.verify_incoming(ByteView(old_segment.data(), old_segment.size()));
    TCP_AO_CHECK(old_result.valid);
    TCP_AO_CHECK_EQ(old_result.sne, 0U);

    TCP_AO_CHECK_EQ(static_cast<int>(bob.verify_incoming(
                         ByteView(new_segment.data(), new_segment.size())).error),
                    static_cast<int>(TcpAoError::ReplayDetected));
    TCP_AO_CHECK_EQ(static_cast<int>(bob.verify_incoming(
                         ByteView(old_segment.data(), old_segment.size())).error),
                    static_cast<int>(TcpAoError::ReplayDetected));

    SneTracker sender_tracker;
    TCP_AO_CHECK_EQ(sender_tracker.next_sent_sne(0xFFFFFF00U), 0U);
    TCP_AO_CHECK_EQ(sender_tracker.next_sent_sne(0xFFFFFFFCU), 0U);
    TCP_AO_CHECK_EQ(sender_tracker.next_sent_sne(0xFFFFFFFFU), 0U);
    TCP_AO_CHECK_EQ(sender_tracker.next_sent_sne(0x00000000U), 1U);
    TCP_AO_CHECK_EQ(sender_tracker.next_sent_sne(0x00000010U), 1U);

    TcpAoSession advanced(TcpAoSessionConfig{server_flow, server_isns, true, 64});
    TCP_AO_CHECK(advanced.add_mkt(make_mkt(61, 84, "sne-wrap-secret")));
    advanced.receive_sne_tracker().observe_verified_sne(5);
    PacketSpec rollback;
    rollback.sequence = 0x00000100U;
    rollback.flags = 0x18;
    rollback.options = kDefaultOptions;
    rollback.payload = ascii_bytes("rollback");
    std::vector<uint8_t> rollback_packet = build_packet(rollback);
    sign_client_packet(rollback_packet, client_keys, 1);
    const VerifyResult rollback_result =
        advanced.verify_incoming(ByteView(rollback_packet.data(), rollback_packet.size()));
    TCP_AO_CHECK(!rollback_result.valid);
    TCP_AO_CHECK_EQ(static_cast<int>(rollback_result.error),
                    static_cast<int>(TcpAoError::MacMismatch));
}

TCP_AO_TEST(rnext_keyid_hot_rotation) {
    const FlowTuple client_flow = client_flow_ipv4();
    const FlowTuple server_flow = server_flow_ipv4();
    const IsnPair isns{0x30000000U, 0x40000000U};
    const std::string old_secret = "old-master-key-0001";
    const std::string new_secret = "new-master-key-0002";

    const IsnPair server_isns{0x40000000U, 0x30000000U};
    TcpAoSession alice(TcpAoSessionConfig{client_flow, isns, true, 256});
    TcpAoSession bob(TcpAoSessionConfig{server_flow, server_isns, true, 256});
    TCP_AO_CHECK(alice.add_mkt(make_mkt(10, 11, old_secret)));
    TCP_AO_CHECK(alice.add_mkt(make_mkt(11, 0, new_secret)));
    TCP_AO_CHECK(bob.add_mkt(make_mkt(10, 11, old_secret)));
    TCP_AO_CHECK(bob.add_mkt(make_mkt(11, 0, new_secret)));
    TCP_AO_CHECK(alice.set_active_send_key(10));

    PacketSpec old_packet_spec;
    old_packet_spec.sequence = 0x1000U;
    old_packet_spec.flags = 0x18;
    old_packet_spec.options = kDefaultOptions;
    old_packet_spec.payload = ascii_bytes("old-key-traffic");
    old_packet_spec.ao_key_id = 10;
    old_packet_spec.ao_rnext_key_id = 11;
    std::vector<uint8_t> old_packet = build_packet(old_packet_spec);
    TCP_AO_CHECK(alice.sign_outgoing(old_packet));
    const VerifyResult old_result =
        bob.verify_incoming(ByteView(old_packet.data(), old_packet.size()));
    TCP_AO_CHECK(old_result.valid);
    TCP_AO_CHECK_EQ(old_result.key_id, 10U);
    TCP_AO_CHECK_EQ(old_result.rnext_key_id, 11U);

    TCP_AO_CHECK(alice.rotate_active_send_key_to_rnext(10));
    TCP_AO_CHECK_EQ(alice.active_send_key_id(), static_cast<uint8_t>(11));
    PacketSpec new_packet_spec;
    new_packet_spec.sequence = 0x2000U;
    new_packet_spec.flags = 0x18;
    new_packet_spec.options = kDefaultOptions;
    new_packet_spec.payload = ascii_bytes("new-key-traffic");
    new_packet_spec.ao_key_id = 11;
    new_packet_spec.ao_rnext_key_id = 0;
    std::vector<uint8_t> new_packet = build_packet(new_packet_spec);
    TCP_AO_CHECK(alice.sign_outgoing(new_packet));
    const VerifyResult new_result =
        bob.verify_incoming(ByteView(new_packet.data(), new_packet.size()));
    TCP_AO_CHECK(new_result.valid);
    TCP_AO_CHECK_EQ(new_result.key_id, 11U);

    // The old MKT remains accepted during the overlap window.
    TCP_AO_CHECK(alice.set_active_send_key(10));
    PacketSpec overlap_spec;
    overlap_spec.sequence = 0x3000U;
    overlap_spec.flags = 0x18;
    overlap_spec.options = kDefaultOptions;
    overlap_spec.payload = ascii_bytes("old-overlap");
    overlap_spec.ao_key_id = 10;
    overlap_spec.ao_rnext_key_id = 11;
    std::vector<uint8_t> overlap_packet = build_packet(overlap_spec);
    TCP_AO_CHECK(alice.sign_outgoing(overlap_packet));
    const VerifyResult overlap_result =
        bob.verify_incoming(ByteView(overlap_packet.data(), overlap_packet.size()));
    TCP_AO_CHECK(overlap_result.valid);

    PacketSpec unknown_spec;
    unknown_spec.sequence = 0x4000U;
    unknown_spec.flags = 0x18;
    unknown_spec.options = kDefaultOptions;
    unknown_spec.payload = ascii_bytes("unknown-key");
    unknown_spec.ao_key_id = 99;
    unknown_spec.ao_rnext_key_id = 0;
    std::vector<uint8_t> unknown_packet = build_packet(unknown_spec);
    const VerifyResult unknown_result =
        bob.verify_incoming(ByteView(unknown_packet.data(), unknown_packet.size()));
    TCP_AO_CHECK(!unknown_result.valid);
    TCP_AO_CHECK_EQ(static_cast<int>(unknown_result.error),
                    static_cast<int>(TcpAoError::NoMatchingMkt));
}

TCP_AO_TEST(mac_mismatch_payload_sequence_flags_and_forged_rst) {
    const FlowTuple client_flow = client_flow_ipv4();
    const FlowTuple server_flow = server_flow_ipv4();
    const IsnPair isns{0x50000000U, 0x60000000U};
    const IsnPair server_isns{0x60000000U, 0x50000000U};
    const std::string secret = "forgery-secret";
    const TrafficKeys client_keys =
        derive_traffic_keys(client_flow, isns, MacAlgorithm::HmacSha1_96,
                            ByteView(ascii_bytes(secret)));
    TcpAoSession verifier(TcpAoSessionConfig{server_flow, server_isns, true, 256});
    TCP_AO_CHECK(verifier.add_mkt(make_mkt(61, 84, secret)));

    PacketSpec good_spec;
    good_spec.sequence = 0x70000000U;
    good_spec.flags = 0x18;
    good_spec.options = kDefaultOptions;
    good_spec.payload = ascii_bytes("authenticated-payload");
    good_spec.ao_key_id = 61;
    good_spec.ao_rnext_key_id = 84;
    std::vector<uint8_t> good = build_packet(good_spec);
    sign_client_packet(good, client_keys, 0);
    TCP_AO_CHECK(verifier.verify_incoming(ByteView(good.data(), good.size())).valid);

    std::vector<uint8_t> bad_mac = good;
    const ParseResult good_parsed = parse_ip_tcp_packet(ByteView(good.data(), good.size()));
    TCP_AO_CHECK(good_parsed.ok);
    bad_mac[good_parsed.packet.ao.mac_offset] ^= 0xFFU;
    const VerifyResult mac_result =
        verifier.verify_incoming(ByteView(bad_mac.data(), bad_mac.size()));
    TCP_AO_CHECK(!mac_result.valid);
    TCP_AO_CHECK_EQ(static_cast<int>(mac_result.error),
                    static_cast<int>(TcpAoError::MacMismatch));

    std::vector<uint8_t> bad_payload = good;
    bad_payload.back() ^= 0xFFU;
    const VerifyResult payload_result =
        verifier.verify_incoming(ByteView(bad_payload.data(), bad_payload.size()));
    TCP_AO_CHECK(!payload_result.valid);
    TCP_AO_CHECK_EQ(static_cast<int>(payload_result.error),
                    static_cast<int>(TcpAoError::MacMismatch));

    std::vector<uint8_t> bad_sequence = good;
    bad_sequence[24] ^= 0x01U; // First byte of TCP sequence number in IPv4 packet.
    const VerifyResult sequence_result =
        verifier.verify_incoming(ByteView(bad_sequence.data(), bad_sequence.size()));
    TCP_AO_CHECK(!sequence_result.valid);
    TCP_AO_CHECK_EQ(static_cast<int>(sequence_result.error),
                    static_cast<int>(TcpAoError::MacMismatch));

    PacketSpec unsigned_spec;
    unsigned_spec.sequence = 0x71000000U;
    unsigned_spec.flags = 0x04;
    unsigned_spec.options = kDefaultOptions;
    unsigned_spec.include_ao = false;
    unsigned_spec.payload = {};
    std::vector<uint8_t> unsigned_rst = build_packet(unsigned_spec);
    const VerifyResult unsigned_result =
        verifier.verify_incoming(ByteView(unsigned_rst.data(), unsigned_rst.size()));
    TCP_AO_CHECK(!unsigned_result.valid);
    TCP_AO_CHECK_EQ(static_cast<int>(unsigned_result.error),
                    static_cast<int>(TcpAoError::MissingTcpAo));

    PacketSpec rst_spec;
    rst_spec.sequence = 0x72000000U;
    rst_spec.flags = 0x04; // RST
    rst_spec.options = kDefaultOptions;
    rst_spec.ao_key_id = 61;
    rst_spec.ao_rnext_key_id = 84;
    std::vector<uint8_t> valid_rst = build_packet(rst_spec);
    sign_client_packet(valid_rst, client_keys, 0);
    const VerifyResult rst_result =
        verifier.verify_incoming(ByteView(valid_rst.data(), valid_rst.size()));
    TCP_AO_CHECK(rst_result.valid);

    std::vector<uint8_t> forged_rst_flags = valid_rst;
    forged_rst_flags[33] ^= 0x02U; // TCP flags byte in IPv4 packet.
    const VerifyResult mutated_rst =
        verifier.verify_incoming(ByteView(forged_rst_flags.data(), forged_rst_flags.size()));
    TCP_AO_CHECK(!mutated_rst.valid);
    TCP_AO_CHECK_EQ(static_cast<int>(mutated_rst.error),
                    static_cast<int>(TcpAoError::MacMismatch));

    PacketSpec fake_rst_spec;
    fake_rst_spec.sequence = 0x73000000U;
    fake_rst_spec.flags = 0x04;
    fake_rst_spec.options = kDefaultOptions;
    fake_rst_spec.ao_key_id = 61;
    fake_rst_spec.ao_rnext_key_id = 84;
    std::vector<uint8_t> fake_rst = build_packet(fake_rst_spec); // MAC field stays zero.
    const VerifyResult fake_rst_result =
        verifier.verify_incoming(ByteView(fake_rst.data(), fake_rst.size()));
    TCP_AO_CHECK(!fake_rst_result.valid);
    TCP_AO_CHECK_EQ(static_cast<int>(fake_rst_result.error),
                    static_cast<int>(TcpAoError::MacMismatch));
}

TCP_AO_TEST(truncation_duplicate_ao_and_option_smuggling) {
    const FlowTuple server_flow = server_flow_ipv4();
    const IsnPair isns{0x10000000U, 0x20000000U};
    TcpAoSession verifier(TcpAoSessionConfig{server_flow, isns, false, 64});
    TCP_AO_CHECK(verifier.add_mkt(make_mkt(61, 84, "smuggling-secret")));

    PacketSpec short_ao_spec;
    short_ao_spec.options = kDefaultOptions;
    short_ao_spec.ao_key_id = 1;
    short_ao_spec.ao_rnext_key_id = 2;
    short_ao_spec.ao_mac_length = 11; // Total AO length 15.
    std::vector<uint8_t> short_ao = build_packet(short_ao_spec);
    const ParseResult short_parsed = parse_ip_tcp_packet(ByteView(short_ao.data(), short_ao.size()));
    TCP_AO_CHECK(!short_parsed.ok);
    TCP_AO_CHECK_EQ(static_cast<int>(short_parsed.error),
                    static_cast<int>(TcpAoError::TcpAoTooShort));
    const VerifyResult short_verify =
        verifier.verify_incoming(ByteView(short_ao.data(), short_ao.size()));
    TCP_AO_CHECK(!short_verify.valid);
    TCP_AO_CHECK_EQ(static_cast<int>(short_verify.error),
                    static_cast<int>(TcpAoError::TcpAoTooShort));

    PacketSpec bad_option_length_spec;
    bad_option_length_spec.options = kDefaultOptions;
    std::vector<uint8_t> bad_option_length = build_packet(bad_option_length_spec);
    bad_option_length[41] = 200; // First TCP option length byte.
    const ParseResult bad_length_parsed =
        parse_ip_tcp_packet(ByteView(bad_option_length.data(), bad_option_length.size()));
    TCP_AO_CHECK(!bad_length_parsed.ok);
    TCP_AO_CHECK_EQ(static_cast<int>(bad_length_parsed.error),
                    static_cast<int>(TcpAoError::InvalidOptionLength));

    PacketSpec duplicate_spec;
    duplicate_spec.options = from_hex("1d103d54");
    duplicate_spec.options.insert(duplicate_spec.options.end(), 12, 0);
    duplicate_spec.ao_key_id = 61;
    duplicate_spec.ao_rnext_key_id = 84;
    std::vector<uint8_t> duplicate_ao = build_packet(duplicate_spec);
    const ParseResult duplicate_parsed =
        parse_ip_tcp_packet(ByteView(duplicate_ao.data(), duplicate_ao.size()));
    TCP_AO_CHECK(!duplicate_parsed.ok);
    TCP_AO_CHECK_EQ(static_cast<int>(duplicate_parsed.error),
                    static_cast<int>(TcpAoError::DuplicateTcpAo));
    const VerifyResult duplicate_verify =
        verifier.verify_incoming(ByteView(duplicate_ao.data(), duplicate_ao.size()));
    TCP_AO_CHECK(!duplicate_verify.valid);
    TCP_AO_CHECK_EQ(static_cast<int>(duplicate_verify.error),
                    static_cast<int>(TcpAoError::DuplicateTcpAo));

    PacketSpec eol_smuggle_spec;
    eol_smuggle_spec.options.push_back(0x00); // EOL followed by a hidden TCP-AO frame.
    const std::vector<uint8_t> hidden_ao_header = from_hex("1d103d54");
    eol_smuggle_spec.options.insert(eol_smuggle_spec.options.end(),
                                    hidden_ao_header.begin(), hidden_ao_header.end());
    eol_smuggle_spec.options.insert(eol_smuggle_spec.options.end(), 12, 0);
    eol_smuggle_spec.ao_key_id = 61;
    eol_smuggle_spec.ao_rnext_key_id = 84;
    std::vector<uint8_t> eol_smuggle = build_packet(eol_smuggle_spec);
    const ParseResult eol_parsed =
        parse_ip_tcp_packet(ByteView(eol_smuggle.data(), eol_smuggle.size()));
    TCP_AO_CHECK(!eol_parsed.ok);
    TCP_AO_CHECK_EQ(static_cast<int>(eol_parsed.error),
                    static_cast<int>(TcpAoError::OptionSmuggling));
    const VerifyResult eol_verify =
        verifier.verify_incoming(ByteView(eol_smuggle.data(), eol_smuggle.size()));
    TCP_AO_CHECK(!eol_verify.valid);
    TCP_AO_CHECK_EQ(static_cast<int>(eol_verify.error),
                    static_cast<int>(TcpAoError::OptionSmuggling));

    PacketSpec truncated_mac_spec;
    truncated_mac_spec.options = kDefaultOptions;
    truncated_mac_spec.ao_key_id = 61;
    truncated_mac_spec.ao_rnext_key_id = 84;
    std::vector<uint8_t> truncated_mac = build_packet(truncated_mac_spec);
    truncated_mac.resize(68); // AO starts at offset 60; only eight AO bytes remain.
    write_be16(truncated_mac.data() + 2, static_cast<uint16_t>(truncated_mac.size()));
    const ParseResult truncated_parsed =
        parse_ip_tcp_packet(ByteView(truncated_mac.data(), truncated_mac.size()));
    TCP_AO_CHECK(!truncated_parsed.ok);
    TCP_AO_CHECK(truncated_parsed.error == TcpAoError::TruncatedTcpHeader ||
                 truncated_parsed.error == TcpAoError::PacketTooShort ||
                 truncated_parsed.error == TcpAoError::IpLengthMismatch);
}

TCP_AO_TEST(ipv6_and_omit_other_options_policy) {
    const std::string secret = "ipv6-option-policy";
    const IpAddress client_ipv6 = make_ipv6(ipv6_address("20010db800000000000000000000000a").data());
    const IpAddress server_ipv6 = make_ipv6(ipv6_address("20010db800000000000000000000001d").data());
    const FlowTuple client_flow{client_ipv6, server_ipv6, 0xe9d7U, 179};
    const FlowTuple server_flow{server_ipv6, client_ipv6, 179, 0xe9d7U};
    const IsnPair isns{0x77770001U, 0x88880002U};
    const IsnPair server_isns{0x88880002U, 0x77770001U};
    const TrafficKeys client_keys =
        derive_traffic_keys(client_flow, isns, MacAlgorithm::HmacSha1_96,
                            ByteView(ascii_bytes(secret)));

    PacketSpec syn_spec;
    syn_spec.ipv6 = true;
    syn_spec.sequence = isns.local_isn;
    syn_spec.flags = 0x02;
    syn_spec.options = kDefaultOptions;
    syn_spec.ao_key_id = 61;
    syn_spec.ao_rnext_key_id = 84;
    std::vector<uint8_t> omit_syn = build_packet(syn_spec);
    const ParseResult parsed = parse_ip_tcp_packet(ByteView(omit_syn.data(), omit_syn.size()));
    TCP_AO_CHECK(parsed.ok);
    TCP_AO_CHECK_EQ(parsed.packet.ip_version, 6);
    TCP_AO_CHECK_EQ(parsed.packet.tcp_offset, 40U);
    sign_client_packet(omit_syn, client_keys, 0, MacAlgorithm::HmacSha1_96, false);

    TcpAoSession omit_verifier(TcpAoSessionConfig{server_flow, server_isns, true, 64});
    TCP_AO_CHECK(omit_verifier.add_mkt(make_mkt(61, 84, secret, MacAlgorithm::HmacSha1_96, false)));
    TCP_AO_CHECK(omit_verifier.verify_incoming(ByteView(omit_syn.data(), omit_syn.size())).valid);

    std::vector<uint8_t> mutated_ignored_option = omit_syn;
    mutated_ignored_option[63] ^= 0xFFU; // Last MSS value byte in the IPv6 packet.
    TcpAoSession omit_verifier_2(TcpAoSessionConfig{server_flow, server_isns, true, 64});
    TCP_AO_CHECK(omit_verifier_2.add_mkt(
        make_mkt(61, 84, secret, MacAlgorithm::HmacSha1_96, false)));
    TCP_AO_CHECK(omit_verifier_2.verify_incoming(
                     ByteView(mutated_ignored_option.data(), mutated_ignored_option.size()))
                     .valid);

    std::vector<uint8_t> cover_syn = build_packet(syn_spec);
    sign_client_packet(cover_syn, client_keys, 0, MacAlgorithm::HmacSha1_96, true);
    TcpAoSession omit_verifier_3(TcpAoSessionConfig{server_flow, server_isns, true, 64});
    TCP_AO_CHECK(omit_verifier_3.add_mkt(
        make_mkt(61, 84, secret, MacAlgorithm::HmacSha1_96, false)));
    TCP_AO_CHECK(!omit_verifier_3.verify_incoming(
                      ByteView(cover_syn.data(), cover_syn.size()))
                      .valid);

    TcpAoSession cover_verifier(TcpAoSessionConfig{server_flow, server_isns, true, 64});
    TCP_AO_CHECK(cover_verifier.add_mkt(
        make_mkt(61, 84, secret, MacAlgorithm::HmacSha1_96, true)));
    TCP_AO_CHECK(!cover_verifier.verify_incoming(ByteView(omit_syn.data(), omit_syn.size()))
                      .valid);
}

TCP_AO_TEST(aes128_cmac_session_roundtrip) {
    const FlowTuple client_flow = client_flow_ipv4();
    const FlowTuple server_flow = server_flow_ipv4();
    const IsnPair isns{0xabcdef01U, 0x12345678U};
    const IsnPair server_isns{0x12345678U, 0xabcdef01U};
    const std::string secret = "aes-tcp-ao-master-key";

    TcpAoSession alice(TcpAoSessionConfig{client_flow, isns, true, 128});
    TcpAoSession bob(TcpAoSessionConfig{server_flow, server_isns, true, 128});
    TCP_AO_CHECK(alice.add_mkt(make_mkt(61, 84, secret, MacAlgorithm::Aes128Cmac_96)));
    TCP_AO_CHECK(bob.add_mkt(make_mkt(61, 84, secret, MacAlgorithm::Aes128Cmac_96)));
    TCP_AO_CHECK(alice.set_active_send_key(61));

    PacketSpec syn_spec;
    syn_spec.sequence = isns.local_isn;
    syn_spec.flags = 0x02;
    syn_spec.options = kDefaultOptions;
    std::vector<uint8_t> syn = build_packet(syn_spec);
    TCP_AO_CHECK(alice.sign_outgoing(syn));
    const VerifyResult syn_result = bob.verify_incoming(ByteView(syn.data(), syn.size()));
    TCP_AO_CHECK(syn_result.valid);

    PacketSpec data_spec;
    data_spec.sequence = isns.local_isn + 1;
    data_spec.flags = 0x18;
    data_spec.options = kDefaultOptions;
    data_spec.payload = ascii_bytes("aes-cmac-data");
    std::vector<uint8_t> data = build_packet(data_spec);
    TCP_AO_CHECK(alice.sign_outgoing(data));
    const VerifyResult data_result = bob.verify_incoming(ByteView(data.data(), data.size()));
    TCP_AO_CHECK(data_result.valid);

    TcpAoSession hmac_verifier(TcpAoSessionConfig{server_flow, server_isns, true, 128});
    TCP_AO_CHECK(hmac_verifier.add_mkt(make_mkt(61, 84, secret, MacAlgorithm::HmacSha1_96)));
    const VerifyResult wrong_algorithm =
        hmac_verifier.verify_incoming(ByteView(data.data(), data.size()));
    TCP_AO_CHECK(!wrong_algorithm.valid);
    TCP_AO_CHECK_EQ(static_cast<int>(wrong_algorithm.error),
                    static_cast<int>(TcpAoError::MacMismatch));
}

int main() {
    for (const TestCase& test : g_tests) {
        std::cout << "[ RUN      ] " << test.name << '\n';
        try {
            test.function();
        } catch (const std::exception& exception) {
            ++g_failure_count;
            std::cerr << "Test threw exception: " << exception.what() << '\n';
        }
        std::cout << "[ DONE     ] " << test.name << " checks=" << g_check_count
                  << " failures=" << g_failure_count << '\n';
    }

    std::cout << "TCP-AO tests: " << g_tests.size() << " suites, " << g_check_count
              << " checks, " << g_failure_count << " failures\n";
    return g_failure_count == 0 ? 0 : 1;
}
