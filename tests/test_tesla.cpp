// Self-contained TESLA engine unit tests (C++17, standard library only).
// Build: see CMakeLists.txt or build.sh.

#include "tesla/tesla.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace tesla;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                      \
    do {                                                                                      \
        ++g_checks;                                                                           \
        if (!(condition)) {                                                                   \
            ++g_failures;                                                                     \
            std::printf("  [FAIL] %s:%d  CHECK(%s)\n", __FILE__, __LINE__, #condition);      \
        }                                                                                     \
    } while (0)

struct TestCase {
    const char* name;
    void (*function)();
};

std::vector<TestCase>& testCases() {
    static std::vector<TestCase> cases;
    return cases;
}

struct TestRegistrar {
    TestRegistrar(const char* name, void (*function)()) {
        testCases().push_back({name, function});
    }
};

#define TESLA_TEST(name)                                                                      \
    static void name();                                                                       \
    static TestRegistrar registrar_##name(#name, name);                                      \
    static void name()

Key testSeed() {
    return Sha256::hash(std::string("tesla-test-deterministic-seed-v1"));
}

Key fillKey(uint8_t value) {
    Key key{};
    key.fill(value);
    return key;
}

Params makeParams(uint32_t N, uint32_t d, uint8_t mac_len, Time t0, Time t_int,
                  const Key& k0) {
    Params params;
    params.N = N;
    params.d = d;
    params.mac_len = mac_len;
    params.T_0 = t0;
    params.T_int = t_int;
    params.K0 = k0;
    return params;
}

constexpr Time kDefaultInterval = 1000;

Time packetArrival(uint32_t interval, int64_t offset = 50) {
    return static_cast<Time>(interval) * kDefaultInterval + offset;
}

struct TestEnv {
    KeyChain chain;
    Params params;
    Sender sender;

    TestEnv(uint32_t N = 16, uint32_t d = 2, uint8_t mac_len = 10,
            Time t0 = 0, Time t_int = kDefaultInterval,
            const Key& seed = testSeed())
        : chain(KeyChain::build(N, seed)),
          params(makeParams(N, d, mac_len, t0, t_int, chain.key(0))),
          sender(params, chain) {}

    Receiver makeReceiver(ReceiverConfig config = ReceiverConfig{}) const {
        return Receiver(params, config);
    }

    ByteVector frame(uint32_t interval, uint32_t seq,
                     const std::string& payload) const {
        return sender.seal(interval, seq, payload);
    }
};

struct Collector {
    std::map<std::pair<uint32_t, uint32_t>, std::string> accepted;
    std::vector<std::pair<uint32_t, uint32_t>> tampered;

    void absorb(uint32_t interval, uint32_t seq, const std::string& payload,
                const ProcessReport& report) {
        if (report.verdict == PacketVerdict::Authenticated) {
            accepted[std::make_pair(interval, seq)] = payload;
        }
        for (const AuthenticatedMessage& message : report.bulk_authenticated) {
            accepted[std::make_pair(message.interval, message.seq)] =
                toString(message.payload);
        }
        for (const TamperedPacket& packet : report.bulk_tampered) {
            tampered.push_back({packet.interval, packet.seq});
        }
    }
};

ProcessReport deliver(Receiver& receiver, const TestEnv& env, uint32_t interval,
                      uint32_t seq, const std::string& payload, Time now,
                      Collector* collector = nullptr) {
    ByteVector wire = env.frame(interval, seq, payload);
    ProcessReport report = receiver.process(wire, now);
    if (collector != nullptr) {
        collector->absorb(interval, seq, payload, report);
    }
    return report;
}

} // namespace

// ---------------------------------------------------------------------------
// 1. Built-in SHA-256 / HMAC-SHA256 known-answer vectors
// ---------------------------------------------------------------------------

