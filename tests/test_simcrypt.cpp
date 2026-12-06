// Unit tests for the pure C++17 SimulCrypt authentication/state-machine
// library. Uses a tiny built-in harness so the suite has no external
// dependencies and can be registered with CTest.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "simcrypt/gateway.hpp"
#include "simcrypt/hmac.hpp"
#include "simcrypt/sha256.hpp"

using namespace simcrypt;

namespace {

int g_checks = 0;
int g_failures = 0;

#define SC_CHECK(cond)                                                                    \
    do {                                                                                  \
        ++g_checks;                                                                       \
        if (!(cond)) {                                                                    \
            ++g_failures;                                                                 \
            std::printf("  [FAIL] %s:%d CHECK(%s)\n", __FILE__, __LINE__, #cond);          \
        }                                                                                 \
    } while (0)

#define SC_CHECK_EQ_INT(actual, expected)                                                  \
    do {                                                                                  \
        long long sc_actual = static_cast<long long>(actual);                             \
        long long sc_expected = static_cast<long long>(expected);                        \
        ++g_checks;                                                                       \
        if (sc_actual != sc_expected) {                                                   \
            ++g_failures;                                                                 \
            std::printf("  [FAIL] %s:%d %s=%lld != %s=%lld\n", __FILE__, __LINE__,        \
                        #actual, sc_actual, #expected, sc_expected);                        \
        }                                                                                 \
    } while (0)

Bytes testKey() {
    const char* key = "0123456789abcdef0123456789abcdef";
    return Bytes(reinterpret_cast<const std::uint8_t*>(key),
                  reinterpret_cast<const std::uint8_t*>(key) + 32);
}

const Bytes kAcBytes = Bytes{0x01, 0x02, 0x03, 0x04, 0x05};

Bytes hexDecode(const char* hex) {
    Bytes out;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (const char* p = hex; *p != '\0' && p[1] != '\0'; p += 2) {
        const int hi = nibble(p[0]);
        const int lo = nibble(p[1]);
        if (hi < 0 || lo < 0) break;
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return out;
}

Bytes cwPattern(std::uint8_t seed, std::size_t length = 8) {
    Bytes cw(length);
    for (std::size_t i = 0; i < length; ++i) {
        cw[i] = static_cast<std::uint8_t>(seed + static_cast<unsigned>(i));
    }
    return cw;
}

Bytes cpCwCarrier(std::uint16_t cp, const Bytes& cw) {
    Bytes carrier;
    carrier.reserve(2 + cw.size());
    appendBeU16(carrier, cp);
    carrier.insert(carrier.end(), cw.begin(), cw.end());
    return carrier;
}

void establishStream(SecureGateway& gateway, std::uint16_t channel,
                     std::uint16_t stream, const Bytes& key,
                     std::uint8_t cw_per_msg = 1) {
    GatewayResult channel_setup =
        gateway.process(buildChannelSetupFrame(channel, 0xCA55, key, true));
    SC_CHECK(channel_setup.accepted());
    SC_CHECK(!channel_setup.response_frame.empty());

    ParsedMessage response;
    FrameError error = FrameError::None;
    SC_CHECK(parseFrame(channel_setup.response_frame, response, error));
    SC_CHECK(response.type ==
             static_cast<std::uint16_t>(MessageType::ChannelSetupResponse));
    SC_CHECK(verifyAuthentication(response, key) == AuthStatus::Ok);

    GatewayResult stream_setup = gateway.process(
        buildStreamSetupFrame(channel, stream, cw_per_msg, key, true));
    SC_CHECK(stream_setup.accepted());
    SC_CHECK(gateway.hasStream(channel, stream));
}

GatewayResult provisionCw(SecureGateway& gateway, const Bytes& key,
                         std::uint16_t channel, std::uint16_t stream,
                         std::uint16_t cp, std::uint8_t cw_per_msg,
                         const std::vector<CwCombination>& combinations,
                         bool authenticated = true,
                         const Bytes& access_criteria = kAcBytes) {
    Bytes frame = buildCwProvisionFrame(channel, stream, cp, access_criteria,
                                        cw_per_msg, combinations, key,
                                        authenticated);
    return gateway.process(frame);
}

// ---------------------------------------------------------------------------
// Crypto known-answer tests.
// ---------------------------------------------------------------------------

void test_sha256_hmac_kat() {
    SC_CHECK(sha256::hash(Bytes()) ==
             hexDecode("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    SC_CHECK(sha256::hash(hexDecode("616263")) ==
             hexDecode("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

    const Bytes rfc_key(20, 0x0b);
    const Bytes rfc_data = hexDecode(
        "4869205468657265");  // "Hi There"
    SC_CHECK(hmacSha256(rfc_key, rfc_data) ==
             hexDecode("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));

    const char* jefe_secret = "Jefe";
    const Bytes jefe_key(reinterpret_cast<const std::uint8_t*>(jefe_secret),
                         reinterpret_cast<const std::uint8_t*>(jefe_secret) + 4);
    const Bytes jefe_data = hexDecode(
        "7768617420646f2079612077616e7420666f72206e6f7468696e673f");
    SC_CHECK(hmacSha256(jefe_key, jefe_data) ==
             hexDecode("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));

    const Bytes tag(32, 0xAB);
    SC_CHECK(constantTimeEqual(tag, tag));
    Bytes other = tag;
    other[10] ^= 0x01;
    SC_CHECK(!constantTimeEqual(tag, other));
    SC_CHECK(!constantTimeEqual(Bytes(31, 0), Bytes(32, 0)));
}

// ---------------------------------------------------------------------------
// Wire encoding and canonical TLV parsing against a real-capture shape.
// ---------------------------------------------------------------------------

void test_wire_constants_and_tlv_parse() {
    const Bytes empty_cw =
        FrameBuilder(static_cast<std::uint16_t>(MessageType::CwProvision))
            .buildUnsigned();
    SC_CHECK(empty_cw == Bytes({0x03, 0x00, 0x21, 0x00, 0x05}));

    const Bytes one_param =
        FrameBuilder(0x0001).addU16(0x000E, 0x0001).buildUnsigned();
    SC_CHECK(one_param ==
             Bytes({0x03, 0x00, 0x01, 0x00, 0x0B, 0x00, 0x0E, 0x00, 0x02,
                    0x00, 0x01}));
    // Header length is 5 + (4 TLV header + 2 value) = 11 = 0x000B.
    SC_CHECK_EQ_INT(one_param.size(), 11);

    // Byte sequence shaped like the observed CW_provision capture:
    // channel=1, stream=2, CP=0x0014, CP_CW_combination(CP=0x0014 + CW).
    const Bytes captured_combo = Bytes{
        0x00, 0x14, 0x3a, 0x7f, 0xc0, 0x79, 0xcd, 0xd4, 0x19, 0xba};
    const Bytes frame =
        FrameBuilder(static_cast<std::uint16_t>(MessageType::CwProvision))
            .addU16(0x000E, 0x0001)
            .addU16(0x000F, 0x0002)
            .addU16(0x0012, 0x0014)
            .addBytes(0x0014, captured_combo)
            .buildUnsigned();

    ParsedMessage parsed;
    FrameError error = FrameError::None;
    SC_CHECK(parseFrame(frame, parsed, error));
    SC_CHECK(parsed.version == 0x03);
    SC_CHECK(parsed.type == 0x0021);
    SC_CHECK(parsed.message_length == frame.size());
    SC_CHECK_EQ_INT(parsed.tlvs.size(), 4);
    SC_CHECK(parsed.findFirst(0x000E)->length == 2);
    SC_CHECK(readBeU16(parsed.value(*parsed.findFirst(0x000E))) == 1);
    const std::vector<const ParsedTlv*> combos = parsed.findAll(0x0014);
    SC_CHECK_EQ_INT(combos.size(), 1);
    SC_CHECK(combos[0]->length == 10);
    SC_CHECK(readBeU16(parsed.value(*combos[0])) == 0x0014);
    SC_CHECK(std::memcmp(parsed.value(*combos[0]) + 2,
                        captured_combo.data() + 2, 8) == 0);

    SC_CHECK(std::string(messageTypeName(0x0021)) == "CW_provision");
    SC_CHECK(std::string(frameErrorName(FrameError::TlvLengthOverflow)) ==
             "tlv_length_overflow");
}

// ---------------------------------------------------------------------------
// CP rollover window unit behavior.
// ---------------------------------------------------------------------------

void test_cp_window_unit() {
    CpReplayWindow window(8);
    SC_CHECK(window.evaluate(0xFFFE) == CpVerdict::First);
    window.commit(0xFFFE);
    SC_CHECK(window.evaluate(0xFFFF) == CpVerdict::New);
    window.commit(0xFFFF);
    SC_CHECK(window.evaluate(0x0000) == CpVerdict::New);
    window.commit(0x0000);
    SC_CHECK(window.evaluate(0x0001) == CpVerdict::New);
    window.commit(0x0001);

    SC_CHECK(window.evaluate(0x0001) == CpVerdict::Duplicate);
    SC_CHECK(window.evaluate(0x0000) == CpVerdict::Duplicate);
    SC_CHECK(window.evaluate(0xFFFF) == CpVerdict::Duplicate);
    SC_CHECK(window.evaluate(0xFFFE) == CpVerdict::Duplicate);

    SC_CHECK(window.evaluate(0x0010) == CpVerdict::Jump);
    SC_CHECK(window.lastCp() == 0x0001);  // failed evaluation did not commit

    for (std::uint16_t cp = 2; cp <= 9; ++cp) {
        SC_CHECK(window.evaluate(cp) == CpVerdict::New);
        window.commit(cp);
    }
    SC_CHECK(window.evaluate(5) == CpVerdict::Duplicate);
    SC_CHECK(window.evaluate(1) == CpVerdict::Stale);
    SC_CHECK(window.evaluate(0) == CpVerdict::Stale);

    CpReplayWindow small(4);
    small.commit(0x0001);
    SC_CHECK(small.evaluate(0x0006) == CpVerdict::Jump);
    SC_CHECK(small.evaluate(0xFFFF) == CpVerdict::Stale);
}

// ---------------------------------------------------------------------------
// Full channel/stream lifecycle, CW delivery and close-time zeroing.
// ---------------------------------------------------------------------------

void test_lifecycle_happy_path_and_cw_zeroing() {
    const Bytes key = testKey();
    GatewayConfig config;
    config.hmac_key = key;
    config.cp_window = 16;
    SecureGateway gateway(config);

    const std::uint16_t channel = 0x0100;
    const std::uint16_t stream = 0x0200;
    establishStream(gateway, channel, stream, key);

    SC_CHECK(gateway.process(buildChannelTestFrame(channel, key, true))
                 .accepted());
    SC_CHECK(gateway.process(buildChannelStatusFrame(channel, 0, key, true))
                 .accepted());
    SC_CHECK(gateway.process(
                 buildStreamStatusFrame(channel, stream, 0, key, true))
                 .accepted());

    const Bytes cw = cwPattern(0x10);
    std::vector<CwCombination> combinations{{0, cw}};
    GatewayResult provision =
        provisionCw(gateway, key, channel, stream, 0, 1, combinations);
    SC_CHECK(provision.accepted());
    SC_CHECK_EQ_INT(provision.cw_deliveries.size(), 1);
    SC_CHECK(provision.cw_deliveries[0].cp == 0);
    SC_CHECK(provision.cw_deliveries[0].cw->size() == 8);
    SC_CHECK(std::memcmp(provision.cw_deliveries[0].cw->data(), cw.data(),
                         8) == 0);
    SC_CHECK_EQ_INT(gateway.retainedCwBytes(), 8);
    std::shared_ptr<SecureBuffer> lease = provision.cw_deliveries[0].cw;
    SC_CHECK(!lease->allZero());

    const Bytes ecm(64, 0xEE);
    GatewayResult ecm_response =
        gateway.process(buildEcmResponseFrame(channel, stream, ecm, key, true));
    SC_CHECK(ecm_response.accepted());
    SC_CHECK(ecm_response.ecm_datagram == ecm);

    GatewayResult stream_close =
        gateway.process(buildStreamCloseFrame(channel, stream, key, true));
    SC_CHECK(stream_close.accepted());
    SC_CHECK(!gateway.hasStream(channel, stream));
    SC_CHECK_EQ_INT(gateway.retainedCwBytes(), 0);
    SC_CHECK(lease->allZero());  // stream close wiped the shared CW memory

    GatewayResult after_stream_close = provisionCw(
        gateway, key, channel, stream, 1, 1, {{1, cwPattern(0x11)}});
    SC_CHECK(!after_stream_close.accepted());
    SC_CHECK(after_stream_close.reason == RejectReason::StreamClosed);

    // The channel is still active after the stream close; re-create only the
    // stream (channel_setup on an existing channel must be rejected).
    GatewayResult stream_re_setup = gateway.process(
        buildStreamSetupFrame(channel, stream, 1, key, true));
    SC_CHECK(stream_re_setup.accepted());
    SC_CHECK(gateway.hasStream(channel, stream));
    GatewayResult second_provision =
        provisionCw(gateway, key, channel, stream, 0, 1,
                    {{0, cwPattern(0x20)}});
    SC_CHECK(second_provision.accepted());
    std::shared_ptr<SecureBuffer> channel_lease =
        second_provision.cw_deliveries[0].cw;
    SC_CHECK_EQ_INT(gateway.channelCount(), 1);
    SC_CHECK_EQ_INT(gateway.streamCount(channel), 1);

    GatewayResult channel_close =
        gateway.process(buildChannelCloseFrame(channel, key, true));
    SC_CHECK(channel_close.accepted());
    SC_CHECK(!gateway.hasChannel(channel));
    SC_CHECK_EQ_INT(gateway.channelCount(), 0);
    SC_CHECK_EQ_INT(gateway.streamCount(channel), 0);
    SC_CHECK_EQ_INT(gateway.retainedCwBytes(), 0);
    SC_CHECK(channel_lease->allZero());  // cascade zeroed every stream CW

    GatewayResult after_channel_close = provisionCw(
        gateway, key, channel, stream, 0, 1, {{0, cwPattern(0x21)}});
    SC_CHECK(!after_channel_close.accepted());
    SC_CHECK(after_channel_close.reason == RejectReason::ChannelClosed);
    SC_CHECK(gateway.process(buildChannelTestFrame(channel, key, true))
                 .reason == RejectReason::ChannelClosed);
}

// ---------------------------------------------------------------------------
// Double-layer lifecycle gate: streams need established channels.
// ---------------------------------------------------------------------------

void test_gate_requires_established_channel_and_stream() {
    const Bytes key = testKey();
    SecureGateway gateway(key, 8);

    SC_CHECK(provisionCw(gateway, key, 7, 9, 0, 1,
                        {{0, cwPattern(1)}})
                 .reason == RejectReason::ChannelNotFound);
    SC_CHECK(gateway.process(buildStreamSetupFrame(7, 9, 1, key, true))
                 .reason == RejectReason::ChannelNotFound);

    SC_CHECK(gateway.process(buildChannelSetupFrame(1, 1, key, true))
                 .accepted());
    SC_CHECK(provisionCw(gateway, key, 1, 99, 0, 1,
                        {{0, cwPattern(2)}})
                 .reason == RejectReason::StreamNotFound);

    SC_CHECK(gateway.process(buildStreamSetupFrame(1, 2, 1, key, true))
                 .accepted());
    SC_CHECK(provisionCw(gateway, key, 1, 2, 0, 1,
                        {{0, cwPattern(3)}})
                 .accepted());

    SC_CHECK(gateway.process(buildChannelSetupFrame(1, 1, key, true))
                 .reason == RejectReason::ChannelAlreadyExists);
    SC_CHECK(gateway.process(buildStreamSetupFrame(1, 2, 1, key, true))
                 .reason == RejectReason::StreamAlreadyExists);
}

// ---------------------------------------------------------------------------
// Channel close cascades to all streams and zeroes all CW buffers.
// ---------------------------------------------------------------------------

void test_channel_close_cascades_all_streams() {
    const Bytes key = testKey();
    SecureGateway gateway(key, 8);
    establishStream(gateway, 10, 100, key);
    GatewayResult second_stream_setup =
        gateway.process(buildStreamSetupFrame(10, 101, 1, key, true));
    SC_CHECK(second_stream_setup.accepted());
    SC_CHECK(gateway.hasStream(10, 101));

    GatewayResult first = provisionCw(gateway, key, 10, 100, 0, 1,
                                      {{0, cwPattern(0x01)}});
    GatewayResult second = provisionCw(gateway, key, 10, 101, 0, 1,
                                        {{0, cwPattern(0x02)}});
    SC_CHECK(first.accepted());
    SC_CHECK(second.accepted());
    std::shared_ptr<SecureBuffer> lease_a = first.cw_deliveries[0].cw;
    std::shared_ptr<SecureBuffer> lease_b = second.cw_deliveries[0].cw;
    SC_CHECK_EQ_INT(gateway.retainedCwBytes(), 16);

    SC_CHECK(gateway.process(buildStreamCloseFrame(10, 100, key, true))
                 .accepted());
    SC_CHECK(!gateway.hasStream(10, 100));
    SC_CHECK(gateway.hasStream(10, 101));
    SC_CHECK(lease_a->allZero());
    SC_CHECK(!lease_b->allZero());
    SC_CHECK_EQ_INT(gateway.retainedCwBytes(), 8);

    gateway.closeChannel(10);  // transport disconnect path
    SC_CHECK(!gateway.hasChannel(10));
    SC_CHECK(lease_b->allZero());
    SC_CHECK_EQ_INT(gateway.retainedCwBytes(), 0);
}

// ---------------------------------------------------------------------------
// 16-bit CP wrap (0xFFFF -> 0x0000) and replay/old-cycle/jump blocking.
// ---------------------------------------------------------------------------

void test_cp_wrap_replay_blocking() {
    const Bytes key = testKey();
    GatewayConfig config;
    config.hmac_key = key;
    config.cp_window = 8;
    SecureGateway gateway(config);
    establishStream(gateway, 1, 1, key, 1);

    const std::uint16_t wrap_sequence[] = {0xFFFE, 0xFFFF, 0x0000, 0x0001};
    for (std::uint16_t cp : wrap_sequence) {
        GatewayResult result = provisionCw(
            gateway, key, 1, 1, cp, 1,
            {{cp, cwPattern(static_cast<std::uint8_t>(cp & 0xFF))}});
        SC_CHECK(result.accepted());
        if (!result.accepted()) {
            std::printf("    wrap CP=0x%04x rejected: %s\n", cp,
                         rejectReasonName(result.reason));
        }
    }

    const std::uint16_t replays[] = {0x0000, 0xFFFF, 0xFFFE, 0x0001};
    for (std::uint16_t cp : replays) {
        GatewayResult result = provisionCw(
            gateway, key, 1, 1, cp, 1,
            {{cp, cwPattern(static_cast<std::uint8_t>(cp & 0xFF))}});
        SC_CHECK(!result.accepted());
        SC_CHECK(result.reason == RejectReason::CpDuplicate);
    }

    GatewayResult jump = provisionCw(gateway, key, 1, 1, 0x0100, 1,
                                     {{0x0100, cwPattern(0x10)}});
    SC_CHECK(!jump.accepted());
    SC_CHECK(jump.reason == RejectReason::CpJumpOutOfWindow);

    std::uint16_t last = 0;
    SC_CHECK(gateway.lastAcceptedCp(1, 1, last));
    SC_CHECK(last == 0x0001);  // rejected jump did not advance the window

    SC_CHECK(provisionCw(gateway, key, 1, 1, 0x0002, 1,
                         {{0x0002, cwPattern(0x02)}})
                 .accepted());
}

// ---------------------------------------------------------------------------
// Authentication failure must discard the frame and never advance CP.
// ---------------------------------------------------------------------------

void test_auth_failure_does_not_advance_cp() {
    const Bytes key = testKey();
    SecureGateway gateway(key, 8);
    establishStream(gateway, 1, 1, key);

    SC_CHECK(provisionCw(gateway, key, 1, 1, 5, 1,
                         {{5, cwPattern(5)}})
                 .accepted());
    std::uint16_t last = 0;
    SC_CHECK(gateway.lastAcceptedCp(1, 1, last));
    SC_CHECK(last == 5);

    // Flip the final CW body byte of a properly signed CP=6 frame.
    Bytes tampered = buildCwProvisionFrame(
        1, 1, 6, kAcBytes, 1, {{6, cwPattern(6)}}, key, true);
    SC_CHECK(tampered.size() > 37);
    tampered[tampered.size() - 37] ^= 0xFF;
    GatewayResult bad = gateway.process(tampered);
    SC_CHECK(!bad.accepted());
    SC_CHECK(bad.reason == RejectReason::AuthMismatch);
    SC_CHECK(gateway.lastAcceptedCp(1, 1, last));
    SC_CHECK(last == 5);

    // Tamper with a header type byte: HMAC covers the header.
    Bytes header_tampered = buildCwProvisionFrame(
        1, 1, 6, kAcBytes, 1, {{6, cwPattern(6)}}, key, true);
    header_tampered[2] ^= 0x01;
    SC_CHECK(gateway.process(header_tampered).reason ==
             RejectReason::AuthMismatch);

    // The untouched CP=6 frame is still accepted afterwards.
    SC_CHECK(provisionCw(gateway, key, 1, 1, 6, 1,
                         {{6, cwPattern(6)}})
                 .accepted());
    SC_CHECK(provisionCw(gateway, key, 1, 1, 6, 1,
                         {{6, cwPattern(6)}})
                 .reason == RejectReason::CpDuplicate);

    // Required auth mode rejects unsigned frames.
    GatewayConfig required_config;
    required_config.hmac_key = key;
    required_config.auth_mode = AuthMode::Required;
    SecureGateway required_gateway(required_config);
    establishStream(required_gateway, 1, 1, key);
    Bytes unsigned_frame = buildCwProvisionFrame(
        1, 1, 0, kAcBytes, 1, {{0, cwPattern(0)}}, key, false);
    SC_CHECK(required_gateway.process(unsigned_frame).reason ==
             RejectReason::AuthMissing);

    // A frame signed with the wrong key fails constant-time verification.
    const Bytes wrong_key(32, 0x77);
    Bytes wrong_signed = buildCwProvisionFrame(
        1, 1, 0, kAcBytes, 1, {{0, cwPattern(0)}}, wrong_key, true);
    SC_CHECK(gateway.process(wrong_signed).reason ==
             RejectReason::AuthMismatch);
}

// ---------------------------------------------------------------------------
// Duplicate critical TLV shadowing / smuggling is rejected even when the
// frame carries a valid HMAC.
// ---------------------------------------------------------------------------

void test_duplicate_tlv_smuggling_blocked() {
    const Bytes key = testKey();
    SecureGateway gateway(key, 8);

    FrameBuilder duplicate_channel(
        static_cast<std::uint16_t>(MessageType::ChannelSetup));
    duplicate_channel.addU16(
        static_cast<std::uint16_t>(ParameterType::EcmChannelId), 1);
    duplicate_channel.addU16(
        static_cast<std::uint16_t>(ParameterType::EcmChannelId), 2);
    duplicate_channel.addU16(
        static_cast<std::uint16_t>(ParameterType::SuperCasId), 1);
    SC_CHECK(gateway.process(duplicate_channel.buildSigned(key)).reason ==
             RejectReason::DuplicateChannelId);
    SC_CHECK(!gateway.hasChannel(1));  // rejected frame created no state

    SC_CHECK(gateway.process(buildChannelSetupFrame(1, 1, key, true))
                 .accepted());
    SC_CHECK(gateway.process(buildStreamSetupFrame(1, 1, 1, key, true))
                 .accepted());

    FrameBuilder duplicate_cp(
        static_cast<std::uint16_t>(MessageType::CwProvision));
    duplicate_cp.addU16(
        static_cast<std::uint16_t>(ParameterType::EcmChannelId), 1);
    duplicate_cp.addU16(
        static_cast<std::uint16_t>(ParameterType::EcmStreamId), 1);
    duplicate_cp.addU16(static_cast<std::uint16_t>(ParameterType::CpNumber), 0);
    duplicate_cp.addU16(static_cast<std::uint16_t>(ParameterType::CpNumber), 1);
    duplicate_cp.addBytes(
        static_cast<std::uint16_t>(ParameterType::AccessCriteria), kAcBytes);
    duplicate_cp.addU8(static_cast<std::uint16_t>(ParameterType::CwPerMsg), 1);
    duplicate_cp.addBytes(
        static_cast<std::uint16_t>(ParameterType::CpCwCombination),
        cpCwCarrier(0, cwPattern(1)));
    SC_CHECK(gateway.process(duplicate_cp.buildSigned(key)).reason ==
             RejectReason::DuplicateCpNumber);

    FrameBuilder duplicate_ac(
        static_cast<std::uint16_t>(MessageType::CwProvision));
    duplicate_ac.addU16(
        static_cast<std::uint16_t>(ParameterType::EcmChannelId), 1);
    duplicate_ac.addU16(
        static_cast<std::uint16_t>(ParameterType::EcmStreamId), 1);
    duplicate_ac.addU16(static_cast<std::uint16_t>(ParameterType::CpNumber), 0);
    duplicate_ac.addBytes(
        static_cast<std::uint16_t>(ParameterType::AccessCriteria), kAcBytes);
    duplicate_ac.addBytes(
        static_cast<std::uint16_t>(ParameterType::AccessCriteria),
        Bytes{0x09, 0x09});
    duplicate_ac.addU8(static_cast<std::uint16_t>(ParameterType::CwPerMsg), 1);
    duplicate_ac.addBytes(
        static_cast<std::uint16_t>(ParameterType::CpCwCombination),
        cpCwCarrier(0, cwPattern(1)));
    SC_CHECK(gateway.process(duplicate_ac.buildSigned(key)).reason ==
             RejectReason::DuplicateAccessCriteria);

    FrameBuilder duplicate_stream(
        static_cast<std::uint16_t>(MessageType::StreamSetup));
    duplicate_stream.addU16(
        static_cast<std::uint16_t>(ParameterType::EcmChannelId), 1);
    duplicate_stream.addU16(
        static_cast<std::uint16_t>(ParameterType::EcmStreamId), 1);
    duplicate_stream.addU16(
        static_cast<std::uint16_t>(ParameterType::EcmStreamId), 2);
    SC_CHECK(gateway.process(duplicate_stream.buildSigned(key)).reason ==
             RejectReason::DuplicateStreamId);
}

// ---------------------------------------------------------------------------
// Canonical framing rejects length smuggling, trailing bytes and zero CW.
// ---------------------------------------------------------------------------

void test_canonical_length_and_zero_cw_rejections() {
    const Bytes key = testKey();
    SecureGateway gateway(key, 8);
    establishStream(gateway, 1, 1, key);

    const Bytes valid = buildCwProvisionFrame(
        1, 1, 0, kAcBytes, 1, {{0, cwPattern(0x30)}}, key, true);

    // Extra trailing redundancy beyond the declared message_length.
    Bytes trailed = valid;
    trailed.push_back(0x00);
    SC_CHECK(gateway.process(trailed).reason ==
             RejectReason::FrameLengthMismatch);

    // Header length field disagrees with the actual buffer size.
    Bytes bad_length = valid;
    writeBeU16(bad_length.data() + 3,
               static_cast<std::uint16_t>(valid.size() - 1));
    SC_CHECK(gateway.process(bad_length).reason ==
             RejectReason::FrameLengthMismatch);

    // Unsupported protocol version.
    Bytes bad_version = valid;
    bad_version[0] = 0x02;
    SC_CHECK(gateway.process(bad_version).reason == RejectReason::BadVersion);

    // TLV declared length runs past the message body.
    ParsedMessage parsed;
    FrameError error = FrameError::None;
    SC_CHECK(parseFrame(valid, parsed, error));
    const ParsedTlv* combo_tlv =
        parsed.findFirst(static_cast<std::uint16_t>(ParameterType::CpCwCombination));
    SC_CHECK(combo_tlv != nullptr);
    Bytes overflow = valid;
    writeBeU16(overflow.data() + combo_tlv->offset + 2, 0xFFFF);
    SC_CHECK(gateway.process(overflow).reason ==
             RejectReason::TlvLengthOverflow);

    // Body with a stray trailing byte after the well-formed TLVs.
    Bytes stray = Bytes{0x03, 0x00, 0x03, 0x00, 0x0C, 0x00, 0x0E,
                         0x00, 0x02, 0x00, 0x01, 0xAA};
    SC_CHECK(gateway.process(stray).reason == RejectReason::TlvTruncated);

    // Truncated header.
    SC_CHECK(gateway.process(Bytes{0x03, 0x00}).reason ==
             RejectReason::TruncatedFrame);

    // Zero-length CW inside a CP_CW_combination (value is only the 2-byte CP).
    FrameBuilder zero_cw(
        static_cast<std::uint16_t>(MessageType::CwProvision));
    zero_cw.addU16(static_cast<std::uint16_t>(ParameterType::EcmChannelId), 1);
    zero_cw.addU16(static_cast<std::uint16_t>(ParameterType::EcmStreamId), 1);
    zero_cw.addU16(static_cast<std::uint16_t>(ParameterType::CpNumber), 0);
    zero_cw.addBytes(
        static_cast<std::uint16_t>(ParameterType::AccessCriteria), kAcBytes);
    zero_cw.addU8(static_cast<std::uint16_t>(ParameterType::CwPerMsg), 1);
    zero_cw.addRaw(static_cast<std::uint16_t>(ParameterType::CpCwCombination),
                   Bytes{0x00, 0x00}.data(), 2);
    SC_CHECK(gateway.process(zero_cw.buildSigned(key)).reason ==
             RejectReason::CwEmpty);
}

// ---------------------------------------------------------------------------
// CW carrier count must equal CW_per_msg; contiguous CP sequence checked.
// ---------------------------------------------------------------------------

void test_cw_count_and_sequence_policy() {
    const Bytes key = testKey();
    SecureGateway gateway(key, 8);
    establishStream(gateway, 1, 1, key);

    SC_CHECK(provisionCw(gateway, key, 1, 1, 0, 2,
                         {{0, cwPattern(1)}})
                 .reason == RejectReason::CwCountMismatch);
    SC_CHECK(provisionCw(gateway, key, 1, 1, 0, 1,
                         {{0, cwPattern(1)}, {1, cwPattern(2)}})
                 .reason == RejectReason::CwCountMismatch);
    SC_CHECK(provisionCw(gateway, key, 1, 1, 0, 2,
                         {{0, cwPattern(1)}, {5, cwPattern(2)}})
                 .reason == RejectReason::CwCpSequenceMismatch);

    GatewayResult ok = provisionCw(
        gateway, key, 1, 1, 0, 2,
        {{0, cwPattern(1)}, {1, cwPattern(2)}});
    SC_CHECK(ok.accepted());
    SC_CHECK_EQ_INT(ok.cw_deliveries.size(), 2);
    SC_CHECK(ok.cw_deliveries[0].cp == 0);
    SC_CHECK(ok.cw_deliveries[1].cp == 1);

    // Configured fixed CW length enforcement.
    GatewayConfig length_config;
    length_config.hmac_key = key;
    length_config.expected_cw_length = 16;
    SecureGateway length_gateway(length_config);
    establishStream(length_gateway, 1, 1, key);
    SC_CHECK(provisionCw(length_gateway, key, 1, 1, 0, 1,
                         {{0, cwPattern(1, 8)}})
                 .reason == RejectReason::CwLengthMismatch);
    SC_CHECK(provisionCw(length_gateway, key, 1, 1, 0, 1,
                         {{0, cwPattern(1, 16)}})
                 .accepted());
}

// ---------------------------------------------------------------------------
// AuthMode::Disabled keeps the library usable for trusted transport links.
// ---------------------------------------------------------------------------

void test_auth_disabled_mode() {
    GatewayConfig config;
    config.auth_mode = AuthMode::Disabled;
    SecureGateway gateway(config);

    SC_CHECK(gateway.process(buildChannelSetupFrame(1, 1, Bytes{}, false))
                 .accepted());
    SC_CHECK(gateway.process(buildStreamSetupFrame(1, 1, 1, Bytes{}, false))
                 .accepted());
    SC_CHECK(provisionCw(gateway, Bytes{}, 1, 1, 0, 1,
                         {{0, cwPattern(9)}}, false)
                 .accepted());
}

void test_auth_optional_mode() {
    const Bytes key = testKey();
    GatewayConfig config;
    config.hmac_key = key;
    config.auth_mode = AuthMode::Optional;
    SecureGateway gateway(config);

    // Unsigned setup is allowed in Optional mode.
    SC_CHECK(gateway.process(buildChannelSetupFrame(1, 1, key, false))
                 .accepted());
    SC_CHECK(gateway.process(buildStreamSetupFrame(1, 1, 1, key, false))
                 .accepted());

    // A correctly authenticated frame is accepted.
    SC_CHECK(provisionCw(gateway, key, 1, 1, 0, 1,
                         {{0, cwPattern(1)}}, true)
                 .accepted());

    // A present but invalid authentication TLV still fails closed.
    Bytes bad = buildCwProvisionFrame(
        1, 1, 1, kAcBytes, 1, {{1, cwPattern(2)}}, key, true);
    bad[bad.size() - 37] ^= 0xFF;
    SC_CHECK(gateway.process(bad).reason == RejectReason::AuthMismatch);

    // An unsigned CW_provision (no auth TLV) is allowed in Optional mode
    // and still passes the lifecycle/CP gates.
    SC_CHECK(provisionCw(gateway, key, 1, 1, 2, 1,
                         {{2, cwPattern(3)}}, false)
                 .accepted());
}

// ---------------------------------------------------------------------------
// Every supported message type round-trips through the codec.
// ---------------------------------------------------------------------------

void test_all_message_types_codec_roundtrip() {
    const Bytes key = testKey();
    const std::uint16_t types[] = {
        static_cast<std::uint16_t>(MessageType::ChannelSetup),
        static_cast<std::uint16_t>(MessageType::ChannelTest),
        static_cast<std::uint16_t>(MessageType::ChannelStatus),
        static_cast<std::uint16_t>(MessageType::ChannelClose),
        static_cast<std::uint16_t>(MessageType::StreamSetup),
        static_cast<std::uint16_t>(MessageType::StreamStatus),
        static_cast<std::uint16_t>(MessageType::StreamClose),
        static_cast<std::uint16_t>(MessageType::CwProvision),
        static_cast<std::uint16_t>(MessageType::EcmResponse)};

    for (std::uint16_t type : types) {
        FrameBuilder builder(type);
        builder.addU16(0x000E, 1);
        builder.addU16(0x000F, 2);
        const Bytes frame = builder.buildSigned(key);
        ParsedMessage parsed;
        FrameError error = FrameError::None;
        SC_CHECK(parseFrame(frame, parsed, error));
        SC_CHECK(parsed.type == type);
        SC_CHECK(verifyAuthentication(parsed, key) == AuthStatus::Ok);
        SC_CHECK(verifyAuthentication(parsed, Bytes(32, 0x01)) ==
                 AuthStatus::Mismatch);
    }

    // Multiple auth TLVs are rejected.
    FrameBuilder builder(
        static_cast<std::uint16_t>(MessageType::ChannelTest));
    builder.addU16(0x000E, 1);
    Bytes single = builder.buildSigned(key);
    ParsedMessage parsed;
    FrameError error = FrameError::None;
    SC_CHECK(parseFrame(single, parsed, error));
    Bytes region;
    region.insert(region.end(), single.data(), single.data() + HEADER_SIZE);
    for (const ParsedTlv& tlv : parsed.tlvs) {
        if (tlv.type == AUTH_HMAC_SHA256_TAG) continue;
        region.insert(region.end(), single.data() + tlv.offset,
                      single.data() + tlv.offset + parsed.tlvTotalSize(tlv));
    }
    const Bytes mac = hmacSha256(key, region);
    FrameBuilder double_auth(
        static_cast<std::uint16_t>(MessageType::ChannelTest));
    double_auth.addU16(0x000E, 1);
    double_auth.addBytes(AUTH_HMAC_SHA256_TAG, mac);
    double_auth.addBytes(AUTH_HMAC_SHA256_TAG, mac);
    SC_CHECK(SecureGateway(key, 8)
                 .process(double_auth.buildUnsigned())
                 .reason == RejectReason::AuthMultiple);
}

// ---------------------------------------------------------------------------
// SecureBuffer zeroing semantics and transport framing probe.
// ---------------------------------------------------------------------------

void test_secure_buffer_and_framing() {
    const Bytes data = cwPattern(0x77, 16);
    auto buffer = std::make_shared<SecureBuffer>(data.data(), data.size());
    SC_CHECK(!buffer->allZero());
    buffer->wipe();
    SC_CHECK(buffer->allZero());
    SC_CHECK_EQ_INT(buffer->size(), 16);

    SecureBuffer moved(std::move(*buffer));
    SC_CHECK(moved.allZero());
    SC_CHECK_EQ_INT(moved.size(), 16);

    SecureBuffer direct(data);
    SC_CHECK_EQ_INT(direct.size(), 16);
    SC_CHECK(!direct.allZero());
    direct.wipe();
    SC_CHECK(direct.allZero());

    const Bytes frame =
        FrameBuilder(static_cast<std::uint16_t>(MessageType::CwProvision))
            .buildUnsigned();
    std::size_t total = 0;
    SC_CHECK(probeFrameLength(frame.data(), 3, total) ==
             FrameProbe::NeedMoreHeader);
    SC_CHECK(probeFrameLength(frame.data(), frame.size(), total) ==
             FrameProbe::Complete);
    SC_CHECK_EQ_INT(total, 5);

    Bytes bad_header = frame;
    bad_header[0] = 0x02;
    SC_CHECK(probeFrameLength(bad_header.data(), bad_header.size(), total) ==
             FrameProbe::InvalidHeader);
}

// Deterministic robustness/fuzz pass: malformed, mutated and truncated input
// must always be rejected cleanly (also exercised under ASan/UBSan via ctest).
void test_fuzz_robustness() {
    const Bytes key = testKey();
    SecureGateway gateway(key, 8);
    establishStream(gateway, 1, 1, key);

    std::uint32_t rng_state = 0x12345678u;
    auto random_u32 = [&rng_state]() -> std::uint32_t {
        std::uint32_t x = rng_state;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        rng_state = x;
        return x;
    };

    for (int iteration = 0; iteration < 3000; ++iteration) {
        const std::size_t length = random_u32() % 96;
        Bytes buffer(length);
        for (std::uint8_t& byte : buffer) {
            byte = static_cast<std::uint8_t>(random_u32() & 0xFFu);
        }
        GatewayResult result = gateway.process(buffer);
        SC_CHECK(result.decision == Decision::Rejected ||
                 result.decision == Decision::Accepted);
        ParsedMessage parsed;
        FrameError error = FrameError::None;
        parseFrame(buffer, parsed, error);
        std::size_t total = 0;
        probeFrameLength(buffer.data(), buffer.size(), total);
    }

    const Bytes good = buildCwProvisionFrame(
        1, 1, 0, kAcBytes, 1, {{0, cwPattern(7)}}, key, true);
    for (int iteration = 0; iteration < 2000; ++iteration) {
        Bytes mutated = good;
        const std::size_t position = random_u32() % mutated.size();
        mutated[position] = static_cast<std::uint8_t>(
            mutated[position] ^ (1u << (random_u32() % 8)));
        GatewayResult result = gateway.process(mutated);
        SC_CHECK(result.decision == Decision::Rejected ||
                 result.decision == Decision::Accepted);
    }

    for (std::size_t length = 0; length <= good.size(); ++length) {
        Bytes prefix(good.data(), good.data() + length);
        gateway.process(prefix);
    }
    SC_CHECK(true);
}

using TestFn = void (*)();

struct TestCase {
    const char* name;
    TestFn function;
};

}  // namespace

int main() {
    const TestCase cases[] = {
        {"sha256_hmac_known_answers", test_sha256_hmac_kat},
        {"wire_constants_and_tlv_parse", test_wire_constants_and_tlv_parse},
        {"cp_window_unit_wrap", test_cp_window_unit},
        {"lifecycle_happy_path_cw_zeroing",
         test_lifecycle_happy_path_and_cw_zeroing},
        {"gate_requires_channel_and_stream",
         test_gate_requires_established_channel_and_stream},
        {"channel_close_cascade_zeroes_all_streams",
         test_channel_close_cascades_all_streams},
        {"cp_wrap_replay_blocking", test_cp_wrap_replay_blocking},
        {"auth_failure_does_not_advance_cp",
         test_auth_failure_does_not_advance_cp},
        {"duplicate_tlv_smuggling_blocked",
         test_duplicate_tlv_smuggling_blocked},
        {"canonical_length_and_zero_cw",
         test_canonical_length_and_zero_cw_rejections},
        {"cw_count_and_sequence_policy", test_cw_count_and_sequence_policy},
        {"auth_disabled_mode", test_auth_disabled_mode},
        {"auth_optional_mode", test_auth_optional_mode},
        {"all_message_types_codec_roundtrip",
         test_all_message_types_codec_roundtrip},
        {"secure_buffer_and_framing", test_secure_buffer_and_framing},
        {"fuzz_robustness", test_fuzz_robustness},
    };

    for (const TestCase& test_case : cases) {
        std::printf("== %s ==\n", test_case.name);
        test_case.function();
    }

    std::printf("\n=== %d checks, %d failures ===\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
