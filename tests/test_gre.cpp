#include "gre/codec.hpp"
#include "gre/reorder.hpp"
#include "gre/tunnel.hpp"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <random>
#include <set>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

#define GRE_CHECK(cond)                                                        \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(cond)) {                                                         \
            ++g_failures;                                                      \
            std::cerr << "FAIL " << __FILE__ << ':' << __LINE__                \
                      << " -> " #cond "\n";                                    \
        }                                                                      \
    } while (0)

using gre::GreError;
using gre::GreHeader;
using gre::ReorderConfig;
using gre::ReorderStatus;
using gre::ReorderWindow;
using gre::TunnelConfig;
using gre::TunnelEngine;

std::vector<std::uint8_t> payload_of(std::uint8_t seed, std::size_t length) {
    std::vector<std::uint8_t> p(length);
    for (std::size_t i = 0; i < length; ++i) {
        p[i] = static_cast<std::uint8_t>(seed + static_cast<int>(i) * 7);
    }
    return p;
}

// ---------------------------------------------------------------------------
// RFC 2784 / RFC 2890 codec
// ---------------------------------------------------------------------------

void test_header_combinations() {
    struct Combo { bool c, k, s; std::size_t len; };
    const Combo combos[] = {
        {false, false, false, 4},
        {true,  false, false, 8},
        {false, true,  false, 8},
        {false, false, true,  8},
        {true,  true,  false, 12},
        {true,  false, true,  12},
        {false, true,  true,  12},
        {true,  true,  true,  16},
    };
    for (const auto& combo : combos) {
        GreHeader h;
        h.checksum_present = combo.c;
        h.key_present = combo.k;
        h.sequence_present = combo.s;
        h.protocol_type = 0x0800;
        h.key = 0xDEADBEEFu;
        h.sequence = 0xCAFEBABEu;
        const auto payload = payload_of(0x10, 20);
        const auto packet = gre::encode(h, payload);
        GRE_CHECK(packet.size() == combo.len + 20);

        const auto decoded = gre::decode(packet);
        GRE_CHECK(decoded);
        GRE_CHECK(decoded.header.checksum_present == combo.c);
        GRE_CHECK(decoded.header.key_present == combo.k);
        GRE_CHECK(decoded.header.sequence_present == combo.s);
        GRE_CHECK(decoded.header.protocol_type == 0x0800);
        GRE_CHECK(decoded.payload_length == 20);
        GRE_CHECK(std::memcmp(decoded.payload, payload.data(), 20) == 0);
        if (combo.k) GRE_CHECK(decoded.header.key == 0xDEADBEEFu);
        if (combo.s) GRE_CHECK(decoded.header.sequence == 0xCAFEBABEu);
        if (combo.c) {
            GRE_CHECK(gre::verify_checksum(packet));
            // Recomputing over a valid packet yields zero; the stored value
            // is the complement computed over the zeroed checksum field.
            GRE_CHECK(gre::compute_checksum(packet.data(), packet.size()) == 0);
            auto raw = packet;
            raw[4] = 0;
            raw[5] = 0;
            GRE_CHECK(decoded.header.checksum ==
                      gre::compute_checksum(raw.data(), raw.size()));
        }
    }
}

void test_zero_payload_roundtrip() {
    GreHeader h;
    h.key_present = true;
    h.sequence_present = true;
    h.key = 42;
    h.sequence = 7;
    const auto packet = gre::encode(h, nullptr, 0);
    GRE_CHECK(packet.size() == 12);
    const auto decoded = gre::decode(packet);
    GRE_CHECK(decoded);
    GRE_CHECK(decoded.payload_length == 0);
    GRE_CHECK(decoded.header.key == 42);
    GRE_CHECK(decoded.header.sequence == 7);
}

