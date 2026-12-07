#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

#include "sscp/sscp.h"
#include "sscp_internal.h"
#include "crypto/sha256.h"
#include "crypto/hmac_sha256.h"
#include "crypto/hkdf.h"
#include "crypto/aes.h"
#include "crypto/gcm.h"
#include "frame.h"
#include "reassembly.h"
#include "session.h"

using namespace sscp;

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            std::cerr << "FAIL: " #cond " at " << __FILE__ << ":"           \
                      << __LINE__ << "\n";                                  \
        }                                                                    \
    } while (0)

#define CHECK_EQ(a, b)                                                       \
    do {                                                                     \
        ++g_checks;                                                          \
        auto va_ = (a);                                                      \
        auto vb_ = (b);                                                      \
        if (!(va_ == vb_)) {                                                 \
            ++g_failures;                                                    \
            std::cerr << "FAIL: " #a " == " #b " at " << __FILE__ << ":"    \
                      << __LINE__ << " got=" << static_cast<int>(va_)       \
                      << " want=" << static_cast<int>(vb_) << "\n";         \
        }                                                                    \
    } while (0)

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static Bytes hex(const std::string& s) {
    Bytes out;
    for (std::size_t i = 0; i + 1 < s.size(); i += 2) {
        int hi = hex_nibble(s[i]);
        int lo = hex_nibble(s[i + 1]);
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return out;
}

static std::string to_hex(const std::uint8_t* p, std::size_t n) {
    static const char* d = "0123456789abcdef";
    std::string s;
    for (std::size_t i = 0; i < n; ++i) {
        s.push_back(d[p[i] >> 4]);
        s.push_back(d[p[i] & 0xF]);
    }
    return s;
}

// ---------------------------------------------------------------------------
// Protocol test helpers
// ---------------------------------------------------------------------------
// Deterministic counter RNG so handshakes are reproducible in tests.
class FixedRng : public IRng {
public:
    explicit FixedRng(std::uint8_t seed = 0x11) : seed_(seed) {}
    bool random(std::uint8_t* out, std::size_t n) override {
        for (std::size_t i = 0; i < n; ++i) {
            out[i] = static_cast<std::uint8_t>(seed_ + i);
        }
        return true;
    }
private:
    std::uint8_t seed_;
};

class FixedClock : public IClock {
public:
    std::uint64_t t = 0;
    std::uint64_t now_ms() const override { return t; }
};

static SessionConfig make_config(bool initiator) {
    SessionConfig cfg;
    cfg.psk = hex("000102030405060708090a0b0c0d0e0f");
    cfg.session_id = 0x4242;
    cfg.initiator = initiator;
    cfg.allow_auth_only = false;
    cfg.max_frame_payload = 64; // force fragmentation easily
    cfg.max_message_size = 4096;
    cfg.rekey_window_frames = 4;
    cfg.reassembly_timeout_ms = 1000;
    return cfg;
}

static std::vector<Bytes> g_wire;
static void capture(const std::uint8_t* d, std::size_t n) {
    g_wire.emplace_back(d, d + n);
}

// Run the full 3-way handshake between two sessions with deterministic RNGs.
static Status establish(Session& client, Session& server) {
    g_wire.clear();
    Status s = client.start_handshake(capture);
    if (s != Status::OK) return s;
    if (g_wire.size() != 1) return Status::INTERNAL_ERROR;

    Bytes hello = g_wire.back();
    g_wire.clear();
    s = server.process_frame(hello.data(), hello.size(), capture,
                             [](const std::uint8_t*, std::size_t) {});
    if (s != Status::OK_HANDSHAKE_RESPONSE) return s;
    if (g_wire.size() != 1) return Status::INTERNAL_ERROR;

    Bytes shello = g_wire.back();
    g_wire.clear();
    s = client.process_frame(shello.data(), shello.size(), capture,
                             [](const std::uint8_t*, std::size_t) {});
    if (s != Status::OK_HANDSHAKE_RESPONSE) return s;
    if (g_wire.size() != 1) return Status::INTERNAL_ERROR;

    Bytes fin = g_wire.back();
    g_wire.clear();
    s = server.process_frame(fin.data(), fin.size(), capture,
                             [](const std::uint8_t*, std::size_t) {});
    return s;
}

static void test_handshake_and_data() {
    FixedRng rng_c(0x10), rng_s(0x20);
    FixedClock clk_c, clk_s;
    Session client(make_config(true), &rng_c, &clk_c);
    Session server(make_config(false), &rng_s, &clk_s);

    CHECK(establish(client, server) == Status::OK);
    CHECK(client.state() == Session::State::ESTABLISHED);
    CHECK(server.state() == Session::State::ESTABLISHED);
    CHECK(client.session_id() == server.session_id());
    CHECK(client.tx_key_id() == 1);

    // Small single-frame message round trip.
    Bytes msg = hex("0102030405060708");
    g_wire.clear();
    CHECK(client.send(msg.data(), msg.size(), capture) == Status::OK);
    CHECK(g_wire.size() == 1);
    Bytes received;
    Status s = server.process_frame(
        g_wire[0].data(), g_wire[0].size(), capture,
        [&](const std::uint8_t* d, std::size_t n) {
            received.assign(d, d + n);
        });
    CHECK(s == Status::OK);
    CHECK(received == msg);
}

static void test_fragmentation_reassembly() {
    FixedRng rng_c(0x30), rng_s(0x40);
    FixedClock clk;
    Session client(make_config(true), &rng_c, &clk);
    Session server(make_config(false), &rng_s, &clk);
    CHECK(establish(client, server) == Status::OK);

    // Message larger than the 64-byte frame payload => multiple fragments.
    Bytes big(500);
    for (std::size_t i = 0; i < big.size(); ++i) {
        big[i] = static_cast<std::uint8_t>(i * 7 + 3);
    }
    g_wire.clear();
    CHECK(client.send(big.data(), big.size(), capture) == Status::OK);
    CHECK(g_wire.size() > 1);

    Bytes assembled;
    Status last = Status::OK;
    for (std::size_t i = 0; i < g_wire.size(); ++i) {
        last = server.process_frame(
            g_wire[i].data(), g_wire[i].size(), capture,
            [&](const std::uint8_t* d, std::size_t n) {
                assembled.assign(d, d + n);
            });
        if (i + 1 < g_wire.size()) {
            CHECK(last == Status::OK_FRAGMENT_PENDING);
        }
    }
    CHECK(last == Status::OK);
    CHECK(assembled == big);
}

static void test_stream_decoder() {
    FixedRng rng_c(0x50), rng_s(0x60);
    FixedClock clk;
    Session client(make_config(true), &rng_c, &clk);
    Session server(make_config(false), &rng_s, &clk);
    CHECK(establish(client, server) == Status::OK);

    Bytes msg(20, 0xAB);
    g_wire.clear();
    CHECK(client.send(msg.data(), msg.size(), capture) == Status::OK);

    // Flatten and add garbage + split into odd-sized chunks.
    Bytes stream;
    stream.push_back(0x99); // leading garbage, must be skipped
    stream.push_back(0x77);
    for (auto& f : g_wire) {
        stream.insert(stream.end(), f.begin(), f.end());
    }

    StreamDecoder dec(MAX_16);
    std::vector<Bytes> frames;
    for (std::size_t i = 0; i < stream.size();) {
        std::size_t take = std::min<std::size_t>(7, stream.size() - i);
        Status st = dec.feed(stream.data() + i, take,
                             [&](const std::uint8_t* d, std::size_t n) {
                                 frames.emplace_back(d, d + n);
                             });
        CHECK(st == Status::OK);
        i += take;
    }
    CHECK(frames.size() == g_wire.size());

    Bytes received;
    CHECK(server.process_frame(
              frames[0].data(), frames[0].size(), capture,
              [&](const std::uint8_t* d, std::size_t n) {
                  received.assign(d, d + n);
              }) == Status::OK);
    CHECK(received == msg);
}

// ---------------------------------------------------------------------------
// Attack / boundary rejection tests
// ---------------------------------------------------------------------------
static void test_replay_and_sequence() {
    FixedRng rng_c(0x70), rng_s(0x80);
    FixedClock clk;
    Session client(make_config(true), &rng_c, &clk);
    Session server(make_config(false), &rng_s, &clk);
    CHECK(establish(client, server) == Status::OK);

    Bytes m(10, 0x11);
    g_wire.clear();
    CHECK(client.send(m.data(), m.size(), capture) == Status::OK);
    Bytes frame = g_wire[0];

    Bytes got;
    auto cb = [&](const std::uint8_t* d, std::size_t n) {
        got.assign(d, d + n);
    };
    CHECK(server.process_frame(frame.data(), frame.size(), capture, cb) ==
          Status::OK);
    CHECK(got == m);
    // Replaying the identical authenticated frame must be rejected.
    CHECK(server.process_frame(frame.data(), frame.size(), capture, cb) ==
          Status::REPLAY_DETECTED);

    // Sequence exhaustion: force the high-water mark near the max.
    server.set_rx_sequence_for_test(SEQ_MAX - 1);
    CHECK(server.process_frame(frame.data(), frame.size(), capture, cb) ==
          Status::REPLAY_DETECTED);
}

static void test_sequence_exhaustion_send() {
    FixedRng rng_c(0x71), rng_s(0x81);
    FixedClock clk;
    Session client(make_config(true), &rng_c, &clk);
    Session server(make_config(false), &rng_s, &clk);
    CHECK(establish(client, server) == Status::OK);
    CHECK(SEQ_MAX == 0xFFFFFFFFu);

    // A frame whose 32-bit sequence is the all-ones sentinel must be refused,
    // even before any cryptographic work, so a counter can never wrap to it.
    Bytes m(8, 0x99);
    g_wire.clear();
    CHECK(client.send(m.data(), m.size(), capture) == Status::OK);
    Bytes exhausted = g_wire[0];
    store_be32(exhausted.data() + 8, SEQ_MAX);
    Status s = server.process_frame(
        exhausted.data(), exhausted.size(), capture,
        [](const std::uint8_t*, std::size_t) {});
    CHECK(s == Status::SEQUENCE_EXHAUSTED);

    // A zero sequence number is also never legal on a post-handshake frame.
    Bytes zeroseq = g_wire[0];
    store_be32(zeroseq.data() + 8, 0);
    s = server.process_frame(zeroseq.data(), zeroseq.size(), capture,
                             [](const std::uint8_t*, std::size_t) {});
    CHECK(s == Status::REPLAY_DETECTED);
}

static void test_auth_only_policy() {
    FixedClock clk;
    // Default policy rejects any ENCRYPT -> AUTH_ONLY downgrade before the
    // cryptographic layer runs.
    FixedRng rng2_c(0x79), rng2_s(0x89);
    Session strict_client(make_config(true), &rng2_c, &clk);
    Session strict_server(make_config(false), &rng2_s, &clk);
    CHECK(establish(strict_client, strict_server) == Status::OK);
    Bytes m(8, 0xAA);
    g_wire.clear();
    CHECK(strict_client.send(m.data(), m.size(), capture) == Status::OK);
    Bytes strict_frame = g_wire[0];
    strict_frame[3] = static_cast<std::uint8_t>(
        (strict_frame[3] & ~FLAG_ENCRYPT) | FLAG_AUTH_ONLY);
    CHECK(strict_server.process_frame(
              strict_frame.data(), strict_frame.size(), capture,
              [](const std::uint8_t*, std::size_t) {}) ==
          Status::DOWNGRADE_DETECTED);

    // GCM AUTH_ONLY primitive: plaintext stays intact, tag still binds AAD.
    Bytes akey = hex("feffe9928665731c6d6a8f9467308308");
    Bytes aiv = hex("cafebabefacedbaddecaf888");
    Bytes aad = hex("0011223344556677");
    Bytes plain = hex("deadbeefcafebabe");
    Gcm g(akey.data());
    std::uint8_t atag[16];
    g.auth_tag(aiv.data(), aad.data(), aad.size(), plain.data(),
               plain.size(), atag);
    CHECK(g.auth_verify(aiv.data(), aad.data(), aad.size(), plain.data(),
                        plain.size(), atag));
    std::uint8_t tampered[8];
    std::memcpy(tampered, plain.data(), 8);
    tampered[0] ^= 0x01;
    CHECK(!g.auth_verify(aiv.data(), aad.data(), aad.size(), tampered, 8,
                         atag));
}

static void test_reserved_bits_and_header() {
    FixedRng rng_c(0x72), rng_s(0x82);
    FixedClock clk;
    Session client(make_config(true), &rng_c, &clk);
    Session server(make_config(false), &rng_s, &clk);
    CHECK(establish(client, server) == Status::OK);

    Bytes m(8, 0x22);
    g_wire.clear();
    CHECK(client.send(m.data(), m.size(), capture) == Status::OK);
    Bytes f = g_wire[0];

    // Flip a reserved bit in the flags nibble (byte 3).
    Bytes bad = f;
    bad[3] |= 0x01;
    CHECK(server.process_frame(bad.data(), bad.size(), capture,
                               [](const std::uint8_t*, std::size_t) {}) ==
          Status::BAD_RESERVED_BITS);

    // Corrupt the sync word.
    bad = f;
    bad[0] ^= 0xFF;
    CHECK(server.process_frame(bad.data(), bad.size(), capture,
                               [](const std::uint8_t*, std::size_t) {}) ==
          Status::BAD_SYNC);

    // Wrong version.
    bad = f;
    bad[2] = 0x7F;
    CHECK(server.process_frame(bad.data(), bad.size(), capture,
                               [](const std::uint8_t*, std::size_t) {}) ==
          Status::BAD_VERSION);
}

static void test_tamper_tag_mismatch() {
    FixedRng rng_c(0x73), rng_s(0x83);
    FixedClock clk;
    Session client(make_config(true), &rng_c, &clk);
    Session server(make_config(false), &rng_s, &clk);
    CHECK(establish(client, server) == Status::OK);

    Bytes m(16, 0x33);
    g_wire.clear();
    CHECK(client.send(m.data(), m.size(), capture) == Status::OK);
    Bytes f = g_wire[0];

    // Tamper a ciphertext payload byte: GCM tag must fail.
    Bytes bad = f;
    bad[HEADER_SIZE] ^= 0x01;
    CHECK(server.process_frame(bad.data(), bad.size(), capture,
                               [](const std::uint8_t*, std::size_t) {}) ==
          Status::TAG_MISMATCH);

    // Tamper the tag itself.
    bad = f;
    bad[14] ^= 0x80;
    CHECK(server.process_frame(bad.data(), bad.size(), capture,
                               [](const std::uint8_t*, std::size_t) {}) ==
          Status::TAG_MISMATCH);

    // Tamper an AAD header field (session id) invalidates the tag.
    bad = f;
    bad[4] ^= 0x01;
    CHECK(server.process_frame(bad.data(), bad.size(), capture,
                               [](const std::uint8_t*, std::size_t) {}) ==
          Status::UNKNOWN_SESSION);
}

static void test_downgrade_detection() {
    FixedRng rng_c(0x74), rng_s(0x84);
    FixedClock clk;
    Session client(make_config(true), &rng_c, &clk);
    Session server(make_config(false), &rng_s, &clk);
    CHECK(establish(client, server) == Status::OK);

    Bytes m(8, 0x44);
    g_wire.clear();
    CHECK(client.send(m.data(), m.size(), capture) == Status::OK);
    Bytes f = g_wire[0];

    // Rewrite ENCRYPT flag to AUTH_ONLY. The policy refuses the downgrade.
    Bytes downgraded = f;
    downgraded[3] = static_cast<std::uint8_t>(
        (downgraded[3] & ~FLAG_ENCRYPT) | FLAG_AUTH_ONLY);
    Status s = server.process_frame(
        downgraded.data(), downgraded.size(), capture,
        [](const std::uint8_t*, std::size_t) {});
    CHECK(s == Status::DOWNGRADE_DETECTED);
}

static void test_reflection_blocked() {
    // A frame produced by the client (direction bit = initiator) reflected
    // straight back to the client must fail: the client builds the peer
    // (responder) IV, so the GCM tag no longer authenticates.
    FixedRng rng_c(0x75), rng_s(0x85);
    FixedClock clk;
    Session client(make_config(true), &rng_c, &clk);
    Session server(make_config(false), &rng_s, &clk);
    CHECK(establish(client, server) == Status::OK);

    Bytes m(8, 0x55);
    g_wire.clear();
    CHECK(client.send(m.data(), m.size(), capture) == Status::OK);
    Bytes f = g_wire[0];

    // Feed the client's own outbound frame back into itself.
    Status s = client.process_frame(
        f.data(), f.size(), capture,
        [](const std::uint8_t*, std::size_t) {});
    CHECK(s == Status::TAG_MISMATCH);
}

static void test_overlap_and_bomb() {
    FixedClock clock;
    Reassembler r(256, 16, 1000, &clock);

    auto frag = [](std::uint16_t total, std::uint16_t off,
                   const Bytes& d) {
        Bytes p(FRAG_HDR_SIZE + d.size());
        store_be16(p.data() + 0, total);
        store_be16(p.data() + 2, off);
        store_be16(p.data() + 4, static_cast<std::uint16_t>(d.size()));
        std::memcpy(p.data() + FRAG_HDR_SIZE, d.data(), d.size());
        return p;
    };

    // Conflicting overlap over the same byte range is rejected.
    Bytes out;
    Bytes a = frag(10, 0, hex("0001020304"));
    CHECK(r.insert(a.data(), a.size(), 0, out) == Status::OK_FRAGMENT_PENDING);
    Bytes conflict = frag(10, 3, hex("FFFF")); // offset 3 disagrees
    CHECK(r.insert(conflict.data(), conflict.size(), 0, out) ==
          Status::BAD_FRAGMENT_OVERLAP);

    // Ident retransmission of the same bytes is tolerated, not a conflict.
    Reassembler r2(256, 16, 1000, &clock);
    Bytes a2 = frag(6, 0, hex("aabbcc"));
    r2.insert(a2.data(), a2.size(), 0, out);
    Bytes same = frag(6, 0, hex("aabbcc"));
    CHECK(r2.insert(same.data(), same.size(), 0, out) ==
          Status::OK_FRAGMENT_PENDING);
    Bytes tail = frag(6, 3, hex("ddeeff"));
    CHECK(r2.insert(tail.data(), tail.size(), 0, out) == Status::OK);
    CHECK(to_hex(out.data(), out.size()) == "aabbccddeeff");

    // Fragment bomb: declared total above the message cap.
    Reassembler r3(256, 16, 1000, &clock);
    Bytes bomb = frag(1000, 0, hex("01"));
    CHECK(r3.insert(bomb.data(), bomb.size(), 0, out) ==
          Status::BAD_PAYLOAD_TOO_LARGE);

    // Out-of-range fragment.
    Reassembler r4(8, 16, 1000, &clock);
    Bytes oor = frag(8, 6, hex("01020304")); // 6+4 > 8
    CHECK(r4.insert(oor.data(), oor.size(), 0, out) ==
          Status::BAD_FRAGMENT_RANGE);
}

static void test_reassembly_timeout() {
    FixedClock clock;
    Reassembler r(256, 16, 100, &clock);
    Bytes out;
    Bytes first;
    {
        Bytes p(FRAG_HDR_SIZE + 2);
        store_be16(p.data(), 10);
        store_be16(p.data() + 2, 0);
        store_be16(p.data() + 4, 2);
        p[6] = 0xAA; p[7] = 0xBB;
        first = p;
    }
    CHECK(r.insert(first.data(), first.size(), 0, out) ==
          Status::OK_FRAGMENT_PENDING);
    Bytes tail;
    {
        Bytes p(FRAG_HDR_SIZE + 2);
        store_be16(p.data(), 10);
        store_be16(p.data() + 2, 2);
        store_be16(p.data() + 4, 2);
        p[6] = 0xCC; p[7] = 0xDD;
        tail = p;
    }
    // Advance beyond the timeout window.
    CHECK(r.insert(tail.data(), tail.size(), 1001, out) ==
          Status::REASSEMBLY_TIMEOUT);
}

static void test_key_update_window() {
    FixedRng rng_c(0x76), rng_s(0x86);
    FixedClock clk;
    Session client(make_config(true), &rng_c, &clk);
    Session server(make_config(false), &rng_s, &clk);
    CHECK(establish(client, server) == Status::OK);

    std::uint16_t old_id = client.tx_key_id();
    g_wire.clear();
    CHECK(client.rotate_keys(capture) == Status::OK_KEY_UPDATE_EMITTED);
    CHECK(client.tx_key_id() == static_cast<std::uint16_t>(old_id + 1));
    // Rotation emits KEY_UPDATE; server answers with an ACK.
    CHECK(g_wire.size() >= 1);

    // g_wire holds the client's KEY_UPDATE frame(s). Feed each to the server,
    // capturing its ACK responses separately so they are not replayed.
    std::vector<Bytes> updates = g_wire;
    std::vector<Bytes> acks;
    auto ack_sink = [&](const std::uint8_t* d, std::size_t n) {
        acks.emplace_back(d, d + n);
    };
    for (const auto& upd : updates) {
        Status s = server.process_frame(
            upd.data(), upd.size(), ack_sink,
            [](const std::uint8_t*, std::size_t) {});
        CHECK(s == Status::OK_HANDSHAKE_RESPONSE);
    }
    CHECK(acks.size() == 1);
    Bytes ack_frame = acks[0];
    Status s = client.process_frame(
        ack_frame.data(), ack_frame.size(), capture,
        [](const std::uint8_t*, std::size_t) {});
    CHECK(s == Status::OK);

    // After rotation both peers can still exchange authenticated data.
    Bytes m(24, 0x66);
    g_wire.clear();
    CHECK(client.send(m.data(), m.size(), capture) == Status::OK);
    Bytes got;
    CHECK(server.process_frame(
              g_wire[0].data(), g_wire[0].size(), capture,
              [&](const std::uint8_t* d, std::size_t n) {
                  got.assign(d, d + n);
              }) == Status::OK);
    CHECK(got == m);
}

static void test_unknown_key_and_session() {
    FixedRng rng_c(0x77), rng_s(0x87);
    FixedClock clk;
    Session client(make_config(true), &rng_c, &clk);
    Session server(make_config(false), &rng_s, &clk);
    CHECK(establish(client, server) == Status::OK);

    Bytes m(8, 0x77);
    g_wire.clear();
    CHECK(client.send(m.data(), m.size(), capture) == Status::OK);
    Bytes f = g_wire[0];

    // Forge an unknown key id (header bytes 6-7); tag will not match any
    // slot once the id lookup fails first.
    Bytes bad = f;
    store_be16(bad.data() + 6, 0xFFFF);
    Status s = server.process_frame(
        bad.data(), bad.size(), capture,
        [](const std::uint8_t*, std::size_t) {});
    CHECK(s == Status::UNKNOWN_KEY_ID);
}

// ---------------------------------------------------------------------------
// 1. Known-answer crypto vectors.
// ---------------------------------------------------------------------------
static void test_sha256_vectors() {
    struct Case { const char* in; const char* want; };
    const Case cases[] = {
        {"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {"abc",
         "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
        {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
         "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"}};
    for (const auto& c : cases) {
        std::uint8_t out[32];
        auto in = std::string(c.in);
        Sha256::hash(reinterpret_cast<const std::uint8_t*>(in.data()),
                     in.size(), out);
        CHECK(to_hex(out, 32) == c.want);
    }
}

static void test_hmac_vectors() {
    // RFC 4231 test case 1.
    Bytes key(20, 0x0b);
    std::string msg = "Hi There";
    std::uint8_t mac[32];
    hmac_sha256(key.data(), key.size(),
                reinterpret_cast<const std::uint8_t*>(msg.data()), msg.size(),
                mac);
    CHECK(to_hex(mac, 32) ==
          "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");

    // RFC 4231 test case 2.
    std::string k2 = "Jefe";
    std::string m2 = "what do ya want for nothing?";
    hmac_sha256(reinterpret_cast<const std::uint8_t*>(k2.data()), k2.size(),
                reinterpret_cast<const std::uint8_t*>(m2.data()), m2.size(),
                mac);
    CHECK(to_hex(mac, 32) ==
          "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
}

static void test_hkdf_vector() {
    // RFC 5869 Test Case 1.
    Bytes ikm = hex("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b");
    Bytes salt = hex("000102030405060708090a0b0c");
    Bytes info = hex("f0f1f2f3f4f5f6f7f8f9");
    std::uint8_t out[42];
    CHECK(hkdf_sha256(salt.data(), salt.size(), ikm.data(), ikm.size(),
                      info.data(), info.size(), out, sizeof(out)));
    CHECK(to_hex(out, 42) ==
          "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf"
          "34007208d5b887185865");
}

static void test_aes_vector() {
    // FIPS-197 Appendix B.
    Bytes key = hex("2b7e151628aed2a6abf7158809cf4f3c");
    Bytes pt = hex("3243f6a8885a308d313198a2e0370734");
    Aes128 aes(key.data());
    std::uint8_t ct[16];
    aes.encrypt_block(pt.data(), ct);
    CHECK(to_hex(ct, 16) == "3925841d02dc09fbdc118597196a0b32");
}

static void test_gcm_vectors() {
    // NIST GCM Test Case 2 (gcmEncryptExtIV128): zero plaintext.
    {
        Bytes key = hex("00000000000000000000000000000000");
        Bytes iv = hex("000000000000000000000000");
        Bytes pt = hex("");
        Gcm gcm(key.data());
        Bytes ct(0);
        std::uint8_t tag[16];
        gcm.encrypt(iv.data(), nullptr, 0, pt.data(), 0, ct.data(), tag);
        CHECK(to_hex(tag, 16) ==
              "58e2fccefa7e3061367f1d57a4e7455a");
    }
    // NIST Test Case 3.
    {
        Bytes key = hex("00000000000000000000000000000000");
        Bytes iv = hex("000000000000000000000000");
        Bytes pt = hex("00000000000000000000000000000000");
        Gcm gcm(key.data());
        Bytes ct(pt.size());
        std::uint8_t tag[16];
        gcm.encrypt(iv.data(), nullptr, 0, pt.data(), pt.size(), ct.data(),
                    tag);
        CHECK(to_hex(ct.data(), ct.size()) ==
              "0388dace60b6a392f328c2b971b2fe78");
        CHECK(to_hex(tag, 16) ==
              "ab6e47d42cec13bdf53a67b21257bddf");
    }
    // NIST Test Case 4: 64-byte plaintext.
    {
        Bytes key = hex("feffe9928665731c6d6a8f9467308308");
        Bytes iv = hex("cafebabefacedbaddecaf888");
        Bytes pt = hex(
            "d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a72"
            "1c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b391aafd255");
        Gcm gcm(key.data());
        Bytes ct(pt.size());
        std::uint8_t tag[16];
        gcm.encrypt(iv.data(), nullptr, 0, pt.data(), pt.size(), ct.data(),
                    tag);
        CHECK(to_hex(ct.data(), ct.size()) ==
              "42831ec2217774244b7221b784d0d49ce3aa212f2c02a4e035c17e2329aca12e"
              "21d514b25466931c7d8f6a5aac84aa051ba30b396a0aac973d58e091473f5985");
        CHECK(to_hex(tag, 16) ==
              "4d5c2af327cd64a62cf35abd2ba6fab4");

        // Round-trip decrypt + tamper detection.
        Bytes back(pt.size());
        CHECK(gcm.decrypt(iv.data(), nullptr, 0, ct.data(), ct.size(), tag,
                          back.data()));
        CHECK(back == pt);
        ct[0] ^= 0x01;
        CHECK(!gcm.decrypt(iv.data(), nullptr, 0, ct.data(), ct.size(), tag,
                           back.data()));
    }
    // AAD binding.
    {
        Bytes key = hex("feffe9928665731c6d6a8f9467308308");
        Bytes iv = hex("cafebabefacedbaddecaf888");
        Bytes aad = hex("feedfacedeadbeef");
        std::uint8_t pt[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        Gcm gcm(key.data());
        std::uint8_t ct[8], tag[16];
        gcm.encrypt(iv.data(), aad.data(), aad.size(), pt, sizeof(pt), ct,
                    tag);
        std::uint8_t out[8];
        CHECK(gcm.decrypt(iv.data(), aad.data(), aad.size(), ct, sizeof(ct),
                          tag, out));
        CHECK(std::memcmp(out, pt, 8) == 0);
        aad[0] ^= 0x01;
        CHECK(!gcm.decrypt(iv.data(), aad.data(), aad.size(), ct, sizeof(ct),
                           tag, out));
    }
}

static void test_iv_direction_binding() {
    // The 12-byte IV embeds session id, key id, a direction byte, and the
    // sequence. Flipping the direction must change the IV (and thus the tag).
    std::uint8_t iv_a[12], iv_b[12];
    make_iv(0x4242, 0x0001, 0x01, 0x00000007, iv_a);
    make_iv(0x4242, 0x0001, 0x02, 0x00000007, iv_b);
    CHECK(std::memcmp(iv_a, iv_b, 12) != 0);
    CHECK(iv_a[4] == 0x01 && iv_b[4] == 0x02);
    CHECK(load_be32(iv_a + 5) == 7u);

    // A tag computed under the initiator-direction IV must not validate under
    // the responder-direction IV, which is the cross-direction reflection guard.
    Bytes key = hex("000102030405060708090a0b0c0d0e0f");
    Bytes data = hex("0102030405060708");
    Gcm g(key.data());
    std::uint8_t tag[16];
    g.auth_tag(iv_a, nullptr, 0, data.data(), data.size(), tag);
    CHECK(!g.auth_verify(iv_b, nullptr, 0, data.data(), data.size(), tag));
    CHECK(g.auth_verify(iv_a, nullptr, 0, data.data(), data.size(), tag));
}

int main() {
    test_sha256_vectors();
    test_hmac_vectors();
    test_hkdf_vector();
    test_aes_vector();
    test_gcm_vectors();
    test_iv_direction_binding();

    test_handshake_and_data();
    test_fragmentation_reassembly();
    test_stream_decoder();
    test_replay_and_sequence();
    test_sequence_exhaustion_send();
    test_auth_only_policy();
    test_reserved_bits_and_header();
    test_tamper_tag_mismatch();
    test_downgrade_detection();
    test_reflection_blocked();
    test_overlap_and_bomb();
    test_reassembly_timeout();
    test_key_update_window();
    test_unknown_key_and_session();

    std::cout << "Crypto checks done. failures=" << g_failures
              << " total=" << g_checks << "\n";
    return g_failures == 0 ? 0 : 1;
}
