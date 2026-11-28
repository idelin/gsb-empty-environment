#include "bfd/bfd.hpp"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string& what) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}

template <typename T>
void print_value(std::ostream& stream, const T& value) {
    if constexpr (std::is_enum_v<T>) {
        stream << static_cast<int>(value);
    } else {
        stream << value;
    }
}

template <typename A, typename B>
void check_equal(const A& actual, const B& expected, const std::string& what) {
    if (!(actual == expected)) {
        ++failures;
        std::cerr << "FAIL: " << what << " (actual ";
        print_value(std::cerr, actual);
        std::cerr << ", expected ";
        print_value(std::cerr, expected);
        std::cerr << ")\n";
    }
}

bfd::Packet remote_packet(bfd::State state, std::uint32_t my_disc,
                          std::uint32_t your_disc,
                          std::uint32_t desired_tx = 50'000U,
                          std::uint32_t required_rx = 50'000U,
                          std::uint8_t detect_mult = 3U) {
    bfd::Packet packet{};
    packet.state = state;
    packet.my_discriminator = my_disc;
    packet.your_discriminator = your_disc;
    packet.desired_min_tx_interval = desired_tx;
    packet.required_min_rx_interval = required_rx;
    packet.detect_mult = detect_mult;
    return packet;
}

bfd::SessionConfig config_for(std::uint32_t local_disc,
                              std::uint32_t remote_disc,
                              const std::string& local_address,
                              const std::string& remote_address,
                              std::uint16_t local_port = 3784U,
                              std::uint16_t remote_port = 3784U) {
    bfd::SessionConfig config{};
    config.local_discriminator = local_disc;
    config.remote_discriminator = remote_disc;
    config.desired_min_tx_interval = 50'000U;
    config.required_min_rx_interval = 50'000U;
    config.detect_mult = 3U;
    config.slow_start = false;
    config.local_endpoint = bfd::Endpoint{local_address, local_port};
    config.remote_endpoint = bfd::Endpoint{remote_address, remote_port};
    config.jitter = [] { return 1.0; };
    return config;
}

struct Pair {
    bfd::Session a;
    bfd::Session b;
    bfd::TimePoint now = 0;

    Pair(bfd::SessionConfig a_config, bfd::SessionConfig b_config)
        : a(std::move(a_config)), b(std::move(b_config)) {}

    void deliver_a_to_b(const bfd::Packet& packet) {
        std::vector<bfd::Packet> responses = b.on_packet(packet, now);
        for (const bfd::Packet& response : responses) {
            deliver_b_to_a(response);
        }
    }

    void deliver_b_to_a(const bfd::Packet& packet) {
        std::vector<bfd::Packet> responses = a.on_packet(packet, now);
        for (const bfd::Packet& response : responses) {
            deliver_a_to_b(response);
        }
    }

    void bring_up() {
        a.start(now);
        b.start(now);
        std::vector<bfd::Packet> a_initial = a.tick(now);
        std::vector<bfd::Packet> b_initial = b.tick(now);
        check_equal(a_initial.size(), std::size_t{1U}, "A initial packet");
        check_equal(b_initial.size(), std::size_t{1U}, "B initial packet");
        deliver_a_to_b(a_initial.front());
        deliver_b_to_a(b_initial.front());
        check(a.state() == bfd::State::Up, "A reaches Up");
        check(b.state() == bfd::State::Up, "B reaches Up");
    }
};