void test_checksum_odd_length_and_corruption() {
    GreHeader h;
    h.checksum_present = true;
    h.protocol_type = 0x86DD;
    const auto payload = payload_of(0x33, 21);  // odd total length
    auto packet = gre::encode(h, payload);
    GRE_CHECK(gre::verify_checksum(packet));

    auto decoded = gre::decode(packet);
    GRE_CHECK(decoded);
    GRE_CHECK(decoded.header.protocol_type == 0x86DD);

    packet[packet.size() - 1] ^= 0x01;
    decoded = gre::decode(packet);
    GRE_CHECK(!decoded);
    GRE_CHECK(decoded.error == GreError::kBadChecksum);

    // Corrupting the stored checksum itself must also fail.
    auto packet2 = gre::encode(h, payload);
    packet2[4] ^= 0xFF;
    GRE_CHECK(gre::decode(packet2).error == GreError::kBadChecksum);

    // Without C flag there is no checksum field to validate.
    GreHeader h2;
    h2.protocol_type = 0x0800;
    auto packet3 = gre::encode(h2, payload);
    packet3[packet3.size() - 1] ^= 0x01;
    GRE_CHECK(gre::decode(packet3));
}

void test_malformed_packets() {
    GRE_CHECK(gre::decode(nullptr, 0).error == GreError::kTruncated);
    const std::vector<std::uint8_t> tiny = {0x00, 0x00};
    GRE_CHECK(gre::decode(tiny).error == GreError::kTruncated);

    auto make_flags = [](std::uint16_t fv) {
        return std::vector<std::uint8_t>{
            static_cast<std::uint8_t>(fv >> 8),
            static_cast<std::uint8_t>(fv & 0xFF),
            0x08, 0x00};
    };

    // Non-zero version (low 3 bits).
    GRE_CHECK(gre::decode(make_flags(0x0001)).error == GreError::kBadVersion);
    GRE_CHECK(gre::decode(make_flags(0x0007)).error == GreError::kBadVersion);

    // Forbidden reserved/flag bits: R (bit14), bits 9..5 and high reserved.
    GRE_CHECK(gre::decode(make_flags(0x4000)).error == GreError::kReservedBitsSet);
    GRE_CHECK(gre::decode(make_flags(0x0400)).error == GreError::kReservedBitsSet);
    GRE_CHECK(gre::decode(make_flags(0x0010)).error == GreError::kReservedBitsSet);
    GRE_CHECK(gre::decode(make_flags(0x0008)).error == GreError::kReservedBitsSet);

    // Flags set but packet truncated before the declared option fields.
    auto truncated = make_flags(gre::kFlagChecksum | gre::kFlagKey |
                                gre::kFlagSequence);
    truncated.resize(10, 0);  // full header needs 16 bytes
    GRE_CHECK(gre::decode(truncated).error == GreError::kTruncated);

    auto truncated_s = make_flags(gre::kFlagSequence);
    truncated_s.resize(7, 0);
    GRE_CHECK(gre::decode(truncated_s).error == GreError::kTruncated);

    // C flag present but Reserved1 non-zero (checksum repaired first).
    GreHeader h;
    h.checksum_present = true;
    auto packet = gre::encode(h, payload_of(1, 4));
    packet[6] = 0x01;
    packet[4] = 0;
    packet[5] = 0;
    const auto fixed = gre::compute_checksum(packet.data(), packet.size());
    packet[4] = static_cast<std::uint8_t>(fixed >> 8);
    packet[5] = static_cast<std::uint8_t>(fixed & 0xFF);
    GRE_CHECK(gre::decode(packet).error == GreError::kReservedBitsSet);
}

// ---------------------------------------------------------------------------
// Reorder sliding window
// ---------------------------------------------------------------------------

void test_in_order_delivery() {
    ReorderWindow window(ReorderConfig{8, 1000});
    for (std::uint32_t seq = 0; seq < 10; ++seq) {
        auto p = payload_of(static_cast<std::uint8_t>(seq), 3);
        auto r = window.ingest(1, seq, p, 0);
        GRE_CHECK(r.status == ReorderStatus::kDelivered);
        GRE_CHECK(r.delivered.size() == 1);
        GRE_CHECK(r.delivered[0].sequence == seq);
        GRE_CHECK(r.delivered[0].payload == p);
        GRE_CHECK(r.lost == 0);
    }
    GRE_CHECK(window.stats().duplicates == 0);
}

