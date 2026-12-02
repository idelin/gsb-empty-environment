// Offline unit tests for the LMP verification library.
// No external test framework or network access: a tiny registration-based
// harness runs every TEST case and returns non-zero on any failure.

#include "lmp/lmp.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

using namespace lmp;
using namespace lmp::wire;

namespace testfw {

struct Case {
    const char* name;
    std::function<void()> fn;
};

std::vector<Case>& cases() {
    static std::vector<Case> registry;
    return registry;
}

int g_checks = 0;
int g_failures = 0;

struct Registrar {
    Registrar(const char* name, void (*fn)()) {
        cases().push_back(Case{name, [fn]() { fn(); }});
    }
};

} // namespace testfw

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++testfw::g_checks;                                                  \
        if (!(cond)) {                                                       \
            ++testfw::g_failures;                                            \
            std::printf("    FAIL %s:%d: CHECK(%s)\n", __FILE__, __LINE__,  \
                        #cond);                                              \
        }                                                                    \
    } while (0)

#define CHECK_EQ(a, b)                                                       \
    do {                                                                     \
        ++testfw::g_checks;                                                  \
        auto check_lhs_ = (a);                                               \
        auto check_rhs_ = (b);                                               \
        if (!(check_lhs_ == check_rhs_)) {                                   \
            ++testfw::g_failures;                                            \
            std::printf("    FAIL %s:%d: CHECK_EQ(%s, %s)\n", __FILE__,     \
                        __LINE__, #a, #b);                                   \
        }                                                                    \
    } while (0)

#define TEST(name)                                                           \
    static void name();                                                      \
    static testfw::Registrar registrar_##name(#name, name);                  \
    static void name()

namespace {

std::vector<uint8_t> bytesOf(const std::string& text) {
    std::vector<uint8_t> out;
    out.reserve(text.size());
    for (char ch : text) {
        out.push_back(static_cast<uint8_t>(ch));
    }
    return out;
}

std::vector<uint8_t> testSecret() {
    return bytesOf("0123456789abcdef0123456789abcdef"); // 32 bytes
}

// A simulated LMP peer: builds correctly signed request datagrams.
struct PeerKit {
    AuthKeyStore keys;
    uint32_t node_id = 2001;
    uint32_t cc_local = 200; // peer's own CC_ID (our Remote_CC_ID)
    uint32_t cc_remote = 100; // echoes our Local_CC_ID
    uint32_t key_id = 1;

    PeerKit() { keys.addKey(key_id, testSecret()); }

    std::vector<uint8_t> sign(MessageBuilder& builder) {
        std::vector<uint8_t> packet = builder.build();
        keys.sign(packet, key_id);
        return packet;
    }

    std::vector<uint8_t> config(uint32_t message_id, uint8_t flags = 0) {
        MessageBuilder builder(MsgType::Config, flags);
        builder.addCcId(cc_local, cc_remote);
        builder.addNodeId(node_id);
        builder.addMessageId(message_id);
        builder.addConfig(ConfigParameters{});
        builder.addAuthPlaceholder(key_id);
        return sign(builder);
    }

    std::vector<uint8_t> hello(uint32_t tx_seq, uint32_t rcv_seq,
                             uint8_t flags = 0) {
        MessageBuilder builder(MsgType::Hello, flags);
        builder.addCcId(cc_local, cc_remote);
        builder.addNodeId(node_id);
        builder.addHello(tx_seq, rcv_seq);
        builder.addAuthPlaceholder(key_id);
        return sign(builder);
    }

    std::vector<uint8_t> beginVerify(uint32_t te_link, uint16_t interval_ms,
                                     uint16_t num_data_links) {
        MessageBuilder builder(MsgType::BeginVerify);
        builder.addCcId(cc_local, cc_remote);
        builder.addNodeId(node_id);
        builder.addTeLink(te_link, 0, kTeLinkUnnumbered);
        builder.addBeginVerify(interval_ms, num_data_links);
        builder.addAuthPlaceholder(key_id);
        return sign(builder);
    }

    std::vector<uint8_t> testMsg(uint32_t verify_id, uint32_t te_link,
                               uint32_t interface_id, bool with_te = true) {
        MessageBuilder builder(MsgType::Test);
        builder.addCcId(cc_local, cc_remote);
        builder.addNodeId(node_id);
        builder.addVerifyId(verify_id);
        if (with_te) {
            builder.addTeLink(te_link, 0, kTeLinkUnnumbered);
        }
        builder.addDataLink(interface_id, 0);
        builder.addAuthPlaceholder(key_id);
        return sign(builder);
    }

    std::vector<uint8_t> linkSummary(uint32_t message_id, uint32_t verify_id,
                                    uint32_t te_link,
                                    const std::vector<uint32_t>& interfaces) {
        MessageBuilder builder(MsgType::LinkSummary);
        builder.addCcId(cc_local, cc_remote);
        builder.addNodeId(node_id);
        builder.addMessageId(message_id);
        builder.addVerifyId(verify_id);
        builder.addTeLink(te_link, 0, kTeLinkUnnumbered);
        for (uint32_t interface_id : interfaces) {
            builder.addDataLink(interface_id, 0);
        }
        builder.addAuthPlaceholder(key_id);
        return sign(builder);
    }

    std::vector<uint8_t> endVerify(uint32_t verify_id) {
        MessageBuilder builder(MsgType::EndVerify);
        builder.addCcId(cc_local, cc_remote);
        builder.addNodeId(node_id);
        builder.addVerifyId(verify_id);
        builder.addAuthPlaceholder(key_id);
        return sign(builder);
    }
};

void setupStandardController(LmpController& controller) {
    controller.setLocalNodeId(1001);
    controller.keys().addKey(1, testSecret());
    controller.addChannelBinding(
        ChannelBinding{100, 200, 2001, 1, 1000, 3000, 64});
    controller.registerTeLink(TeLinkRegistration{
        5001, 2001, 4, {3001, 3002, 3003, 3004}, 60000});
}

ParsedMessage parseChecked(const std::vector<uint8_t>& packet) {
    ParsedMessage parsed;
    const ParseError error = parseMessage(packet, parsed);
    CHECK_EQ(static_cast<int>(error), static_cast<int>(ParseError::None));
    return parsed;
}

} // namespace

// ---------------------------------------------------------------------------
// Cryptographic primitives
// ---------------------------------------------------------------------------

TEST(sha256_known_answer_vectors) {
    const Sha256Digest empty = Sha256::hash(nullptr, 0);
    CHECK_EQ(toHex(empty),
             std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));

    const std::string abc = "abc";
    const Sha256Digest abc_digest =
        Sha256::hash(reinterpret_cast<const uint8_t*>(abc.data()), abc.size());
    CHECK_EQ(toHex(abc_digest),
             std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

    const std::string two_block =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    const Sha256Digest two = Sha256::hash(
        reinterpret_cast<const uint8_t*>(two_block.data()), two_block.size());
    CHECK_EQ(toHex(two),
             std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
}

TEST(hmac_sha256_rfc4231_vectors) {
    const std::vector<uint8_t> key_20(20, 0x0b);
    const std::string data = "Hi There";
    const Sha256Digest mac1 = hmacSha256(
        key_20, bytesOf(data));
    CHECK_EQ(toHex(mac1),
             std::string("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));

    const Sha256Digest mac2 = hmacSha256(
        bytesOf("key"),
        bytesOf("The quick brown fox jumps over the lazy dog"));
    CHECK_EQ(toHex(mac2),
             std::string("f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8"));

    CHECK(constantTimeEqual(mac1.data(), mac1.data(), 32));
    Sha256Digest mutated = mac1;
    mutated[0] = static_cast<uint8_t>(mutated[0] ^ 0x01U);
    CHECK(!constantTimeEqual(mac1.data(), mutated.data(), 32));
}

TEST(auth_digest_area_is_zeroed_before_hmac) {
    AuthKeyStore store;
    store.addKey(1, testSecret());
    std::vector<uint8_t> packet(96, 0x11U);
    const std::size_t digest_offset = 24U;
    const std::vector<uint8_t>* secret = store.findKey(1);
    CHECK(secret != nullptr);
    const Sha256Digest canonical =
        store.computeDigest(packet.data(), packet.size(), digest_offset, *secret);

    for (std::size_t i = 0; i < 32U; ++i) {
        packet[digest_offset + i] = 0xABU;
    }
    const Sha256Digest garbage_area =
        store.computeDigest(packet.data(), packet.size(), digest_offset, *secret);
    CHECK(constantTimeEqual(canonical.data(), garbage_area.data(), 32));
}

// ---------------------------------------------------------------------------
// Wire parsing / building
// ---------------------------------------------------------------------------

TEST(wire_roundtrip_decodes_every_object) {
    AuthKeyStore store;
    store.addKey(1, testSecret());

    MessageBuilder builder(MsgType::LinkSummary, kFlagRestart);
    builder.addCcId(200, 100);
    builder.addNodeId(2001);
    builder.addMessageId(7);
    builder.addMessageIdAck(7);
    builder.addHello(0xDEADBEEFU, 0x12345678U);
    builder.addBeginVerify(150, 3);
    builder.addVerifyId(42);
    builder.addTeLink(5001, 5002, kTeLinkUnnumbered);
    builder.addDataLink(3001, 3101);
    builder.addDataLink(3002, 3102);
    builder.addInterfaceId(9001, kInterfaceUnnumberedLocal);
    builder.addConfig(ConfigParameters{});
    builder.addAuthPlaceholder(1);

    std::vector<uint8_t> packet = builder.build();
    CHECK_EQ(packet.size() % 4U, 0U);
    CHECK_EQ(packet[0], 0x10U); // Version=1 in high nibble
    CHECK_EQ(packet[1], static_cast<uint8_t>(kFlagRestart));
    store.sign(packet, 1);

    ParsedMessage parsed;
    const ParseError error = parseMessage(packet, parsed);
    CHECK_EQ(static_cast<int>(error), static_cast<int>(ParseError::None));
    CHECK_EQ(parsed.header.msg_type, static_cast<uint16_t>(MsgType::LinkSummary));
    CHECK_EQ(parsed.header.length, static_cast<uint16_t>(packet.size()));
    CHECK((parsed.header.flags & kFlagRestart) != 0);

    CHECK(parsed.cc_id.has_local);
    CHECK(parsed.cc_id.has_remote);
    CHECK_EQ(parsed.cc_id.local, 200U);
    CHECK_EQ(parsed.cc_id.remote, 100U);
    CHECK(parsed.node_id.present);
    CHECK(!parsed.node_id.ipv6);
    CHECK_EQ(parsed.node_id.ipv4, 2001U);
    CHECK(parsed.message_id.present);
    CHECK_EQ(parsed.message_id.id, 7U);
    CHECK(parsed.message_id_ack.present);
    CHECK_EQ(parsed.message_id_ack.id, 7U);
    CHECK(parsed.hello.present);
    CHECK_EQ(parsed.hello.tx_seq, 0xDEADBEEFU);
    CHECK_EQ(parsed.hello.rcv_seq, 0x12345678U);
    CHECK(parsed.begin_verify.present);
    CHECK_EQ(parsed.begin_verify.verify_interval_ms, 150U);
    CHECK_EQ(parsed.begin_verify.number_of_data_links, 3U);
    CHECK(parsed.verify_id.present);
    CHECK_EQ(parsed.verify_id.id, 42U);
    CHECK(parsed.te_link.present);
    CHECK_EQ(parsed.te_link.linkId(), 5001U);
    CHECK_EQ(parsed.te_link.remote_id, 5002U);
    CHECK_EQ(parsed.data_links.size(), 2U);
    CHECK_EQ(parsed.data_links[0].local_interface, 3001U);
    CHECK_EQ(parsed.data_links[0].remote_interface, 3101U);
    CHECK_EQ(parsed.data_links[1].local_interface, 3002U);
    CHECK_EQ(parsed.interface_ids.size(), 1U);
    CHECK_EQ(parsed.interface_ids[0], 9001U);
    CHECK(parsed.config_present);
    CHECK(parsed.auth.present);
    CHECK_EQ(parsed.auth.key_id, 1U);
    CHECK(store.verify(packet, parsed));
}

TEST(wire_rejects_malformed_headers_and_objects) {
    MessageBuilder hello_builder(MsgType::Hello);
    hello_builder.addHello(1, 0);
    const std::vector<uint8_t> good = hello_builder.build();
    CHECK_EQ(good.size(), 24U); // 12 header + 12 HELLO object

    ParsedMessage parsed;
    CHECK_EQ(static_cast<int>(parseMessage(std::vector<uint8_t>(11U, 0U), parsed)),
             static_cast<int>(ParseError::TruncatedHeader));

    std::vector<uint8_t> bad_version = good;
    bad_version[0] = 0x20U; // Version nibble 2
    CHECK_EQ(static_cast<int>(parseMessage(bad_version, parsed)),
             static_cast<int>(ParseError::BadVersion));

    std::vector<uint8_t> bad_version_full_byte = good;
    bad_version_full_byte[0] = 0x02U; // full-byte encoding with version 2
    CHECK_EQ(static_cast<int>(parseMessage(bad_version_full_byte, parsed)),
             static_cast<int>(ParseError::BadVersion));

    // The tolerant full-byte Version=1 packing (0x01) is accepted.
    std::vector<uint8_t> tolerant_version = good;
    tolerant_version[0] = 0x01U;
    CHECK_EQ(static_cast<int>(parseMessage(tolerant_version, parsed)),
             static_cast<int>(ParseError::None));

    std::vector<uint8_t> misaligned = good;
    bePut16(misaligned.data() + 4, 13U);
    CHECK_EQ(static_cast<int>(parseMessage(misaligned, parsed)),
             static_cast<int>(ParseError::LengthMisaligned));

    std::vector<uint8_t> too_small = good;
    bePut16(too_small.data() + 4, 8U);
    CHECK_EQ(static_cast<int>(parseMessage(too_small, parsed)),
             static_cast<int>(ParseError::LengthTooSmall));

    std::vector<uint8_t> out_of_bounds = good;
    bePut16(out_of_bounds.data() + 4, 60000U);
    CHECK_EQ(static_cast<int>(parseMessage(out_of_bounds, parsed)),
             static_cast<int>(ParseError::LengthOutOfBounds));

    std::vector<uint8_t> unknown_type = good;
    bePut16(unknown_type.data() + 2, 77U);
    CHECK_EQ(static_cast<int>(parseMessage(unknown_type, parsed)),
             static_cast<int>(ParseError::UnknownMessageType));

    // Object with Object Length = 3 (< 4).
    std::vector<uint8_t> short_object(16U, 0U);
    short_object[0] = 0x10U;
    bePut16(short_object.data() + 2, static_cast<uint16_t>(MsgType::Hello));
    bePut16(short_object.data() + 4, 16U);
    short_object[12] = 0x00U;
    short_object[13] = static_cast<uint8_t>(ObjectClass::Hello);
    bePut16(short_object.data() + 14, 3U);
    CHECK_EQ(static_cast<int>(parseMessage(short_object, parsed)),
             static_cast<int>(ParseError::BadObjectLength));

    // Object length not 4-aligned (5).
    std::vector<uint8_t> unaligned_object(16U, 0U);
    unaligned_object[0] = 0x10U;
    bePut16(unaligned_object.data() + 2,
            static_cast<uint16_t>(MsgType::Hello));
    bePut16(unaligned_object.data() + 4, 16U);
    unaligned_object[13] = static_cast<uint8_t>(ObjectClass::Hello);
    bePut16(unaligned_object.data() + 14, 5U);
    CHECK_EQ(static_cast<int>(parseMessage(unaligned_object, parsed)),
             static_cast<int>(ParseError::BadObjectLength));

    // Object length overruns the LMP length.
    std::vector<uint8_t> overflow_object(16U, 0U);
    overflow_object[0] = 0x10U;
    bePut16(overflow_object.data() + 2,
            static_cast<uint16_t>(MsgType::Hello));
    bePut16(overflow_object.data() + 4, 16U);
    overflow_object[13] = static_cast<uint8_t>(ObjectClass::Hello);
    bePut16(overflow_object.data() + 14, 100U);
    CHECK_EQ(static_cast<int>(parseMessage(overflow_object, parsed)),
             static_cast<int>(ParseError::ObjectOverflow));

    // HELLO object with only 4 body bytes instead of the required 8.
    std::vector<uint8_t> bad_hello_body(20U, 0U);
    bad_hello_body[0] = 0x10U;
    bePut16(bad_hello_body.data() + 2,
            static_cast<uint16_t>(MsgType::Hello));
    bePut16(bad_hello_body.data() + 4, 20U);
    bad_hello_body[12] = kHelloCType;
    bad_hello_body[13] = static_cast<uint8_t>(ObjectClass::Hello);
    bePut16(bad_hello_body.data() + 14, 8U);
    CHECK_EQ(static_cast<int>(parseMessage(bad_hello_body, parsed)),
             static_cast<int>(ParseError::BadObjectBody));
}

// ---------------------------------------------------------------------------
// Hello sequence number hardening (RFC 4204 12.4 extension)
// ---------------------------------------------------------------------------

TEST(hello_tx_sequence_skips_zero_on_wrap) {
    CHECK_EQ(HelloSeqWindow::advanceTx(0xFFFFFFFFU), 1U);
    CHECK_EQ(HelloSeqWindow::advanceTx(0xFFFFFFFEU), 0xFFFFFFFFU);
    CHECK_EQ(HelloSeqWindow::advanceTx(1U), 2U);

    HelloSeqWindow generator(64);
    generator.setCurrentTx(0xFFFFFFF0U);
    uint32_t last = 0;
    bool observed_skip_zero = false;
    for (int i = 0; i < 48; ++i) {
        const uint32_t value = generator.takeTx();
        CHECK(value != 0U); // TxSeqNum is never allowed to be 0
        if (last == 0xFFFFFFFFU && value == 1U) {
            observed_skip_zero = true;
        }
        last = value;
    }
    CHECK(observed_skip_zero);
}

TEST(hello_receiver_ring_window_rejects_replay_and_regression) {
    HelloSeqWindow window(8);
    CHECK(!window.hasBaseline());
    CHECK_EQ(static_cast<int>(window.check(1U)),
             static_cast<int>(HelloVerdict::Accepted));
    CHECK_EQ(static_cast<int>(window.check(2U)),
             static_cast<int>(HelloVerdict::Accepted));
    CHECK_EQ(static_cast<int>(window.check(2U)),
             static_cast<int>(HelloVerdict::ReplayOrRegression)); // duplicate
    CHECK_EQ(static_cast<int>(window.check(1U)),
             static_cast<int>(HelloVerdict::ReplayOrRegression)); // backward
    CHECK_EQ(static_cast<int>(window.check(0U)),
             static_cast<int>(HelloVerdict::ZeroTxSeq));
    CHECK_EQ(window.lastAccepted(), 2U); // rejected values do not move baseline

    // Wrap transition 0xFFFFFFFF -> 1 is a forward distance of one.
    HelloSeqWindow wrapped(8);
    CHECK_EQ(static_cast<int>(wrapped.check(0xFFFFFFFFU)),
             static_cast<int>(HelloVerdict::Accepted));
    CHECK_EQ(static_cast<int>(wrapped.check(1U)),
             static_cast<int>(HelloVerdict::Accepted));
    CHECK_EQ(static_cast<int>(wrapped.check(2U)),
             static_cast<int>(HelloVerdict::Accepted));
    // Stepping backwards across the wrap is a regression.
    CHECK_EQ(static_cast<int>(wrapped.check(0xFFFFFFFFU)),
             static_cast<int>(HelloVerdict::ReplayOrRegression));

    // Forward jump beyond the window is rejected.
    HelloSeqWindow jump(4);
    jump.check(100U);
    CHECK_EQ(static_cast<int>(jump.check(104U)),
             static_cast<int>(HelloVerdict::Accepted)); // distance exactly 4
    CHECK_EQ(static_cast<int>(jump.check(105U)),
             static_cast<int>(HelloVerdict::Accepted)); // d=1 from 104

    HelloSeqWindow jump_far(4);
    jump_far.check(100U);
    CHECK_EQ(static_cast<int>(jump_far.check(105U)), // distance 5 > window 4
             static_cast<int>(HelloVerdict::OutsideWindow));
}

TEST(control_channel_message_id_and_negotiation) {
    ChannelBinding binding;
    binding.local_cc_id = 100;
    binding.remote_cc_id = 200;
    binding.authorized_node_id = 2001;
    binding.hello_interval_ms = 5000;
    binding.hello_dead_interval_ms = 15000;
    ControlChannel channel(binding);

    ConfigParameters offered;
    offered.hello_interval_ms = 200;
    offered.hello_dead_interval_ms = 500;
    channel.applyConfig(offered, 1000);
    CHECK_EQ(channel.state(), CcState::Configured);
    CHECK_EQ(channel.negotiatedConfig().hello_interval_ms, 200U);
    CHECK_EQ(channel.negotiatedConfig().hello_dead_interval_ms, 500U);

    CHECK(channel.acceptMessageId(1U));
    CHECK(!channel.acceptMessageId(1U)); // replay
    CHECK(!channel.acceptMessageId(0U)); // invalid
    CHECK(channel.acceptMessageId(2U));
    CHECK_EQ(channel.lastMessageId(), 2U);

    // A first accepted Hello moves the channel to Up and stamps activity.
    wire::ParsedMessage hello_message;
    hello_message.hello.present = true;
    hello_message.hello.tx_seq = 1;
    hello_message.hello.rcv_seq = 0;
    const HelloResult first_hello = channel.onHello(hello_message, 1000);
    CHECK(first_hello.accepted);
    CHECK_EQ(channel.state(), CcState::Up);

    // Negotiated dead interval is min(local 15000, offered 500) = 500 ms.
    CHECK(channel.evaluateLiveness(1500)); // exactly 500 ms: still alive
    CHECK(!channel.evaluateLiveness(1501)); // 501 ms: dead interval elapsed
    CHECK_EQ(channel.state(), CcState::Down);
}

// ---------------------------------------------------------------------------
// End-to-end controller scenarios
// ---------------------------------------------------------------------------

TEST(full_config_hello_beginverify_test_linksummary_loop) {
    LmpController controller;
    setupStandardController(controller);
    PeerKit peer;

    // 1) Config -> ConfigAck, MESSAGE_ID monotonic start at 1.
    const std::vector<uint8_t> config = peer.config(1);
    ProcessOutcome cfg_out = controller.process(config, 1000);
    CHECK(cfg_out.accepted);
    CHECK_EQ(cfg_out.reason, RejectReason::None);
    CHECK(!cfg_out.response.empty());
    ParsedMessage cfg_ack = parseChecked(cfg_out.response);
    CHECK_EQ(cfg_ack.header.msg_type,
             static_cast<uint16_t>(MsgType::ConfigAck));
    CHECK(cfg_ack.message_id_ack.present);
    CHECK_EQ(cfg_ack.message_id_ack.id, 1U);
    CHECK(peer.keys.verify(cfg_out.response, cfg_ack));

    ControlChannel* channel =
        controller.channels().findByIdentity(200, 2001);
    CHECK(channel != nullptr);

    // 2) Hello keep-alive sequence 1, 2.
    ProcessOutcome hello1 = controller.process(peer.hello(1, 0), 1100);
    CHECK(hello1.accepted);
    CHECK(hello1.response.empty()); // Hello is unacked
    ProcessOutcome hello2 = controller.process(peer.hello(2, 1), 1200);
    CHECK(hello2.accepted);
    CHECK_EQ(channel->state(), CcState::Up);

    // 3) BeginVerify for registered TE link 5001, cap 2 data links.
    ProcessOutcome bv = controller.process(peer.beginVerify(5001, 100, 2), 1300);
    CHECK(bv.accepted);
    CHECK_EQ(bv.reason, RejectReason::None);
    CHECK_EQ(bv.verify_id, 1U); // first unique Verify_ID
    ParsedMessage bv_ack = parseChecked(bv.response);
    CHECK_EQ(bv_ack.header.msg_type,
             static_cast<uint16_t>(MsgType::BeginVerifyAck));
    CHECK(bv_ack.verify_id.present);
    CHECK_EQ(bv_ack.verify_id.id, 1U);
    CHECK(peer.keys.verify(bv.response, bv_ack));

    // 4) Test on each of the two authorized data links.
    ProcessOutcome test1 =
        controller.process(peer.testMsg(1, 5001, 3001), 1400);
    CHECK(test1.accepted);
    ParsedMessage ts1 = parseChecked(test1.response);
    CHECK_EQ(ts1.header.msg_type,
             static_cast<uint16_t>(MsgType::TestStatusSuccess));
    CHECK_EQ(ts1.verify_id.id, 1U);
    CHECK(peer.keys.verify(test1.response, ts1));

    ProcessOutcome test2 =
        controller.process(peer.testMsg(1, 5001, 3002), 1500);
    CHECK(test2.accepted);
    CHECK_EQ(controller.verify().findWindow(1)->tested_interfaces.size(), 2U);

    // 5) LinkSummary claims exactly the two tested DATA_LINKs.
    ProcessOutcome summary = controller.process(
        peer.linkSummary(2, 1, 5001, {3001, 3002}), 1600);
    CHECK(summary.accepted);
    CHECK_EQ(summary.reason, RejectReason::None);
    ParsedMessage ls_ack = parseChecked(summary.response);
    CHECK_EQ(ls_ack.header.msg_type,
             static_cast<uint16_t>(MsgType::LinkSummaryAck));
    CHECK_EQ(ls_ack.message_id_ack.id, 2U);
    CHECK(peer.keys.verify(summary.response, ls_ack));
    CHECK_EQ(controller.verify().findWindow(1)->state,
             VerifyState::SummaryChecked);

    // 6) EndVerify closes the window.
    ProcessOutcome end = controller.process(peer.endVerify(1), 1700);
    CHECK(end.accepted);
    ParsedMessage ev_ack = parseChecked(end.response);
    CHECK_EQ(ev_ack.header.msg_type,
             static_cast<uint16_t>(MsgType::EndVerifyAck));
    CHECK(peer.keys.verify(end.response, ev_ack));
    CHECK_EQ(controller.verify().findWindow(1)->state,
             VerifyState::Closed);
}

TEST(hello_zero_sequence_and_replay_are_blocked_end_to_end) {
    LmpController controller;
    setupStandardController(controller);
    PeerKit peer;

    CHECK(controller.process(peer.config(1), 1000).accepted);
    CHECK(controller.process(peer.hello(1, 0), 1100).accepted);
    CHECK(controller.process(peer.hello(2, 0), 1200).accepted);

    // TxSeqNum == 0 must be rejected and must not move the ring baseline.
    ProcessOutcome zero = controller.process(peer.hello(0, 0), 1300);
    CHECK(!zero.accepted);
    CHECK_EQ(zero.reason, RejectReason::HelloZeroSeq);

    // Replaying TxSeqNum 2 is rejected.
    ProcessOutcome replay = controller.process(peer.hello(2, 0), 1400);
    CHECK(!replay.accepted);
    CHECK_EQ(replay.reason, RejectReason::HelloSeqRejected);

    // Sequence 3 still accepted, proving the baseline stayed at 2.
    ProcessOutcome next = controller.process(peer.hello(3, 0), 1500);
    CHECK(next.accepted);
    CHECK_EQ(controller.channels().findByIdentity(200, 2001)
                 ->seqWindow()
                 .lastAccepted(),
             3U);
}

TEST(cross_wrap_sequence_accepted_by_controller) {
    LmpController controller;
    setupStandardController(controller);
    PeerKit peer;
    CHECK(controller.process(peer.config(1), 1000).accepted);

    // Seed the receiver just below the wrap point, then drive
    // 0xFFFFFFFE -> 0xFFFFFFFF -> 1 through the full controller pipeline.
    ControlChannel* channel =
        controller.channels().findByIdentity(200, 2001);
    channel->seqWindow().resetReceiver(0xFFFFFFFEU);

    ProcessOutcome wrap_hi =
        controller.process(peer.hello(0xFFFFFFFFU, 0), 1100);
    CHECK(wrap_hi.accepted);
    CHECK_EQ(channel->seqWindow().lastAccepted(), 0xFFFFFFFFU);

    ProcessOutcome wrap_low = controller.process(peer.hello(1, 0), 1200);
    CHECK(wrap_low.accepted);
    CHECK_EQ(channel->seqWindow().lastAccepted(), 1U);

    ProcessOutcome zero_after_wrap = controller.process(peer.hello(0, 0), 1300);
    CHECK(!zero_after_wrap.accepted);
    CHECK_EQ(zero_after_wrap.reason, RejectReason::HelloZeroSeq);
}

TEST(forged_ccdown_is_blocked_but_authenticated_ccdown_honored) {
    LmpController controller;
    setupStandardController(controller);
    PeerKit peer;
    CHECK(controller.process(peer.config(1), 1000).accepted);
    CHECK(controller.process(peer.hello(1, 0), 1100).accepted);

    ControlChannel* channel =
        controller.channels().findByIdentity(200, 2001);
    CHECK_EQ(channel->state(), CcState::Up);

    // Attack 1: CCDown flag with no AUTH object at all.
    MessageBuilder no_auth(MsgType::Hello, kFlagCcDown);
    no_auth.addCcId(200, 100).addNodeId(2001).addHello(2, 0);
    ProcessOutcome missing = controller.process(no_auth.build(), 1200);
    CHECK(!missing.accepted);
    CHECK_EQ(missing.reason, RejectReason::MissingAuth);
    CHECK_EQ(channel->state(), CcState::Up);

    // Attack 2: CCDown with an AUTH placeholder whose digest is wrong
    // (attacker cannot produce a valid HMAC).
    MessageBuilder bad_mac(MsgType::Hello, kFlagCcDown);
    bad_mac.addCcId(200, 100).addNodeId(2001).addHello(2, 0)
        .addAuthPlaceholder(1);
    ProcessOutcome bad = controller.process(bad_mac.build(), 1300);
    CHECK(!bad.accepted);
    CHECK_EQ(bad.reason, RejectReason::HmacMismatch);
    CHECK_EQ(channel->state(), CcState::Up);

    // Attack 3: valid HMAC but identity belongs to an unbound peer
    // (NODE_ID/CC_ID strict match failure).
    PeerKit impostor;
    impostor.node_id = 2002;
    impostor.cc_local = 202;
    impostor.cc_remote = 101;
    ProcessOutcome wrong_id =
        controller.process(impostor.hello(2, 0, kFlagCcDown), 1400);
    CHECK(!wrong_id.accepted);
    CHECK_EQ(wrong_id.reason, RejectReason::ChannelNotFound);
    CHECK_EQ(channel->state(), CcState::Up);

    // Legitimate CCDown from the bound, authenticated peer transitions Down.
    ProcessOutcome real_down =
        controller.process(peer.hello(2, 0, kFlagCcDown), 1500);
    CHECK(real_down.accepted);
    CHECK_EQ(real_down.channel_state, CcState::Down);
    CHECK_EQ(channel->state(), CcState::Down);

    // A subsequent authenticated normal Hello restores the channel.
    ProcessOutcome restored = controller.process(peer.hello(3, 0), 1600);
    CHECK(restored.accepted);
    CHECK_EQ(channel->state(), CcState::Up);
}

TEST(hmac_tampering_and_unknown_key_are_rejected) {
    LmpController controller;
    setupStandardController(controller);
    PeerKit peer;

    // Flip a protected CC_ID body byte after signing.
    std::vector<uint8_t> tampered_content = peer.config(1);
    tampered_content[16] = static_cast<uint8_t>(tampered_content[16] ^ 0xFFU);
    ProcessOutcome tc = controller.process(tampered_content, 1000);
    CHECK(!tc.accepted);
    CHECK_EQ(tc.reason, RejectReason::HmacMismatch);
    CHECK(controller.channels().channels().empty() == false);
    CHECK_EQ(controller.channels().findByIdentity(200, 2001)->lastMessageId(),
             0U); // no state committed

    // Flip a digest byte.
    std::vector<uint8_t> tampered_digest = peer.config(1);
    tampered_digest[tampered_digest.size() - 1U] =
        static_cast<uint8_t>(tampered_digest[tampered_digest.size() - 1U] ^
                             0x01U);
    ProcessOutcome td = controller.process(tampered_digest, 1100);
    CHECK(!td.accepted);
    CHECK_EQ(td.reason, RejectReason::HmacMismatch);

    // Unknown Key ID.
    MessageBuilder unknown_key(MsgType::Config);
    unknown_key.addCcId(200, 100).addNodeId(2001).addMessageId(1)
        .addAuthPlaceholder(999);
    ProcessOutcome uk = controller.process(unknown_key.build(), 1200);
    CHECK(!uk.accepted);
    CHECK_EQ(uk.reason, RejectReason::UnknownAuthKey);

    // A signature produced with a different key does not verify.
    PeerKit other_key_peer;
    other_key_peer.key_id = 2;
    other_key_peer.keys.addKey(2, bytesOf("a-different-secret-key-value-32b"));
    AuthKeyStore verifier;
    verifier.addKey(1, testSecret());
    std::vector<uint8_t> packet = other_key_peer.config(1);
    ParsedMessage parsed = parseChecked(packet);
    CHECK_EQ(parsed.auth.key_id, 2U);
    CHECK(!verifier.verify(packet, parsed));
}

TEST(config_message_id_replay_is_blocked) {
    LmpController controller;
    setupStandardController(controller);
    PeerKit peer;

    const std::vector<uint8_t> config = peer.config(1);
    ProcessOutcome first = controller.process(config, 1000);
    CHECK(first.accepted);

    ProcessOutcome replay = controller.process(config, 1100);
    CHECK(!replay.accepted);
    CHECK_EQ(replay.reason, RejectReason::MessageIdReplay);

    ProcessOutcome zero_id = controller.process(peer.config(0), 1200);
    CHECK(!zero_id.accepted);
    CHECK_EQ(zero_id.reason, RejectReason::MessageIdInvalid);

    ProcessOutcome same_id = controller.process(peer.config(1), 1300);
    CHECK(!same_id.accepted);
    CHECK_EQ(same_id.reason, RejectReason::MessageIdReplay);

    ProcessOutcome next_id = controller.process(peer.config(2), 1400);
    CHECK(next_id.accepted);
}

TEST(beginverify_requires_registered_te_link_and_respects_capacity) {
    LmpController controller;
    controller.setLocalNodeId(1001);
    controller.keys().addKey(1, testSecret());
    controller.addChannelBinding(ChannelBinding{100, 200, 2001, 1});
    PeerKit peer;
    CHECK(controller.process(peer.config(1), 1000).accepted);

    // Unregistered TE link.
    ProcessOutcome unknown_te =
        controller.process(peer.beginVerify(7777, 100, 2), 1100);
    CHECK(!unknown_te.accepted);
    CHECK_EQ(unknown_te.reason, RejectReason::TeLinkNotRegistered);

    // Registered but capacity 1, request 2 data links.
    controller.registerTeLink(TeLinkRegistration{5001, 2001, 1, {}, 60000});
    ProcessOutcome over_capacity =
        controller.process(peer.beginVerify(5001, 100, 2), 1200);
    CHECK(!over_capacity.accepted);
    CHECK_EQ(over_capacity.reason, RejectReason::VerifyParameterRejected);

    // TE link authorized for a different peer NODE_ID.
    controller.registerTeLink(TeLinkRegistration{5002, 2099, 4, {}, 60000});
    ProcessOutcome wrong_peer =
        controller.process(peer.beginVerify(5002, 100, 2), 1300);
    CHECK(!wrong_peer.accepted);
    CHECK_EQ(wrong_peer.reason, RejectReason::VerifyPeerMismatch);
}

TEST(cross_te_and_cross_peer_verify_id_injection_blocked) {
    LmpController controller;
    controller.setLocalNodeId(1001);
    controller.keys().addKey(1, testSecret());
    controller.addChannelBinding(ChannelBinding{100, 200, 2001, 1});
    controller.addChannelBinding(ChannelBinding{101, 202, 2002, 1});
    controller.registerTeLink(
        TeLinkRegistration{5001, 2001, 4, {3001, 3002, 3003, 3004}, 60000});
    controller.registerTeLink(
        TeLinkRegistration{5002, 2001, 4, {4001, 4002, 4003, 4004}, 60000});
    controller.registerTeLink(
        TeLinkRegistration{5003, 2002, 4, {6001, 6002}, 60000});

    PeerKit peer_a; // node 2001, CC 200 -> local 100
    PeerKit peer_b; // node 2002, CC 202 -> local 101
    peer_b.node_id = 2002;
    peer_b.cc_local = 202;
    peer_b.cc_remote = 101;

    CHECK(controller.process(peer_a.config(1), 1000).accepted);
    CHECK(controller.process(peer_b.config(1), 1000).accepted);

    ProcessOutcome bv_a1 =
        controller.process(peer_a.beginVerify(5001, 100, 2), 1100);
    CHECK(bv_a1.accepted);
    CHECK_EQ(bv_a1.verify_id, 1U);
    ProcessOutcome bv_a2 =
        controller.process(peer_a.beginVerify(5002, 100, 2), 1200);
    CHECK(bv_a2.accepted);
    CHECK_EQ(bv_a2.verify_id, 2U);
    ProcessOutcome bv_b =
        controller.process(peer_b.beginVerify(5003, 100, 2), 1300);
    CHECK(bv_b.accepted);
    CHECK_EQ(bv_b.verify_id, 3U);

    // Cross-TE冒用: Verify_ID 1 belongs to TE 5001 but Test claims TE 5002.
    ProcessOutcome cross_te =
        controller.process(peer_a.testMsg(1, 5002, 4001), 1400);
    CHECK(!cross_te.accepted);
    CHECK_EQ(cross_te.reason, RejectReason::VerifyTeMismatch);

    // Same cross-TE attempt without a TE_LINK object hits the interface
    // allow-list of the window's own TE link.
    ProcessOutcome cross_te_iface =
        controller.process(peer_a.testMsg(1, 0, 4001, false), 1450);
    CHECK(!cross_te_iface.accepted);
    CHECK_EQ(cross_te_iface.reason, RejectReason::UnauthorizedInterface);

    // Legitimate tests for window 2 (TE 5002), cap = 2 distinct links.
    CHECK(controller.process(peer_a.testMsg(2, 5002, 4001), 1500).accepted);
    CHECK(controller.process(peer_a.testMsg(2, 5002, 4002), 1600).accepted);

    // Third distinct interface exceeds Number_of_Data_Links.
    ProcessOutcome overflow =
        controller.process(peer_a.testMsg(2, 5002, 4003), 1700);
    CHECK(!overflow.accepted);
    CHECK_EQ(overflow.reason, RejectReason::TooManyDataLinks);

    // Retransmission of an already recorded interface is harmless.
    CHECK(controller.process(peer_a.testMsg(2, 5002, 4001), 1800).accepted);

    // Cross-peer冒用: peer A presents Verify_ID 3 owned by peer B.
    ProcessOutcome cross_peer =
        controller.process(peer_a.testMsg(3, 5003, 6001), 1900);
    CHECK(!cross_peer.accepted);
    CHECK_EQ(cross_peer.reason, RejectReason::VerifyPeerMismatch);

    // Unknown / guessed Verify_ID.
    ProcessOutcome unknown_vid =
        controller.process(peer_a.testMsg(999, 5001, 3001), 2000);
    CHECK(!unknown_vid.accepted);
    CHECK_EQ(unknown_vid.reason, RejectReason::VerifyIdUnknown);

    // Interface not in the TE 5001 allow-list.
    ProcessOutcome bad_iface =
        controller.process(peer_a.testMsg(1, 5001, 9999), 2100);
    CHECK(!bad_iface.accepted);
    CHECK_EQ(bad_iface.reason, RejectReason::UnauthorizedInterface);

    // The legitimate interface for window 1 still works after the attacks.
    ProcessOutcome legit =
        controller.process(peer_a.testMsg(1, 5001, 3001), 2200);
    CHECK(legit.accepted);
}

TEST(linksummary_must_only_claim_tested_data_links) {
    LmpController controller;
    setupStandardController(controller);
    PeerKit peer;

    CHECK(controller.process(peer.config(1), 1000).accepted);
    CHECK(controller.process(peer.beginVerify(5001, 100, 2), 1100).accepted);
    CHECK(controller.process(peer.testMsg(1, 5001, 3001), 1200).accepted);

    // Summary claims 3002 which was never tested this round.
    ProcessOutcome bad_summary = controller.process(
        peer.linkSummary(2, 1, 5001, {3001, 3002}), 1300);
    CHECK(!bad_summary.accepted);
    CHECK_EQ(bad_summary.reason, RejectReason::UnverifiedDataLink);
    CHECK(bad_summary.detail.find("3002") != std::string::npos);
    CHECK_EQ(controller.verify().findWindow(1)->state,
             VerifyState::Active); // not marked checked

    // Corrected summary with a fresh monotonic MESSAGE_ID claims only tested
    // links and is accepted.
    ProcessOutcome good_summary = controller.process(
        peer.linkSummary(3, 1, 5001, {3001}), 1400);
    CHECK(good_summary.accepted);
    ParsedMessage ack = parseChecked(good_summary.response);
    CHECK_EQ(ack.header.msg_type,
             static_cast<uint16_t>(MsgType::LinkSummaryAck));
    CHECK_EQ(ack.message_id_ack.id, 3U);
}

TEST(linksummary_count_over_cap_rejected) {
    LmpController controller;
    controller.setLocalNodeId(1001);
    controller.keys().addKey(1, testSecret());
    controller.addChannelBinding(ChannelBinding{100, 200, 2001, 1});
    controller.registerTeLink(
        TeLinkRegistration{5001, 2001, 4, {3001, 3002}, 60000});
    PeerKit peer;
    CHECK(controller.process(peer.config(1), 1000).accepted);
    // Round cap is 1 data link.
    CHECK(controller.process(peer.beginVerify(5001, 100, 1), 1100).accepted);
    CHECK(controller.process(peer.testMsg(1, 5001, 3001), 1200).accepted);

    ProcessOutcome summary = controller.process(
        peer.linkSummary(2, 1, 5001, {3001, 3002}), 1300);
    CHECK(!summary.accepted);
    CHECK_EQ(summary.reason, RejectReason::TooManyDataLinks);
}

TEST(controller_tick_expires_idle_verify_windows) {
    VerifyManager manager;
    manager.registerTeLink(TeLinkRegistration{5001, 2001, 4, {}, 1000});
    OpenWindowResult opened = manager.openWindow(5001, 2001, 100, 2, 0);
    CHECK(opened.ok);
    CHECK(manager.findWindow(opened.verify_id) != nullptr);
    manager.expireWindows(1001); // timeout_ms = 1000, elapsed > timeout
    CHECK_EQ(manager.findWindow(opened.verify_id)->state,
             VerifyState::Expired);
    TestAcceptance test =
        manager.acceptTest(opened.verify_id, 2001, 5001, true, 3001, 1001);
    CHECK(!test.accepted);
    CHECK_EQ(test.error, VerifyError::VerifyWindowInactive);
}

int main() {
    std::printf("LMP verification library unit tests\n");
    std::printf("====================================\n");
    for (const testfw::Case& test_case : testfw::cases()) {
        const int before = testfw::g_failures;
        std::printf("[ RUN  ] %s\n", test_case.name);
        test_case.fn();
        if (testfw::g_failures == before) {
            std::printf("[ PASS ] %s\n", test_case.name);
        } else {
            std::printf("[ FAIL ] %s\n", test_case.name);
        }
    }
    std::printf("====================================\n");
    std::printf("%d checks, %d failures across %zu cases\n",
                testfw::g_checks, testfw::g_failures, testfw::cases().size());
    return testfw::g_failures == 0 ? 0 : 1;
}