void test_codec() {
    bfd::Packet packet{};
    packet.version = 1U;
    packet.diagnostic = bfd::Diagnostic::NeighborSignaledSessionDown;
    packet.state = bfd::State::Init;
    packet.control_plane_independent = true;
    packet.demand = true;
    packet.poll = true;
    packet.final = true;
    packet.detect_mult = 7U;
    packet.my_discriminator = 0x01020304U;
    packet.your_discriminator = 0xA0B0C0D0U;
    packet.desired_min_tx_interval = 0x11223344U;
    packet.required_min_rx_interval = 0x55667788U;
    packet.required_min_echo_rx_interval = 0x99AABBCCU;

    const std::vector<std::uint8_t> wire = packet.encode();
    check_equal(wire.size(), std::size_t{24U},
                "unauthenticated packet length");
    check_equal(static_cast<unsigned>(wire[0]),
                static_cast<unsigned>(
                    (1U << 5U) |
                    static_cast<std::uint8_t>(
                        bfd::Diagnostic::NeighborSignaledSessionDown)),
                "version and diagnostic byte");
    check_equal(static_cast<unsigned>(wire[1]), 0xBAU, "state and flag byte");
    check_equal(static_cast<unsigned>(wire[3]), 24U, "length byte");
    check_equal(static_cast<unsigned>(wire[4]), 0x01U,
                "network byte order");
    check_equal(static_cast<unsigned>(wire[23]), 0xCCU,
                "interval byte order");

    bfd::CodecError error = bfd::CodecError::None;
    std::optional<bfd::Packet> decoded =
        bfd::decode(wire.data(), wire.size(), &error);
    check(error == bfd::CodecError::None,
          "valid packet decodes without error");
    check(decoded.has_value(), "valid packet decodes");
    if (decoded) {
        check_equal(decoded->state, bfd::State::Init, "state roundtrip");
        check_equal(decoded->diagnostic,
                    bfd::Diagnostic::NeighborSignaledSessionDown,
                    "diagnostic roundtrip");
        check(decoded->demand && decoded->poll && decoded->final,
              "flags roundtrip");
        check(decoded->control_plane_independent, "C flag roundtrip");
        check_equal(decoded->my_discriminator, 0x01020304U,
                    "my discriminator roundtrip");
        check_equal(decoded->desired_min_tx_interval, 0x11223344U,
                    "desired interval roundtrip");
    }

    bfd::Packet md5{};
    md5.auth_type = bfd::AuthType::MeticulousKeyedMD5;
    md5.auth_key_id = 9U;
    md5.auth_sequence_number = 1234U;
    md5.auth_data.assign(16U, 0x5AU);
    const std::vector<std::uint8_t> md5_wire = md5.encode();
    check_equal(md5_wire.size(), std::size_t{48U}, "MD5 packet length");
    bfd::Packet md5_decoded{};
    check(bfd::decode(md5_wire.data(), md5_wire.size(), md5_decoded,
                      &error),
          "MD5 decodes");
    check_equal(md5_decoded.auth_type, bfd::AuthType::MeticulousKeyedMD5,
                "MD5 type");
    check_equal(md5_decoded.auth_sequence_number, 1234U, "MD5 sequence");
    check_equal(md5_decoded.auth_data.size(), std::size_t{16U},
                "MD5 digest");

    bfd::Packet sha1{};
    sha1.auth_type = bfd::AuthType::KeyedSHA1;
    sha1.auth_data.assign(20U, 0xA5U);
    const std::vector<std::uint8_t> sha1_wire = sha1.encode();
    check_equal(sha1_wire.size(), std::size_t{52U}, "SHA-1 packet length");
    check_equal(static_cast<unsigned>(sha1_wire[3]), 52U,
                "authenticated Length field");
    check((sha1_wire[1] & 0x04U) != 0U, "Authentication Present bit");
    bfd::Packet sha1_decoded{};
    check(bfd::decode(sha1_wire.data(), sha1_wire.size(), sha1_decoded,
                      &error),
          "SHA-1 decodes");
    check_equal(sha1_decoded.auth_data.size(), std::size_t{20U},
                "SHA-1 digest roundtrip");

    std::vector<std::uint8_t> bad_reserved = md5_wire;
    bad_reserved[27] = 1U;
    check(!bfd::decode(bad_reserved.data(), bad_reserved.size(),
                       md5_decoded, &error),
          "nonzero authentication Reserved is rejected");

    bfd::Packet password{};
    password.auth_type = bfd::AuthType::SimplePassword;
    password.auth_data = {'s', 'e', 'c', 'r', 'e', 't'};
    const std::vector<std::uint8_t> password_wire = password.encode();
    check_equal(password_wire.size(), std::size_t{33U},
                "password packet length");
    bfd::Packet password_decoded{};
    check(bfd::decode(password_wire.data(), password_wire.size(),
                      password_decoded, &error),
          "password decodes");
    check_equal(password_decoded.auth_data.size(), std::size_t{6U},
                "password roundtrip");

    bfd::Packet bad_auth{};
    bad_auth.authentication_present = true;
    check(!bfd::try_encode(bad_auth).has_value(),
          "A without auth is rejected");

    std::vector<std::uint8_t> bad_length = password_wire;
    bad_length[25] = 21U;
    check(!bfd::decode(bad_length.data(), bad_length.size(),
                       password_decoded, &error),
          "bad auth length is rejected");
    check(error == bfd::CodecError::InvalidAuthenticationLength,
          "bad auth length error");

    std::vector<std::uint8_t> truncated(wire.begin(), wire.end() - 1);
    check(!bfd::decode(truncated.data(), truncated.size(),
                       password_decoded, &error),
          "truncated packet is rejected");

    std::vector<std::uint8_t> bad_length_field = wire;
    bad_length_field[3] = 25U;
    check(!bfd::decode(bad_length_field.data(), bad_length_field.size(),
                       password_decoded, &error),
          "invalid Length field is rejected");
    check(error == bfd::CodecError::InvalidLength,
          "invalid Length field error");
}