void test_buffered_reorder_and_replay() {
    ReorderWindow window(ReorderConfig{8, 1000});
    GRE_CHECK(window.ingest(9, 0, payload_of(0, 1), 0).status ==
              ReorderStatus::kDelivered);

    auto rb = window.ingest(9, 2, payload_of(2, 1), 1);
    GRE_CHECK(rb.status == ReorderStatus::kBuffered);
    GRE_CHECK(rb.delivered.empty());
    GRE_CHECK(window.buffered_count(9) == 1);

    GRE_CHECK(window.ingest(9, 0, payload_of(0, 1), 1).status ==
              ReorderStatus::kDuplicate);
    GRE_CHECK(window.ingest(9, 2, payload_of(2, 1), 2).status ==
              ReorderStatus::kDuplicate);

    auto rd = window.ingest(9, 1, payload_of(1, 1), 3);
    GRE_CHECK(rd.status == ReorderStatus::kDelivered);
    GRE_CHECK(rd.delivered.size() == 2);
    GRE_CHECK(rd.delivered[0].sequence == 1);
    GRE_CHECK(rd.delivered[1].sequence == 2);
    GRE_CHECK(window.buffered_count(9) == 0);
    GRE_CHECK(window.stats().duplicates == 2);
}

void test_window_overflow_loss() {
    ReorderConfig cfg;
    cfg.max_window_size = 3;
    cfg.timeout_ticks = 100000;
    ReorderWindow window(cfg);

    window.ingest(5, 100, payload_of(0, 1), 0);  // base = 101
    // seq 106 tolerates at most 3 missing numbers; 101..105 are 5 -> overflow.
    auto r = window.ingest(5, 106, payload_of(6, 1), 1);
    GRE_CHECK(r.status == ReorderStatus::kOverflow);
    GRE_CHECK(r.lost == 5);  // 101..105
    GRE_CHECK(r.delivered.size() == 1);
    GRE_CHECK(r.delivered[0].sequence == 106);

    GRE_CHECK(window.ingest(5, 102, payload_of(2, 1), 2).status ==
              ReorderStatus::kDuplicate);
    GRE_CHECK(window.ingest(5, 105, payload_of(5, 1), 2).status ==
              ReorderStatus::kDuplicate);

    auto next = window.ingest(5, 107, payload_of(7, 1), 3);
    GRE_CHECK(next.status == ReorderStatus::kDelivered);
    GRE_CHECK(next.delivered[0].sequence == 107);
    GRE_CHECK(window.stats().lost_packets == 5);
    GRE_CHECK(window.stats().overflow_drops == 1);
}

void test_sequence_wraparound() {
    ReorderWindow window(ReorderConfig{16, 100000});
    const std::uint32_t near_max = 0xFFFFFFFFu - 3;
    window.ingest(7, near_max, payload_of(0, 1), 0);
    window.ingest(7, near_max + 1, payload_of(1, 1), 0);
    window.ingest(7, near_max + 2, payload_of(2, 1), 0);
    window.ingest(7, near_max + 3, payload_of(3, 1), 0);

    auto wrap = window.ingest(7, 0u, payload_of(4, 1), 1);
    GRE_CHECK(wrap.delivered[0].sequence == 0);
    auto buf = window.ingest(7, 2u, payload_of(6, 1), 2);
    GRE_CHECK(buf.status == ReorderStatus::kBuffered);
    auto one = window.ingest(7, 1u, payload_of(5, 1), 3);
    GRE_CHECK(one.status == ReorderStatus::kDelivered);
    GRE_CHECK(one.delivered.size() == 2);
    GRE_CHECK(one.delivered[0].sequence == 1);
    GRE_CHECK(one.delivered[1].sequence == 2);

    // Overflow across the wrap boundary.
    auto jump = window.ingest(7, 30u, payload_of(30, 1), 4);
    GRE_CHECK(jump.status == ReorderStatus::kOverflow);
    GRE_CHECK(jump.lost == 27);  // 3..29
    GRE_CHECK(jump.delivered[0].sequence == 30);
    GRE_CHECK(window.stats().lost_packets == 27);
}