TESLA_TEST(test_sha256_and_hmac_vectors) {
    CHECK(hexEncode(Sha256::hash(std::string(""))) ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(hexEncode(Sha256::hash(std::string("abc"))) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    std::string million_a(1'000'000, 'a');
    CHECK(hexEncode(Sha256::hash(million_a)) ==
          "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

    ByteVector hmac_key(20, 0x0b);
    CHECK(hexEncode(hmacSha256(hmac_key, toBytes("Hi There"))) ==
          "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");

    CHECK(hexEncode(hmacSha256(
              toBytes("key"),
              toBytes("The quick brown fox jumps over the lazy dog"))) ==
          "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8");

    Key mac_key = fillKey(0x01);
    ByteVector tag8 = truncatedHmacSha256(mac_key, toBytes("abc"), 8);
    Sha256Digest full = hmacSha256(mac_key, toBytes("abc"));
    CHECK(tag8.size() == 8u);
    CHECK(std::equal(tag8.begin(), tag8.end(), full.begin()));

    Key altered = full;
    altered[0] = static_cast<uint8_t>(altered[0] ^ 0x01u);
    CHECK(constantTimeEquals(full.data(), full.data(), CHAIN_KEY_SIZE));
    CHECK(!constantTimeEquals(full.data(), altered.data(), CHAIN_KEY_SIZE));

    ByteVector decoded = hexDecode("00ffAB");
    CHECK(decoded.size() == 3u);
    CHECK(decoded[0] == 0x00 && decoded[1] == 0xff && decoded[2] == 0xab);
    CHECK(hexEncode(hexDecode(hexEncode(full))) == hexEncode(full));
}

// ---------------------------------------------------------------------------
// 2. Bootstrap parameter validation
// ---------------------------------------------------------------------------

TESLA_TEST(test_param_validation) {
    Params valid = makeParams(8, 2, 10, 0, 1000, fillKey(0x11));
    std::string error;
    CHECK(valid.validate(&error));

    Params bad = valid;
    bad.N = 0;
    CHECK(!bad.validate(&error));
    bad = valid;
    bad.N = MAX_CHAIN_LENGTH + 1;
    CHECK(!bad.validate(&error));
    bad = valid;
    bad.T_int = 0;
    CHECK(!bad.validate(&error));
    bad = valid;
    bad.T_int = -1;
    CHECK(!bad.validate(&error));
    bad = valid;
    bad.T_0 = -1;
    CHECK(!bad.validate(&error));
    bad = valid;
    bad.d = 0;
    CHECK(!bad.validate(&error));
    bad = valid;
    bad.d = 9; // d > N
    CHECK(!bad.validate(&error));
    bad = valid;
    bad.mac_len = 0;
    CHECK(!bad.validate(&error));
    bad = valid;
    bad.mac_len = 33;
    CHECK(!bad.validate(&error));

    bad = valid;
    bad.T_0 = std::numeric_limits<Time>::max();
    bad.T_int = 1;
    bad.N = 16;
    bad.d = 2;
    CHECK(!bad.validate(&error));

    bad = valid;
    bad.T_0 = 0;
    bad.T_int = std::numeric_limits<Time>::max();
    bad.N = 1;
    bad.d = 1;
    CHECK(!bad.validate(&error));

    bool threw = false;
    try {
        ReceiverConfig config;
        config.clock_skew_bound = -1;
        Receiver receiver(valid, config);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);

    Receiver receiver(valid);
    threw = false;
    try {
        receiver.setClockSkewBound(-10);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);

    KeyChain correct_chain = KeyChain::build(8, fillKey(0x22));
    Params wrong_commitment = valid;
    wrong_commitment.K0 = fillKey(0x33);
    threw = false;
    try {
        Sender sender(wrong_commitment, correct_chain);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);

    threw = false;
    try {
        Sender sender(valid, KeyChain::build(7, fillKey(0x44)));
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

// ---------------------------------------------------------------------------
// 3. Domain-separated F / F' key chain consistency
// ---------------------------------------------------------------------------

TESLA_TEST(test_domain_separation_chain) {
    const uint32_t N = 12;
    const Key seed = Sha256::hash(std::string("domain-separation-seed"));
    KeyChain chain = KeyChain::build(N, seed);

    CHECK(chain.key(N) == seed);
    for (uint32_t j = N; j >= 1; --j) {
        ByteVector material{0x00};
        const Key& next = chain.key(j);
        material.insert(material.end(), next.begin(), next.end());
        Key expected = Sha256::hash(material);
        CHECK(chain.key(j - 1) == expected);
        CHECK(chainF(chain.key(j)) == expected);
    }

    for (uint32_t i = 0; i <= N; ++i) {
        ByteVector prime_material{0x01};
        const Key& chain_key = chain.key(i);
        prime_material.insert(prime_material.end(), chain_key.begin(), chain_key.end());
        Key expected_prime = Sha256::hash(prime_material);
        CHECK(chain.macKey(i) == expected_prime);
        CHECK(chainFPrime(chain_key) == expected_prime);
        // Domain separation must keep chain values distinct from MAC keys.
        CHECK(!(chain.macKey(i) == chain.key(i)));
        CHECK(!(chainF(chain_key) == chainFPrime(chain_key)));
    }

    Params params = makeParams(N, 2, 10, 0, 1000, chain.key(0));
    Sender sender(params, chain);
    Receiver receiver(params);
    ByteVector wire = sender.seal(0, 0, std::string("domain-check"));
    ProcessReport report = receiver.process(wire, 10);
    CHECK(report.verdict == PacketVerdict::Authenticated);
}

// ---------------------------------------------------------------------------
// 4. Binary wire format: big-endian fields, layout and decode errors
// ---------------------------------------------------------------------------

TESLA_TEST(test_wire_format_big_endian) {
    const Key disclosed = fillKey(0x77);
    const ByteVector tag(10, 0xAB);
    const ByteVector payload = toBytes("payload");
    ByteVector wire = encodeFrame(0x01020304u, 0x05060708u, FLAG_KEY_ZERO, 10,
                                   tag, disclosed, payload);

    CHECK(wire.size() == PREFIX_SIZE + 10 + CHAIN_KEY_SIZE + payload.size());
    CHECK(wire[0] == 0x01 && wire[1] == 0x02 && wire[2] == 0x03 &&
          wire[3] == 0x04);
    CHECK(wire[4] == 0x05 && wire[5] == 0x06 && wire[6] == 0x07 &&
          wire[7] == 0x08);
    CHECK(wire[8] == TESLA_FRAME_VERSION);
    CHECK(wire[9] == FLAG_KEY_ZERO);
    CHECK(wire[10] == 10);
    CHECK(wire[11] == 0);
    CHECK(std::equal(tag.begin(), tag.end(), wire.begin() + PREFIX_SIZE));
    CHECK(std::equal(disclosed.begin(), disclosed.end(),
                     wire.begin() + PREFIX_SIZE + 10));
    CHECK(toString(ByteVector(wire.begin() + PREFIX_SIZE + 10 + CHAIN_KEY_SIZE,
                              wire.end())) == "payload");

    DecodeResult decoded = decodeFrame(wire);
    CHECK(decoded.ok);
    CHECK(decoded.frame.interval == 0x01020304u);
    CHECK(decoded.frame.seq == 0x05060708u);
    CHECK(decoded.frame.mac_len == 10);
    CHECK(decoded.frame.key_zero);
    CHECK(decoded.frame.flags == FLAG_KEY_ZERO);
    CHECK(decoded.frame.tag == tag);
    CHECK(decoded.frame.disclosed_key == disclosed);
    CHECK(decoded.frame.payload == payload);

    CHECK(!decodeFrame(ByteVector(5, 0)).ok);
    ByteVector truncated = wire;
    truncated.resize(wire.size() - 40);
    CHECK(!decodeFrame(truncated).ok);
    ByteVector bad_version = wire;
    bad_version[8] = 9;
    CHECK(!decodeFrame(bad_version).ok);

    TestEnv env(8, 2, 10);
    ByteVector mismatched_mac_len = env.frame(0, 0, "x");
    Receiver receiver10(env.params); // mac_len == 10, frame is 10 -> ok path
    CHECK(receiver10.process(mismatched_mac_len, 1).verdict ==
          PacketVerdict::Authenticated);
    Params mac8 = env.params;
    mac8.mac_len = 8; // receiver bootstrap expects 8 while frame carries 10
    Receiver receiver8(mac8);
    ProcessReport report = receiver8.process(mismatched_mac_len, 1);
    CHECK(report.reason == DropReason::MacLengthMismatch);
}

// ---------------------------------------------------------------------------
// 5. Safe-arrival arithmetic unit checks (strict inequality / overflow)
// ---------------------------------------------------------------------------

TESLA_TEST(test_safe_arrival_arithmetic) {
    // T_0=0, T_int=1000, d=2, i=0 -> boundary 2000; gate is strict.
    CHECK(safeArrivalCondition(0, 0, 0, 1000, 0, 2));
    CHECK(safeArrivalCondition(1999, 0, 0, 1000, 0, 2));
    CHECK(!safeArrivalCondition(2000, 0, 0, 1000, 0, 2)); // exactly equal
    CHECK(!safeArrivalCondition(2001, 0, 0, 1000, 0, 2));

    // D_t shifts the left side.
    // 1900 + 100 == 2000 == boundary -> strict gate blocks at equality.
    CHECK(!safeArrivalCondition(1900, 100, 0, 1000, 0, 2));
    CHECK(safeArrivalCondition(1899, 100, 0, 1000, 0, 2));

    // Large attacker-controlled interval stays within uint64 arithmetic.
    CHECK(safeArrivalCondition(0, 0, 0, 1000, 4'000'000'000u, 2));

    // Invalid / negative inputs fail closed.
    CHECK(!safeArrivalCondition(-1, 0, 0, 1000, 0, 1));
    CHECK(!safeArrivalCondition(0, -1, 0, 1000, 0, 1));
    CHECK(!safeArrivalCondition(0, 0, -1, 1000, 0, 1));
    CHECK(!safeArrivalCondition(0, 0, 0, 0, 0, 1));
    CHECK(!safeArrivalCondition(0, 0, 0, 1000, 0, 0));
}

// ---------------------------------------------------------------------------
// 6. Timing gate: crossing the disclosure boundary (equality included)
//    hard-blocks forged/late packets before buffering or crypto trust.
// ---------------------------------------------------------------------------

TESLA_TEST(test_timing_gate_boundary_hard_block) {
    TestEnv env(16, 2, 10, /*t0=*/0, /*tint=*/1000);
    ByteVector frame_i3 = env.frame(3, 0, "interval-three-payload");
    // Boundary for i=3, d=2: T_0 + (3+2)*1000 = 5000.

    {
        Receiver receiver = env.makeReceiver();
        ProcessReport report = receiver.process(frame_i3, 4999);
        CHECK(report.verdict == PacketVerdict::Staged);
        CHECK(receiver.bufferedCount() == 1);
        CHECK(receiver.anchorIndex() == 1); // genuine K1 disclosure verified
    }
    {
        Receiver receiver = env.makeReceiver();
        ProcessReport report = receiver.process(frame_i3, 5000); // exact edge
        CHECK(report.verdict == PacketVerdict::Dropped);
        CHECK(report.reason == DropReason::UnsafeArrivalTime);
        CHECK(receiver.bufferedCount() == 0);
        CHECK(receiver.bufferedIntervalCount() == 0);
        CHECK(receiver.anchorIndex() == 0);
        CHECK(receiver.stats().drops_unsafe_time == 1);
    }
    {
        Receiver receiver = env.makeReceiver();
        ProcessReport report = receiver.process(frame_i3, 5001);
        CHECK(report.reason == DropReason::UnsafeArrivalTime);
        CHECK(receiver.bufferedCount() == 0);
    }
    {
        Receiver receiver = env.makeReceiver();
        ProcessReport report = receiver.process(frame_i3, -1);
        CHECK(report.reason == DropReason::UnsafeArrivalTime);
    }

    // Clock skew bound D_t=100 moves the equality edge to now == 4900.
    {
        ReceiverConfig config;
        config.clock_skew_bound = 100;
        Receiver receiver(env.params, config);
        CHECK(receiver.process(frame_i3, 4899).verdict == PacketVerdict::Staged);
    }
    {
        ReceiverConfig config;
        config.clock_skew_bound = 100;
        Receiver receiver(env.params, config);
        ProcessReport report = receiver.process(frame_i3, 4900);
        CHECK(report.reason == DropReason::UnsafeArrivalTime);
        CHECK(receiver.bufferedCount() == 0);
    }

    // An attacker-forged frame (random key/tag) at/after the boundary is
    // hard-blocked by the time gate with no buffer insertion and no chain work.
    {
        Key forged_key = fillKey(0xee);
        ByteVector forged_tag(10, 0x00);
        ByteVector forged = encodeFrame(3, 4242, 0, 10, forged_tag, forged_key,
                                        toBytes("forged-after-disclosure"));
        Receiver receiver = env.makeReceiver();
        ProcessReport report = receiver.process(forged, 5000);
        CHECK(report.reason == DropReason::UnsafeArrivalTime);
        CHECK(receiver.bufferedCount() == 0);
        CHECK(receiver.anchorIndex() == 0);
        CHECK(receiver.stats().frames_received == 1);
    }

    // Non-zero T_0 shifts the boundary accordingly.
    TestEnv shifted(16, 2, 10, /*t0=*/10000, /*tint=*/1000);
    ByteVector shifted_frame = shifted.frame(3, 0, "shifted");
    {
        Receiver receiver = shifted.makeReceiver();
        CHECK(receiver.process(shifted_frame, 14999).verdict ==
              PacketVerdict::Staged); // boundary = 10000 + 5000 = 15000
    }
    {
        Receiver receiver = shifted.makeReceiver();
        CHECK(receiver.process(shifted_frame, 15000).reason ==
              DropReason::UnsafeArrivalTime);
    }
}

// ---------------------------------------------------------------------------
// 7. MAC tamper detection (immediate + retroactive sweep) and replay rejection
// ---------------------------------------------------------------------------

TESLA_TEST(test_tamper_detection_and_replay) {
    TestEnv env(8, 2, /*mac_len=*/8);
    Receiver receiver = env.makeReceiver();

    // Corrupt the tag of an interval-0 packet: K0 is already the anchor.
    ByteVector f0_tag = env.frame(0, 7, "zero-interval");
    f0_tag[PREFIX_SIZE] ^= 0x01;
    ProcessReport tag_tamper = receiver.process(f0_tag, 10);
    CHECK(tag_tamper.verdict == PacketVerdict::Dropped);
    CHECK(tag_tamper.reason == DropReason::MacMismatch);

    // Corrupt the payload of another interval-0 packet.
    ByteVector f0_payload = env.frame(0, 8, "zero-payload");
    f0_payload.back() ^= 0xff;
    CHECK(receiver.process(f0_payload, 11).reason == DropReason::MacMismatch);

    // Replay of an immediately authenticated packet.
    ByteVector good0 = env.frame(0, 1, "hello-k0");
    CHECK(receiver.process(good0, 20).verdict == PacketVerdict::Authenticated);
    ProcessReport replay0 = receiver.process(good0, 21);
    CHECK(replay0.reason == DropReason::DuplicateReplay);

    // Replay of a safely staged packet.
    ByteVector staged1 = env.frame(1, 0, "stage-me");
    CHECK(receiver.process(staged1, packetArrival(1)).verdict ==
          PacketVerdict::Staged);
    CHECK(receiver.process(staged1, packetArrival(1) + 1).reason ==
          DropReason::DuplicateReplay);

    // A tampered interval-2 packet is staged (MAC key still secret).
    ByteVector bad_i2 = env.frame(2, 99, "market-data-tampered");
    bad_i2.back() ^= 0xff;
    ProcessReport bad_report = receiver.process(bad_i2, packetArrival(2) + 50);
    CHECK(bad_report.verdict == PacketVerdict::Staged);

    // A legitimate interval-2 packet shares the later batch sweep.
    ByteVector good_i2 = env.frame(2, 100, "legit-interval2");
    CHECK(receiver.process(good_i2, packetArrival(2) + 60).verdict ==
          PacketVerdict::Staged);

    // Interval 4 carries K_2 (d=2): 2-step jump to K0 triggers the sweep.
    ByteVector carrier = env.frame(4, 1, "disclose-K2");
    ProcessReport sweep = receiver.process(carrier, packetArrival(4) + 50);
    CHECK(sweep.verdict == PacketVerdict::Staged); // carrier i=4 stays staged
    CHECK(sweep.anchor_steps == 2u);
    CHECK(sweep.bulk_tampered.size() == 1u);
    CHECK(sweep.bulk_tampered[0].interval == 2);
    CHECK(sweep.bulk_tampered[0].seq == 99);

    bool found_staged_i1 = false;
    bool found_good_i2 = false;
    for (const AuthenticatedMessage& message : sweep.bulk_authenticated) {
        if (message.interval == 1 && message.seq == 0 &&
            toString(message.payload) == "stage-me") {
            found_staged_i1 = true;
        }
        if (message.interval == 2 && message.seq == 100 &&
            toString(message.payload) == "legit-interval2") {
            found_good_i2 = true;
        }
    }
    CHECK(found_staged_i1);
    CHECK(found_good_i2);
    CHECK(receiver.bufferedCount() == 1); // only the interval-4 carrier remains
    CHECK(receiver.stats().mac_tampered == 3); // two inline + one swept
    CHECK(receiver.stats().drops_duplicate == 2);
}

// ---------------------------------------------------------------------------
// 8. Cross-interval loss: multi-step chain jump verification + late derive
// ---------------------------------------------------------------------------

TESLA_TEST(test_multi_interval_jump_and_late_derive) {
    ReceiverConfig config;
    config.max_hash_steps = 16;
    TestEnv env(32, 2, 10, 0, 1000, testSeed());
    Receiver receiver = env.makeReceiver(config);
    Collector collector;

    CHECK(deliver(receiver, env, 1, 1, "alpha", packetArrival(1), &collector)
              .verdict == PacketVerdict::Staged);
    CHECK(deliver(receiver, env, 2, 1, "beta", packetArrival(2), &collector)
              .verdict == PacketVerdict::Staged);

    // Intervals 3, 4, 5 are entirely lost. Packet for interval 6 carries
    // K_4, which hashes back to K_0 in exactly 4 F steps.
    ProcessReport jump =
        deliver(receiver, env, 6, 1, "jump-carrier", packetArrival(6),
                &collector);
    CHECK(jump.verdict == PacketVerdict::Staged);
    CHECK(jump.anchor_steps == 4u);
    CHECK(jump.bulk_authenticated.size() == 2u);
    CHECK(collector.accepted.at(std::make_pair(uint32_t(1), uint32_t(1))) == "alpha");
    CHECK(collector.accepted.at(std::make_pair(uint32_t(2), uint32_t(1))) == "beta");
    CHECK(receiver.bufferedCount() == 1); // the jump carrier itself

    // A late interval-3 packet now has K_3 cached by the sweep walk and is
    // authenticated immediately instead of being buffered.
    ProcessReport late =
        deliver(receiver, env, 3, 1, "late-gamma", packetArrival(3) + 100,
                &collector);
    CHECK(late.verdict == PacketVerdict::Authenticated);
    CHECK(collector.accepted.at(std::make_pair(uint32_t(3), uint32_t(1))) == "late-gamma");

    // Interval 8 carries K_6 and batch-verifies the jump carrier.
    ProcessReport close =
        deliver(receiver, env, 8, 1, "close-carrier", packetArrival(8),
                &collector);
    CHECK(close.anchor_steps == 2u);
    bool carrier_authenticated = false;
    for (const AuthenticatedMessage& message : close.bulk_authenticated) {
        if (message.interval == 6 && message.seq == 1 &&
            toString(message.payload) == "jump-carrier") {
            carrier_authenticated = true;
        }
    }
    CHECK(carrier_authenticated);
}

// ---------------------------------------------------------------------------
// 9. DoS boundaries: oversized jumps and huge interval indices are blocked
// ---------------------------------------------------------------------------

TESLA_TEST(test_dos_oversized_jump_blocked) {
    const uint32_t large_N = 100000;
    TestEnv env(large_N, 2, 10, 0, 1000, testSeed());

    ReceiverConfig config;
    config.max_hash_steps = 8;
    Receiver receiver(env.params, config);

    const Key attacker_key = Sha256::hash(std::string("attacker-key"));
    const ByteVector dummy_tag(10, 0x00);

    // Claimed disclosure index j = 10000 (frame interval 10002 <= N), far
    // beyond max_hash_steps: must be rejected with zero large hash loops.
    const uint32_t big_interval = 10000u + 2u;
    ByteVector forged_jump = encodeFrame(big_interval, 1, 0, 10, dummy_tag,
                                          attacker_key, toBytes("dos"));
    auto start = std::chrono::steady_clock::now();
    ProcessReport big = receiver.process(forged_jump, 0);
    auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - start)
                          .count();
    CHECK(big.reason == DropReason::DisclosureJumpTooLarge);
    CHECK(receiver.bufferedCount() == 0);
    CHECK(receiver.anchorIndex() == 0);
    CHECK(elapsed_ms < 1000);

    // Claimed jump within the cap but backed by a bogus key: the bounded loop
    // runs exactly the claimed steps and fails the chain match.
    const uint32_t small_interval = 5u + 2u; // j = 5
    ByteVector forged_mismatch = encodeFrame(small_interval, 2, 0, 10,
                                             dummy_tag, attacker_key,
                                             toBytes("dos2"));
    ProcessReport mismatch = receiver.process(forged_mismatch, 0);
    CHECK(mismatch.reason == DropReason::DisclosureChainMismatch);
    CHECK(mismatch.anchor_steps == 5u);
    CHECK(receiver.bufferedCount() == 0);

    // Interval exactly N+1 and a near-UINT32_MAX index are illegal range.
    ByteVector over_N = encodeFrame(large_N + 1, 1, 0, 10, dummy_tag,
                                     attacker_key, toBytes("range"));
    CHECK(receiver.process(over_N, 0).reason ==
          DropReason::IntervalOutOfRange);
    ByteVector huge_i = encodeFrame(4'000'000'000u, 3, 0, 10, dummy_tag,
                                      attacker_key, toBytes("huge"));
    CHECK(receiver.process(huge_i, 0).reason ==
          DropReason::IntervalOutOfRange);
    CHECK(receiver.bufferedCount() == 0);

    // Even a genuine chain jump is capped by max_hash_steps as policy.
    {
        TestEnv small_env(16, 2, 10);
        ReceiverConfig tight;
        tight.max_hash_steps = 1;
        Receiver tight_receiver(small_env.params, tight);
        ByteVector gap_frame = small_env.frame(4, 0, "genuine-but-too-far");
        ProcessReport report =
            tight_receiver.process(gap_frame, packetArrival(4));
        CHECK(report.reason == DropReason::DisclosureJumpTooLarge);
        CHECK(tight_receiver.bufferedCount() == 0);
    }
}

// ---------------------------------------------------------------------------
// 10. Buffer / pending-interval / per-interval capacity enforcement
// ---------------------------------------------------------------------------

TESLA_TEST(test_buffer_capacity_limits) {
    TestEnv env(16, /*d=*/8, 10); // intervals 1..7 carry the zero-key flag

    {
        ReceiverConfig config;
        config.max_packets_per_interval = 2;
        config.max_buffered_packets = 1000;
        config.max_pending_intervals = 100;
        Receiver receiver(env.params, config);
        CHECK(receiver.process(env.frame(1, 0, "a"), packetArrival(1)).verdict ==
              PacketVerdict::Staged);
        CHECK(receiver.process(env.frame(1, 1, "b"), packetArrival(1) + 1).verdict ==
              PacketVerdict::Staged);
        ProcessReport third =
            receiver.process(env.frame(1, 2, "c"), packetArrival(1) + 2);
        CHECK(third.reason == DropReason::IntervalBufferFull);
        CHECK(receiver.bufferedCount() == 2);
    }
    {
        ReceiverConfig config;
        config.max_buffered_packets = 2;
        config.max_packets_per_interval = 100;
        config.max_pending_intervals = 100;
        Receiver receiver(env.params, config);
        CHECK(receiver.process(env.frame(1, 0, "a"), packetArrival(1)).verdict ==
              PacketVerdict::Staged);
        CHECK(receiver.process(env.frame(2, 0, "b"), packetArrival(2)).verdict ==
              PacketVerdict::Staged);
        CHECK(receiver.process(env.frame(3, 0, "c"), packetArrival(3)).reason ==
              DropReason::BufferFull);
        CHECK(receiver.bufferedCount() == 2);
    }
    {
        ReceiverConfig config;
        config.max_pending_intervals = 2;
        config.max_buffered_packets = 1000;
        config.max_packets_per_interval = 100;
        Receiver receiver(env.params, config);
        CHECK(receiver.process(env.frame(1, 0, "a"), packetArrival(1)).verdict ==
              PacketVerdict::Staged);
        CHECK(receiver.process(env.frame(2, 0, "b"), packetArrival(2)).verdict ==
              PacketVerdict::Staged);
        CHECK(receiver.process(env.frame(3, 0, "c"), packetArrival(3)).reason ==
              DropReason::PendingIntervalsFull);
        CHECK(receiver.bufferedIntervalCount() == 2);
    }
}

// ---------------------------------------------------------------------------
// 11. End-to-end: send -> loss -> reorder -> delayed disclosure batch repair
// ---------------------------------------------------------------------------

TESLA_TEST(test_full_send_loss_reorder_batch_flow) {
    TestEnv env(16, /*d=*/2, /*mac=*/10, 0, kDefaultInterval, testSeed());
    Receiver receiver = env.makeReceiver();
    Collector collector;

    // Interval 0 key K0 is the bootstrap commitment -> immediate auth.
    ProcessReport d0 = deliver(receiver, env, 0, 0, "tick-0", 10, &collector);
    CHECK(d0.verdict == PacketVerdict::Authenticated);

    // Early intervals carry no disclosure (i < d) and are safely staged.
    CHECK(deliver(receiver, env, 1, 0, "m1", packetArrival(1), &collector)
              .verdict == PacketVerdict::Staged);
    CHECK(deliver(receiver, env, 2, 0, "m2", packetArrival(2), &collector)
              .verdict == PacketVerdict::Staged);
    CHECK(deliver(receiver, env, 2, 1, "m2b", packetArrival(2) + 10,
                  &collector)
              .verdict == PacketVerdict::Staged);

    // Interval 3 (carrying K1) is lost. Interval 4 carries K2 and jumps
    // two F steps back to K0; the sweep batch-authenticates intervals 1-2.
    ProcessReport d4 =
        deliver(receiver, env, 4, 0, "m4", packetArrival(4), &collector);
    CHECK(d4.verdict == PacketVerdict::Staged);
    CHECK(d4.anchor_steps == 2u);
    CHECK(d4.bulk_authenticated.size() == 3u);

    // Reordering: interval 6 arrives before interval 5. P6 carries K4 and
    // advances the anchor from K2 to K4 (2 steps), repairing interval 4.
    ProcessReport d6 =
        deliver(receiver, env, 6, 0, "m6", packetArrival(6), &collector);
    CHECK(d6.anchor_steps == 2u);
    CHECK(d6.bulk_authenticated.size() == 1u);
    CHECK(d6.bulk_authenticated[0].interval == 4);

    // Late interval 5 (its arrival is still inside the safety window).
    ProcessReport d5 =
        deliver(receiver, env, 5, 0, "m5", packetArrival(5), &collector);
    CHECK(d5.verdict == PacketVerdict::Staged); // K5 not yet disclosed

    // Steady disclosure frontier advances one interval at a time.
    ProcessReport d7 =
        deliver(receiver, env, 7, 0, "m7", packetArrival(7), &collector);
    CHECK(d7.anchor_steps == 1u);
    CHECK(d7.bulk_authenticated[0].interval == 5);

    ProcessReport d8 =
        deliver(receiver, env, 8, 0, "m8", packetArrival(8), &collector);
    CHECK(d8.bulk_authenticated[0].interval == 6);

    ProcessReport d9 =
        deliver(receiver, env, 9, 0, "m9", packetArrival(9), &collector);
    CHECK(d9.bulk_authenticated[0].interval == 7);

    ProcessReport d10 =
        deliver(receiver, env, 10, 0, "m10", packetArrival(10), &collector);
    CHECK(d10.bulk_authenticated[0].interval == 8);

    // Interval 11 is lost; interval 12 carries K10, a 2-step jump from K8,
    // batch-repairing intervals 9 and 10.
    ProcessReport d12 =
        deliver(receiver, env, 12, 0, "m12", packetArrival(12), &collector);
    CHECK(d12.anchor_steps == 2u);
    CHECK(d12.bulk_authenticated.size() == 2u);

    // Interval 13 lost; interval 14 carries K12 and repairs interval 12.
    ProcessReport d14 =
        deliver(receiver, env, 14, 0, "m14", packetArrival(14), &collector);
    CHECK(d14.bulk_authenticated[0].interval == 12);

    // Closing carrier at interval 16 (within N=16) carries K14 and repairs
    // the last data packet; the carrier itself remains staged at chain end.
    ProcessReport close =
        deliver(receiver, env, 16, 999, "closer", packetArrival(16), &collector);
    CHECK(close.bulk_authenticated[0].interval == 14);
    CHECK(receiver.bufferedCount() == 1);
    CHECK(receiver.bufferedIntervalCount() == 1);

    const std::map<std::pair<uint32_t, uint32_t>, std::string> expected = {
        {{0, 0}, "tick-0"},
        {{1, 0}, "m1"},
        {{2, 0}, "m2"},
        {{2, 1}, "m2b"},
        {{4, 0}, "m4"},
        {{5, 0}, "m5"},
        {{6, 0}, "m6"},
        {{7, 0}, "m7"},
        {{8, 0}, "m8"},
        {{9, 0}, "m9"},
        {{10, 0}, "m10"},
        {{12, 0}, "m12"},
        {{14, 0}, "m14"},
    };
    CHECK(collector.accepted.size() == expected.size());
    for (const auto& entry : expected) {
        auto found = collector.accepted.find(entry.first);
        CHECK(found != collector.accepted.end());
        if (found != collector.accepted.end()) {
            CHECK(found->second == entry.second);
        }
    }
    CHECK(collector.tampered.empty());
    CHECK(receiver.stats().authenticated_inline == 1);
    CHECK(receiver.stats().bulk_authenticated == 12);
    // 14 ingress calls: interval-0 packet authenticated inline, the other 13
    // incoming packets returned Staged at their own disposition.
    CHECK(receiver.stats().staged == 13);
    CHECK(receiver.stats().frames_received == 14);
}

int main() {
    int failed_suites = 0;
    for (const TestCase& test : testCases()) {
        const int failures_before = g_failures;
        std::printf("[RUN ] %s\n", test.name);
        test.function();
        if (g_failures == failures_before) {
            std::printf("[PASS] %s\n", test.name);
        } else {
            ++failed_suites;
            std::printf("[FAIL] %s (%d new check failures)\n", test.name,
                        g_failures - failures_before);
        }
    }
    std::printf("\nTESLA unit tests: %d checks, %d failed, %zu suites, %d suite failures\n",
                g_checks, g_failures, testCases().size(), failed_suites);
    return g_failures == 0 ? 0 : 1;
}