void test_state_machine_restart_guard() {
    bfd::Session session(config_for(1U, 2U, "192.0.2.1", "192.0.2.2"));
    session.start(0);

    bfd::Packet peer = remote_packet(bfd::State::Up, 2U, 1U);
    (void)session.on_packet(peer, 1);
    check(session.state() == bfd::State::Down,
          "Down must stay Down after receiving peer Up");

    peer.state = bfd::State::Down;
    (void)session.on_packet(peer, 2);
    check(session.state() == bfd::State::Init,
          "Down moves to Init after peer Down");

    peer.state = bfd::State::Init;
    (void)session.on_packet(peer, 3);
    check(session.state() == bfd::State::Up,
          "Down moves to Up after peer Init");

    peer.state = bfd::State::Up;
    (void)session.on_packet(peer, 4);
    check(session.state() == bfd::State::Up, "Up stays Up after peer Up");

    peer.state = bfd::State::Down;
    (void)session.on_packet(peer, 5);
    check(session.state() == bfd::State::Down,
          "Up moves to Down after peer Down");
    check(session.diagnostic() ==
              bfd::Diagnostic::NeighborSignaledSessionDown,
          "peer Down diagnostic");
}

void test_admin_down_isolation() {
    bfd::SessionConfig a_config =
        config_for(10U, 20U, "198.51.100.1", "198.51.100.2");
    bfd::SessionConfig b_config =
        config_for(20U, 10U, "198.51.100.2", "198.51.100.1");
    Pair pair(a_config, b_config);
    pair.bring_up();

    pair.b.set_admin_down(pair.now);
    std::vector<bfd::Packet> admin_packets = pair.b.tick(pair.now);
    check_equal(admin_packets.size(), std::size_t{1U}, "AdminDown sent");
    check(admin_packets.front().state == bfd::State::AdminDown,
          "AdminDown state advertised");

    bfd::ReceiveResult received =
        pair.a.receive(admin_packets.front(), pair.now);
    check(received.accepted, "peer AdminDown accepted");
    check(received.neighbor_admin_down, "peer AdminDown reported");
    check(pair.a.state() == bfd::State::Down,
          "peer AdminDown forces Down");
    check(pair.a.diagnostic() ==
              bfd::Diagnostic::NeighborSignaledSessionDown,
          "peer AdminDown diagnostic");

    for (bfd::TimePoint time = 100'000; time <= 3'000'000;
         time += 100'000) {
        const std::vector<bfd::Packet> sent = pair.a.tick(time);
        for (const bfd::Packet& packet : sent) {
            check(packet.state == bfd::State::Down,
                  "peer AdminDown never restarts the session");
        }
        check(pair.a.state() == bfd::State::Down,
              "peer AdminDown keeps local session Down");
    }

    pair.b.resume(3'100'000);
    std::vector<bfd::Packet> resume_packets = pair.b.tick(3'100'000);
    check_equal(resume_packets.size(), std::size_t{1U}, "resume sends Down");
    check(resume_packets.front().state == bfd::State::Down,
          "resume advertises Down");
    pair.now = 3'100'000;
    pair.deliver_b_to_a(resume_packets.front());
    check(pair.a.state() == bfd::State::Up,
          "session recovers through the normal handshake");
}