void test_virtual_clock_timeout() {
    ReorderWindow window(ReorderConfig{64, 10});
    window.ingest(3, 0, payload_of(0, 1), 100);
    auto buffered = window.ingest(3, 2, payload_of(2, 1), 100);
    GRE_CHECK(buffered.status == ReorderStatus::kBuffered);

    auto idle = window.poll(109);
    GRE_CHECK(idle.delivered.empty());
    GRE_CHECK(!idle.timeout_advanced);

    // At tick 110 the oldest buffered packet (arrived tick 100) reaches the
    // timeout: gap seq 1 is declared lost, then seq 2 drains in order.
    auto expired = window.poll(110);
    GRE_CHECK(expired.timeout_advanced);
    GRE_CHECK(expired.status == ReorderStatus::kTimeoutLoss);
    GRE_CHECK(expired.lost == 1);
    GRE_CHECK(expired.delivered.size() == 1);
    GRE_CHECK(expired.delivered[0].sequence == 2);
    GRE_CHECK(window.buffered_count(3) == 0);
    GRE_CHECK(window.stats().timeout_advances == 1);

    // Timeout also triggers on the ingest path on a fresh stream.
    ReorderWindow window2(ReorderConfig{64, 10});
    window2.ingest(4, 0, payload_of(0, 1), 0);       // base -> 1
    GRE_CHECK(window2.ingest(4, 2, payload_of(2, 1), 100).status ==
              ReorderStatus::kBuffered);             // gap at seq 1
    GRE_CHECK(window2.ingest(4, 3, payload_of(3, 1), 100).status ==
              ReorderStatus::kBuffered);
    auto later = window2.ingest(4, 4, payload_of(4, 1), 110);
    GRE_CHECK(later.timeout_advanced);
    GRE_CHECK(later.lost == 1);  // seq 1 timed out
    GRE_CHECK(later.delivered.size() == 3);
    GRE_CHECK(later.delivered[0].sequence == 2);
    GRE_CHECK(later.delivered[1].sequence == 3);
    GRE_CHECK(later.delivered[2].sequence == 4);
}

void test_multi_key_interleaving() {
    ReorderWindow window(ReorderConfig{8, 100000});
    // Two tenants arrive interleaved and independently out of order.
    GRE_CHECK(window.ingest(100, 0, payload_of(1, 1), 0).status ==
              ReorderStatus::kDelivered);
    GRE_CHECK(window.ingest(200, 0, payload_of(2, 1), 0).status ==
              ReorderStatus::kDelivered);
    GRE_CHECK(window.ingest(100, 2, payload_of(1, 2), 1).status ==
              ReorderStatus::kBuffered);
    GRE_CHECK(window.ingest(200, 1, payload_of(2, 1), 1).status ==
              ReorderStatus::kDelivered);
    auto key100 = window.ingest(100, 1, payload_of(1, 1), 2);
    GRE_CHECK(key100.delivered.size() == 2);
    GRE_CHECK(key100.delivered[0].key == 100);
    GRE_CHECK(key100.delivered[1].key == 100);
    GRE_CHECK(key100.delivered[0].sequence == 1);
    GRE_CHECK(key100.delivered[1].sequence == 2);
    GRE_CHECK(window.buffered_count(100) == 0);
    GRE_CHECK(window.buffered_count(200) == 0);
    GRE_CHECK(window.stats().active_keys == 2);

    // The same sequence number under different keys is never a duplicate.
    auto a = window.ingest(100, 3, payload_of(1, 3), 3);
    auto b = window.ingest(200, 2, payload_of(2, 2), 3);
    GRE_CHECK(a.delivered[0].sequence == 3);
    GRE_CHECK(b.delivered[0].sequence == 2);
    GRE_CHECK(a.delivered[0].key == 100);
    GRE_CHECK(b.delivered[0].key == 200);
}

// Randomized invariant test: every delivered stream must be strictly
// increasing in mod-2^32 order from each key's current frontier.
void test_randomized_zero_misorder() {
    std::mt19937 rng(0xC0FFEEu);
    std::uniform_int_distribution<std::uint32_t> key_dist(1, 4);
    std::uniform_int_distribution<int> skip_dist(0, 6);
    std::uniform_int_distribution<int> rollback_dist(0, 9);

    ReorderConfig cfg;
    cfg.max_window_size = 5;
    cfg.timeout_ticks = 50;
    ReorderWindow window(cfg);

    struct KeyProgress {
        bool initialized = false;
        std::uint32_t next_expected = 0;
        std::set<std::uint32_t> delivered;
    };
    KeyProgress progress[5]{};

    auto check_stream = [&](const gre::ReorderResult& result) {
        for (const auto& event : result.delivered) {
            auto& p = progress[event.key];
            GRE_CHECK(p.initialized);
            GRE_CHECK(p.delivered.count(event.sequence) == 0);
            // The engine only delivers in strict order; a jump here means the
            // gap was force-advanced (overflow/timeout), which the caller
            // already observed via result.lost / timeout_advanced.
            GRE_CHECK(event.sequence >= p.next_expected ||
                      p.delivered.empty());
            p.delivered.insert(event.sequence);
            p.next_expected = event.sequence + 1;
        }
    };

    std::uint64_t tick = 0;
    for (int iteration = 0; iteration < 20000; ++iteration) {
        tick += 1;
        if ((iteration % 7) == 0) {
            check_stream(window.poll(tick));
        }

        const std::uint32_t key = key_dist(rng);
        auto& p = progress[key];
        std::uint32_t seq;
        if (!p.initialized || rollback_dist(rng) == 0) {
            // Replay an old number (or start a fresh stream) on purpose.
            seq = p.initialized
                      ? static_cast<std::uint32_t>(p.next_expected - 1 -
                                                    (rng() % 3))
                      : 0;
        } else {
            seq = p.next_expected +
                  static_cast<std::uint32_t>(skip_dist(rng));
        }

        auto result = window.ingest(
            key, seq, payload_of(static_cast<std::uint8_t>(seq), 2), tick);
        if (!p.initialized) {
            GRE_CHECK(result.delivered.size() == 1);
            GRE_CHECK(result.delivered[0].sequence == seq);
            p.initialized = true;
            p.next_expected = seq + 1;
            p.delivered.insert(seq);
            continue;
        }
        check_stream(result);
    }

    // Drain everything remaining via timeout advancement.
    check_stream(window.poll(tick + cfg.timeout_ticks + 1));
    GRE_CHECK(window.buffered_count(1) == 0);
    GRE_CHECK(window.buffered_count(2) == 0);
    GRE_CHECK(window.buffered_count(3) == 0);
    GRE_CHECK(window.buffered_count(4) == 0);

    const auto& s = window.stats();
    GRE_CHECK(s.delivered ==
              static_cast<std::uint64_t>(progress[1].delivered.size() +
                                         progress[2].delivered.size() +
                                         progress[3].delivered.size() +
                                         progress[4].delivered.size()));
    GRE_CHECK(s.received == 20000);
    // Every received packet is accounted for exactly once.
    GRE_CHECK(s.delivered + s.duplicates == s.received);
    GRE_CHECK(s.lost_packets >= s.overflow_drops);
    GRE_CHECK(s.timeout_advances > 0);
}

// ---------------------------------------------------------------------------
// Integrated tunnel engine
// ---------------------------------------------------------------------------

GreHeader full_header(std::uint32_t key, std::uint32_t seq) {
    GreHeader h;
    h.checksum_present = true;
    h.key_present = true;
    h.sequence_present = true;
    h.protocol_type = 0x0800;
    h.key = key;
    h.sequence = seq;
    return h;
}