void test_poll_slow_tx() {
    bfd::SessionConfig a_config =
        config_for(30U, 40U, "203.0.113.1", "203.0.113.2");
    bfd::SessionConfig b_config =
        config_for(40U, 30U, "203.0.113.2", "203.0.113.1");
    Pair pair(a_config, b_config);
    pair.bring_up();

    const std::uint32_t old_tx = pair.a.negotiated_tx_interval();
    pair.a.set_desired_min_tx_interval(200'000U, pair.now);
    check_equal(pair.a.negotiated_tx_interval(), old_tx,
                "slower TX is not effective before Final");

    bfd::Packet stale_final = remote_packet(bfd::State::Up, 40U, 30U);
    stale_final.final = true;
    bfd::ReceiveResult stale =
        pair.a.receive(stale_final, pair.now);
    check(!stale.poll_completed,
          "Final before the new Poll packet cannot commit parameters");
    check_equal(pair.a.negotiated_tx_interval(), old_tx,
                "stale Final leaves the old transmit interval");

    std::vector<bfd::Packet> polls = stale.responses;
    if (polls.empty()) {
        polls = pair.a.tick(pair.now);
    }
    check_equal(polls.size(), std::size_t{1U}, "one Poll packet sent");
    check(polls.front().poll, "Poll bit set");
    check_equal(polls.front().desired_min_tx_interval, 200'000U,
                "new interval advertised in Poll");
    check_equal(pair.a.negotiated_tx_interval(), old_tx,
                "Poll does not slow the actual transmit timer");
    check_equal(pair.a.next_transmit_time(), bfd::TimePoint{50'000},
                "next packet still uses the old transmit interval");

    bfd::ReceiveResult at_b = pair.b.receive(polls.front(), pair.now);
    check(at_b.accepted, "B accepts Poll");
    check_equal(at_b.responses.size(), std::size_t{1U},
                "B sends a Final response");
    check(at_b.responses.front().final, "response Final bit set");

    bfd::ReceiveResult at_a =
        pair.a.receive(at_b.responses.front(), pair.now);
    check(at_a.poll_completed, "A completes the Poll sequence");
    check_equal(pair.a.negotiated_tx_interval(), 200'000U,
                "slower TX applies after Final");
    check(!pair.a.poll_active(), "Poll no longer active");
}

void test_poll_fast_rx_delayed_detection() {
    bfd::SessionConfig a_config =
        config_for(50U, 60U, "192.0.2.10", "192.0.2.20");
    bfd::SessionConfig b_config =
        config_for(60U, 50U, "192.0.2.20", "192.0.2.10");
    a_config.required_min_rx_interval = 100'000U;
    b_config.desired_min_tx_interval = 50'000U;
    b_config.required_min_rx_interval = 100'000U;
    Pair pair(a_config, b_config);
    pair.bring_up();

    const std::uint64_t old_detection = pair.a.detection_time();
    check_equal(old_detection, std::uint64_t{300'000U},
                "A detection starts at 3 x 100 ms");

    pair.a.set_required_min_rx_interval(20'000U, pair.now);
    check_equal(pair.a.detection_time(), old_detection,
                "shorter detection waits for Final");

    std::vector<bfd::Packet> polls = pair.a.tick(pair.now);
    check_equal(polls.size(), std::size_t{1U}, "required-RX Poll sent");
    check(polls.front().poll, "required-RX Poll bit set");

    bfd::ReceiveResult at_b = pair.b.receive(polls.front(), pair.now);
    check_equal(at_b.responses.size(), std::size_t{1U},
                "peer answers required-RX Poll");

    pair.now = 149'000;
    (void)pair.a.tick(pair.now);
    check(pair.a.state() == bfd::State::Up,
          "session remains Up before Final");
    check_equal(pair.a.detection_time(), old_detection,
                "detection still old just before Final");

    bfd::ReceiveResult at_a =
        pair.a.receive(at_b.responses.front(), pair.now);
    check(at_a.poll_completed, "required-RX Poll completes");
    check_equal(pair.a.detection_time(), std::uint64_t{150'000U},
                "detection shortens only after Final");
}

void test_immediate_parameter_changes() {
    bfd::SessionConfig a_config =
        config_for(90U, 91U, "198.18.0.1", "198.18.0.2");
    bfd::SessionConfig b_config =
        config_for(91U, 90U, "198.18.0.2", "198.18.0.1");
    b_config.required_min_rx_interval = 10'000U;
    Pair pair(a_config, b_config);
    pair.bring_up();

    const std::uint32_t old_tx = pair.a.negotiated_tx_interval();
    check_equal(old_tx, 50'000U, "initial negotiated TX");
    pair.a.set_desired_min_tx_interval(20'000U, pair.now);
    check_equal(pair.a.negotiated_tx_interval(), 20'000U,
                "faster TX applies immediately");
    check(pair.a.poll_active(), "faster TX still starts a Poll sequence");

    const std::uint64_t old_detection = pair.a.detection_time();
    pair.a.set_required_min_rx_interval(200'000U, pair.now);
    check_equal(pair.a.detection_time(), std::uint64_t{600'000U},
                "longer detection applies immediately");
    check(pair.a.detection_time() > old_detection,
          "longer detection increases the timeout");
}

void test_end_to_end_reconfiguration_has_no_false_timeout() {
    bfd::SessionConfig a_config =
        config_for(92U, 93U, "198.18.1.1", "198.18.1.2");
    bfd::SessionConfig b_config =
        config_for(93U, 92U, "198.18.1.2", "198.18.1.1");
    a_config.required_min_rx_interval = 100'000U;
    b_config.required_min_rx_interval = 100'000U;
    Pair pair(a_config, b_config);
    pair.bring_up();

    for (bfd::TimePoint now = 1U; now <= 1'000'000U; now += 1'000U) {
        if (now == 10'000U) {
            pair.a.set_desired_min_tx_interval(200'000U, now);
        }
        if (now == 300'000U) {
            pair.a.set_required_min_rx_interval(20'000U, now);
        }

        for (const bfd::Packet& packet : pair.a.tick(now)) {
            pair.deliver_a_to_b(packet);
        }
        for (const bfd::Packet& packet : pair.b.tick(now)) {
            pair.deliver_b_to_a(packet);
        }

        check(pair.a.state() == bfd::State::Up,
              "A never falsely times out during reconfiguration");
        check(pair.b.state() == bfd::State::Up,
              "B never falsely times out during reconfiguration");
    }
}

void test_demand_mode() {
    bfd::SessionConfig a_config =
        config_for(70U, 80U, "10.0.0.1", "10.0.0.2");
    bfd::SessionConfig b_config =
        config_for(80U, 70U, "10.0.0.2", "10.0.0.1");
    a_config.demand = true;
    b_config.demand = true;
    Pair pair(a_config, b_config);
    pair.bring_up();
    check(pair.a.demand_active(), "A demand mode active");
    check(pair.b.demand_active(), "B demand mode active");

    for (bfd::TimePoint time = 100'000; time < 2'000'000;
         time += 100'000) {
        check(pair.a.tick(time).empty(),
              "demand mode sends no periodic packet");
    }

    pair.a.request_poll(2'000'000);
    std::vector<bfd::Packet> probes = pair.a.tick(2'000'000);
    check_equal(probes.size(), std::size_t{1U}, "demand poll sends P");
    check(probes.front().poll, "demand poll has P bit");

    bfd::ReceiveResult response =
        pair.b.receive(probes.front(), 2'000'000);
    check_equal(response.responses.size(), std::size_t{1U},
                "demand peer sends immediate F");
    check(response.responses.front().final, "demand response has F bit");
    check(pair.b.tick(2'100'000).empty(),
          "demand peer returns to silence");

    pair.a.set_demand_mode(false, 2'200'000);
    std::vector<bfd::Packet> async_resume = pair.a.tick(2'200'000);
    check_equal(async_resume.size(), std::size_t{1U},
                "leaving demand mode sends immediately");
    pair.b.receive(async_resume.front(), 2'200'000);
    check(!pair.a.demand_active(), "A returns to asynchronous mode");
    check(!pair.b.demand_active(), "B follows the remote D bit");
}

void test_demand_poll_detection() {
    bfd::SessionConfig a_config =
        config_for(81U, 82U, "10.3.0.1", "10.3.0.2");
    bfd::SessionConfig b_config =
        config_for(82U, 81U, "10.3.0.2", "10.3.0.1");
    a_config.demand = true;
    b_config.demand = true;
    Pair pair(a_config, b_config);
    pair.bring_up();

    pair.a.request_poll(1'000'000);
    check_equal(pair.a.tick(1'000'000).size(), std::size_t{1U},
                "demand detection poll starts");
    check_equal(pair.a.detection_time(), std::uint64_t{150'000U},
                "demand detection uses local transmit rate");

    (void)pair.a.tick(1'149'999);
    check(pair.a.state() == bfd::State::Up,
          "demand session stays Up before poll deadline");
    (void)pair.a.tick(1'150'000);
    check(pair.a.state() == bfd::State::Down,
          "unanswered demand poll times out");
    check(pair.a.diagnostic() ==
              bfd::Diagnostic::ControlDetectionTimeExpired,
          "demand timeout diagnostic");
}

void test_jitter_ranges() {
    check_equal(bfd::Session::jittered_interval(100'000U, 1U, 0.0),
                75'000U, "multiplier 1 lower jitter bound");
    check_equal(bfd::Session::jittered_interval(100'000U, 1U, 1.0),
                90'000U, "multiplier 1 upper jitter bound");
    check_equal(bfd::Session::jittered_interval(100'000U, 3U, 0.0),
                75'000U, "multiplier 3 lower jitter bound");
    check_equal(bfd::Session::jittered_interval(100'000U, 3U, 1.0),
                100'000U, "multiplier 3 upper jitter bound");

    bfd::DeterministicJitterSource first(123U);
    bfd::DeterministicJitterSource second(123U);
    for (int index = 0; index < 16; ++index) {
        const double a = first.next();
        const double b = second.next();
        check(a >= 0.0 && a < 1.0, "jitter value in range");
        check_equal(a, b, "jitter source is deterministic");
    }

    bfd::SessionConfig config =
        config_for(111U, 112U, "10.1.0.1", "10.1.0.2");
    config.desired_min_tx_interval = 100'000U;
    config.detect_mult = 1U;
    config.jitter = [] { return 1.0; };
    bfd::Session one(config);
    one.start(0);
    check_equal(one.tick(0).size(), std::size_t{1U},
                "multiplier-one session starts");
    check_equal(one.next_transmit_time(), bfd::TimePoint{90'000},
                "multiplier one schedules at 90 percent");

    config.detect_mult = 3U;
    config.jitter = [] { return 0.0; };
    bfd::Session three(config);
    three.start(0);
    check_equal(three.tick(0).size(), std::size_t{1U},
                "multiplier-three session starts");
    check_equal(three.next_transmit_time(), bfd::TimePoint{75'000},
                "multiplier three schedules at 75 percent");
}

void test_detection_timeout() {
    bfd::SessionConfig config =
        config_for(121U, 122U, "10.2.0.1", "10.2.0.2");
    bfd::Session session(config);
    session.start(0);

    bfd::Packet peer = remote_packet(bfd::State::Init, 122U, 121U);
    (void)session.on_packet(peer, 1'000);
    check(session.state() == bfd::State::Up, "peer Init brings session Up");

    (void)session.tick(150'999);
    check(session.state() == bfd::State::Up,
          "session stays Up before detection deadline");
    (void)session.tick(151'000);
    check(session.state() == bfd::State::Down,
          "session goes Down at detection deadline");
    check(session.diagnostic() ==
              bfd::Diagnostic::ControlDetectionTimeExpired,
          "timeout diagnostic");
    check(session.tick(151'001).empty(),
          "timeout does not force a packet on every later tick");
}

void test_demultiplexer() {
    bfd::Engine engine;
    bfd::SessionConfig first =
        config_for(101U, 0U, "192.0.2.101", "192.0.2.1", 4784U, 3784U);
    bfd::SessionConfig second =
        config_for(102U, 0U, "192.0.2.102", "192.0.2.2", 4784U, 3784U);
    bfd::Session& first_session = engine.add_session(first);
    (void)engine.add_session(second);

    bfd::Packet initial{};
    initial.state = bfd::State::Down;
    initial.my_discriminator = 901U;
    initial.your_discriminator = 0U;
    initial.desired_min_tx_interval = 50'000U;
    initial.required_min_rx_interval = 50'000U;
    initial.detect_mult = 3U;

    bfd::Delivery by_flow =
        engine.dispatch(initial, bfd::Endpoint{"192.0.2.1", 3784U},
                        bfd::Endpoint{"192.0.2.101", 4784U}, 0);
    check(by_flow.session == &first_session,
          "discriminator-zero packet uses four-tuple");

    initial.your_discriminator = 999U;
    bfd::Delivery by_discriminator =
        engine.dispatch(initial, bfd::Endpoint{"203.0.113.9", 1234U},
                        bfd::Endpoint{"203.0.113.10", 4321U}, 1);
    check(by_discriminator.session == nullptr,
          "unknown nonzero discriminator is not flow-matched");
}

} // namespace

int main() {
    test_codec();
    test_state_machine_restart_guard();
    test_admin_down_isolation();
    test_poll_slow_tx();
    test_poll_fast_rx_delayed_detection();
    test_immediate_parameter_changes();
    test_end_to_end_reconfiguration_has_no_false_timeout();
    test_demand_mode();
    test_demand_poll_detection();
    test_jitter_ranges();
    test_detection_timeout();
    test_demultiplexer();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "all BFD tests passed\n";
    return EXIT_SUCCESS;
}