void test_engine_end_to_end() {
    TunnelConfig config;
    config.reorder.max_window_size = 3;
    config.reorder.timeout_ticks = 100000;
    TunnelEngine engine(config);

    const std::uint32_t key_a = 0x0A0A0A0Au;
    const std::uint32_t key_b = 0x0B0B0B0Bu;

    auto feed = [&](std::uint32_t key, std::uint32_t seq, std::uint64_t tick) {
        auto packet = gre::encode(
            full_header(key, seq),
            payload_of(static_cast<std::uint8_t>(seq & 0xFF), 5));
        return engine.ingress(packet, tick);
    };

    auto r0 = feed(key_a, 0, 1);
    GRE_CHECK(r0.accepted);
    GRE_CHECK(r0.reorder.delivered.size() == 1);
    GRE_CHECK(r0.reorder.delivered[0].sequence == 0);

    GRE_CHECK(feed(key_a, 2, 2).reorder.status == ReorderStatus::kBuffered);
    auto rb0 = feed(key_b, 0, 3);
    GRE_CHECK(rb0.reorder.delivered.size() == 1);
    GRE_CHECK(rb0.reorder.delivered[0].key == key_b);

    auto ra1 = feed(key_a, 1, 4);
    GRE_CHECK(ra1.reorder.delivered.size() == 2);
    GRE_CHECK(ra1.reorder.delivered[0].sequence == 1);
    GRE_CHECK(ra1.reorder.delivered[1].sequence == 2);

    // Overflow through the full parse + reorder pipeline.
    auto jump = feed(key_a, 10, 5);
    GRE_CHECK(jump.reorder.status == ReorderStatus::kOverflow);
    GRE_CHECK(jump.reorder.lost == 7);  // 3..9

    // Packets without the S flag bypass the reorder window entirely.
    GreHeader passthrough_header;
    passthrough_header.key_present = true;
    passthrough_header.key = key_a;
    passthrough_header.protocol_type = 0x0800;
    auto pass_packet = gre::encode(passthrough_header, payload_of(99, 4));
    auto pass = engine.ingress(pass_packet, 6);
    GRE_CHECK(pass.accepted);
    GRE_CHECK(pass.passthrough.size() == 1);
    GRE_CHECK(pass.passthrough[0].key == key_a);
    GRE_CHECK(pass.passthrough[0].payload == payload_of(99, 4));

    // Corrupted packet is rejected before touching the reorder state.
    auto bad = gre::encode(full_header(key_b, 1), payload_of(1, 4));
    bad[bad.size() - 1] ^= 0xFF;
    auto rejected = engine.ingress(bad, 7);
    GRE_CHECK(!rejected.accepted);
    GRE_CHECK(rejected.parse_error == GreError::kBadChecksum);

    const auto& stats = engine.stats();
    GRE_CHECK(stats.checksum_failures == 1);
    GRE_CHECK(stats.parse_failures == 1);
    GRE_CHECK(stats.non_sequence_packets == 1);
    GRE_CHECK(stats.reorder.lost_packets == 7);
}

void test_engine_wraparound_multi_key() {
    TunnelEngine engine(TunnelConfig{});
    const std::uint32_t key = 777;
    std::uint32_t seq = 0xFFFFFFFDu;
    std::uint32_t expected = seq;
    for (int i = 0; i < 6; ++i) {
        auto packet = gre::encode(
            full_header(key, seq),
            payload_of(static_cast<std::uint8_t>(seq & 0xFF), 3));
        auto result = engine.ingress(packet, static_cast<std::uint64_t>(i));
        GRE_CHECK(result.accepted);
        GRE_CHECK(result.reorder.delivered.size() == 1);
        GRE_CHECK(result.reorder.delivered[0].sequence == expected);
        ++seq;
        ++expected;
    }
}

}  // namespace

int main() {
    test_header_combinations();
    test_zero_payload_roundtrip();
    test_checksum_odd_length_and_corruption();
    test_malformed_packets();
    test_in_order_delivery();
    test_buffered_reorder_and_replay();
    test_window_overflow_loss();
    test_sequence_wraparound();
    test_virtual_clock_timeout();
    test_multi_key_interleaving();
    test_randomized_zero_misorder();
    test_engine_end_to_end();
    test_engine_wraparound_multi_key();

    std::cout << "GRE tests: " << (g_checks - g_failures) << '/' << g_checks
              << " checks passed\n";
    if (g_failures != 0) {
        std::cout << g_failures << " FAILURES\n";
        return 1;
    }
    std::cout << "ALL TESTS PASSED\n";
    return 0;
}
