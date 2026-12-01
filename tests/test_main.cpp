#include "gsb/gsb.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

using namespace gsb;

namespace {

int g_check_failures = 0;
int g_test_failures = 0;

void report_check_failure(const char* expression, const char* file, int line) {
    ++g_check_failures;
    std::printf("  CHECK FAILED %s:%d: %s\n", file, line, expression);
}

#define CHECK(condition)                                                                      \
    do {                                                                                      \
        if (!(condition)) {                                                                   \
            report_check_failure(#condition, __FILE__, __LINE__);                             \
        }                                                                                     \
    } while (0)

template <typename Actual, typename Expected>
void check_equal(const Actual& actual,
                 const Expected& expected,
                 const char* expression,
                 const char* file,
                 int line) {
    if (!(actual == expected)) {
        ++g_check_failures;
        std::printf("  CHECK_EQ FAILED %s:%d: %s\n", file, line, expression);
    }
}

#define CHECK_EQ(actual, expected)                                                            \
    check_equal((actual), (expected), #actual " == " #expected, __FILE__, __LINE__)

std::string hex_encode(const std::uint8_t* data, std::size_t length) {
    static const char kHex[] = "0123456789abcdef";
    std::string result;
    result.resize(length * 2U);
    for (std::size_t index = 0; index < length; ++index) {
        result[index * 2U] = kHex[(data[index] >> 4) & 0x0FU];
        result[index * 2U + 1U] = kHex[data[index] & 0x0FU];
    }
    return result;
}

int hex_nibble(char character) {
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'a' && character <= 'f') return character - 'a' + 10;
    if (character >= 'A' && character <= 'F') return character - 'A' + 10;
    return -1;
}

std::vector<std::uint8_t> hex_decode(const std::string& hex) {
    std::vector<std::uint8_t> result;
    result.reserve(hex.size() / 2U);
    for (std::size_t index = 0; index + 1U < hex.size(); index += 2U) {
        const int high = hex_nibble(hex[index]);
        const int low = hex_nibble(hex[index + 1U]);
        if (high < 0 || low < 0) {
            continue;
        }
        result.push_back(static_cast<std::uint8_t>((high << 4) | low));
    }
    return result;
}

std::vector<std::uint8_t> bytes_from_string(const std::string& value) {
    std::vector<std::uint8_t> result;
    result.reserve(value.size());
    for (char character : value) {
        result.push_back(static_cast<std::uint8_t>(character));
    }
    return result;
}

void append_u16(std::vector<std::uint8_t>& output, std::uint16_t value) {
    std::uint8_t bytes[2];
    store_be16(bytes, value);
    output.insert(output.end(), bytes, bytes + sizeof(bytes));
}

void append_u32(std::vector<std::uint8_t>& output, std::uint32_t value) {
    std::uint8_t bytes[4];
    store_be32(bytes, value);
    output.insert(output.end(), bytes, bytes + sizeof(bytes));
}

void append_bytes(std::vector<std::uint8_t>& output,
                 std::initializer_list<std::uint8_t> bytes) {
    output.insert(output.end(), bytes.begin(), bytes.end());
}

using AuthKey = std::array<std::uint8_t, kSha1DigestSize>;

AuthKey test_auth_key() {
    AuthKey key{};
    for (std::size_t index = 0; index < key.size(); ++index) {
        key[index] = static_cast<std::uint8_t>(index);
    }
    return key;
}

std::vector<std::uint8_t> interleaved_frame(std::uint8_t channel,
                                           const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> frame;
    frame.reserve(kInterleavedHeaderSize + payload.size());
    frame.push_back(static_cast<std::uint8_t>('$'));
    frame.push_back(channel);
    append_u16(frame, static_cast<std::uint16_t>(payload.size()));
    frame.insert(frame.end(), payload.begin(), payload.end());
    return frame;
}

struct SrtpFixture {
    std::uint16_t sequence = 1;
    std::uint32_t timestamp = 0x11223344U;
    std::uint32_t ssrc = 0x12345678U;
    std::uint8_t payload_type = 96;
    bool marker = true;
    std::vector<std::uint8_t> payload = {0xAAU, 0xBBU, 0xCCU, 0xDDU};
    bool extension = false;
    std::uint16_t extension_words = 1;
    std::vector<std::uint8_t> extension_data = {0x01U, 0x02U, 0x03U, 0x04U};
};

std::vector<std::uint8_t> make_srtp_packet(const AuthKey& key,
                                             std::uint32_t roc,
                                             const SrtpFixture& fixture) {
    std::vector<std::uint8_t> packet;
    packet.push_back(static_cast<std::uint8_t>(
        0x80U | (fixture.extension ? 0x10U : 0U)));
    packet.push_back(static_cast<std::uint8_t>(
        (fixture.marker ? 0x80U : 0U) | (fixture.payload_type & 0x7FU)));
    append_u16(packet, fixture.sequence);
    append_u32(packet, fixture.timestamp);
    append_u32(packet, fixture.ssrc);

    if (fixture.extension) {
        append_u16(packet, 0xABCDU);
        append_u16(packet, fixture.extension_words);
        packet.insert(packet.end(), fixture.extension_data.begin(),
                      fixture.extension_data.end());
    }

    packet.insert(packet.end(), fixture.payload.begin(), fixture.payload.end());

    std::vector<std::uint8_t> authenticated = packet;
    append_u32(authenticated, roc);

    std::uint8_t tag[kHmacSha180TagSize];
    hmac_sha1_80(key.data(), key.size(), authenticated.data(), authenticated.size(), tag);
    packet.insert(packet.end(), tag, tag + kHmacSha180TagSize);
    return packet;
}

std::vector<std::uint8_t> default_rtcp_body() {
    return hex_decode("80c800030000000112345678deadbeef");
}

std::vector<std::uint8_t> make_srtcp_packet(const AuthKey& key,
                                             std::uint32_t index,
                                             bool encrypted = true,
                                             const std::vector<std::uint8_t>& body =
                                                 default_rtcp_body()) {
    std::vector<std::uint8_t> packet = body;
    const std::uint32_t control =
        (encrypted ? 0x80000000U : 0U) | (index & 0x7FFFFFFFU);
    append_u32(packet, control);

    std::uint8_t tag[kHmacSha180TagSize];
    hmac_sha1_80(key.data(), key.size(), packet.data(), packet.size(), tag);
    packet.insert(packet.end(), tag, tag + kHmacSha180TagSize);
    return packet;
}

const char* kSetupText =
    "SETUP rtsp://camera.example/stream1 RTSP/1.0\r\n"
    "CSeq: 1\r\n"
    "Transport: RTP/AVP/TCP;unicast;interleaved=0-1;ssrc=12345678\r\n"
    "\r\n";

const char* kFixedSrtpHex =
    "80e000011122334412345678aabbccdd"
    "e51a163350686eb30332";

const char* kFixedSrtcpHex =
    "80c800030000000112345678deadbeef"
    "80000001"
    "c58ee3da65d452cef635";

void test_sha1_and_hmac_known_vectors() {
    std::uint8_t digest[kSha1DigestSize];
    sha1(nullptr, 0, digest);
    CHECK_EQ(hex_encode(digest, kSha1DigestSize),
             std::string("da39a3ee5e6b4b0d3255bfef95601890afd80709"));

    const char* abc = "abc";
    sha1(reinterpret_cast<const std::uint8_t*>(abc), 3, digest);
    CHECK_EQ(hex_encode(digest, kSha1DigestSize),
             std::string("a9993e364706816aba3e25717850c26c9cd0d89d"));

    AuthKey key{};
    key.fill(0x0BU);
    const char* hi_there = "Hi There";
    std::uint8_t mac[kSha1DigestSize];
    hmac_sha1(key.data(), key.size(), reinterpret_cast<const std::uint8_t*>(hi_there),
              std::strlen(hi_there), mac);
    CHECK_EQ(hex_encode(mac, kSha1DigestSize),
             std::string("b617318655057264e28bc0b6fb378c8ef146be00"));

    const std::string jefe = "Jefe";
    const std::string message = "what do ya want for nothing?";
    hmac_sha1(reinterpret_cast<const std::uint8_t*>(jefe.data()), jefe.size(),
              reinterpret_cast<const std::uint8_t*>(message.data()), message.size(), mac);
    CHECK_EQ(hex_encode(mac, kSha1DigestSize),
             std::string("effcdf6ae5eb2fa2d27416d5f184df9c259a7c79"));
}

void test_rtsp_compliant_framing_and_chunking() {
    const AuthKey key = test_auth_key();
    const std::vector<std::uint8_t> setup = bytes_from_string(kSetupText);
    const std::vector<std::uint8_t> srtp_packet = hex_decode(kFixedSrtpHex);
    const std::vector<std::uint8_t> srtcp_packet = hex_decode(kFixedSrtcpHex);
    const std::vector<std::uint8_t> channel_zero = interleaved_frame(0, srtp_packet);
    const std::vector<std::uint8_t> channel_one = interleaved_frame(1, srtcp_packet);

    std::vector<std::uint8_t> stream = setup;
    stream.insert(stream.end(), channel_zero.begin(), channel_zero.end());
    stream.insert(stream.end(), channel_one.begin(), channel_one.end());

    RtspTextMessage text_message;
    const Status text_status =
        parse_rtsp_text_message(setup.data(), setup.size(), text_message);
    CHECK(text_status.ok());
    CHECK_EQ(text_message.method, std::string("SETUP"));
    CHECK_EQ(text_message.target, std::string("rtsp://camera.example/stream1"));
    CHECK(text_message.find_header("Transport") != nullptr);
    CHECK_EQ(text_message.consumed, setup.size());

    RtspInterleavedFrame direct_frame;
    const Status direct_status = parse_rtsp_interleaved_frame(
        channel_zero.data(), channel_zero.size(), direct_frame);
    CHECK(direct_status.ok());
    CHECK_EQ(direct_frame.channel, static_cast<std::uint8_t>(0));
    CHECK_EQ(direct_frame.length, static_cast<std::uint16_t>(srtp_packet.size()));
    CHECK_EQ(direct_frame.payload, srtp_packet);

    RtspStreamDemuxer demuxer;
    const Status feed_status = demuxer.feed(stream.data(), stream.size());
    CHECK(feed_status.ok());
    CHECK(demuxer.finish().ok());
    std::vector<RtspEvent> events = demuxer.take_events();
    CHECK_EQ(events.size(), static_cast<std::size_t>(3));
    CHECK(events[0].type == RtspEventType::TextMessage);
    CHECK_EQ(events[0].text.method, std::string("SETUP"));
    CHECK(demuxer.channels().is_registered(0));
    CHECK(demuxer.channels().is_registered(1));
    CHECK(!demuxer.channels().is_registered(2));

    CHECK(events[1].type == RtspEventType::InterleavedFrame);
    CHECK_EQ(events[1].frame.channel, static_cast<std::uint8_t>(0));
    CHECK_EQ(events[1].frame.payload, srtp_packet);
    CHECK(events[2].type == RtspEventType::InterleavedFrame);
    CHECK_EQ(events[2].frame.channel, static_cast<std::uint8_t>(1));
    CHECK_EQ(events[2].frame.payload, srtcp_packet);

    RtspStreamDemuxer chunked;
    for (std::size_t offset = 0; offset < stream.size();) {
        const std::size_t chunk_size =
            std::min(stream.size() - offset, static_cast<std::size_t>(1 + offset % 7U));
        const Status chunk_status =
            chunked.feed(stream.data() + offset, chunk_size);
        CHECK(chunk_status.ok());
        offset += chunk_size;
    }
    CHECK(chunked.finish().ok());
    CHECK_EQ(chunked.take_events().size(), static_cast<std::size_t>(3));

    SrtpSession srtp_session;
    const Status srtp_status = srtp_session.verify(
        events[1].frame.payload.data(), events[1].frame.payload.size(),
        key.data(), key.size());
    CHECK(srtp_status.ok());
    SrtcpSession srtcp_session;
    const Status srtcp_status = srtcp_session.verify(
        events[2].frame.payload.data(), events[2].frame.payload.size(),
        key.data(), key.size());
    CHECK(srtcp_status.ok());
}

void test_rtsp_framing_errors() {
    std::vector<std::uint8_t> truncated_payload = {
        static_cast<std::uint8_t>('$'), 0x00U, 0x00U, 0x0AU, 'a', 'b', 'c'};

    RtspStreamDemuxer truncated_demuxer;
    truncated_demuxer.channels().register_channel(0);
    CHECK(truncated_demuxer.feed(truncated_payload.data(), truncated_payload.size()).ok());
    CHECK(truncated_demuxer.events().empty());
    const Status end_status = truncated_demuxer.finish();
    CHECK_EQ(end_status.code, ErrorCode::TruncatedFrame);

    RtspInterleavedFrame truncated_frame;
    const Status one_shot = parse_rtsp_interleaved_frame(
        truncated_payload.data(), truncated_payload.size(), truncated_frame);
    CHECK_EQ(one_shot.code, ErrorCode::TruncatedFrame);

    const std::vector<std::uint8_t> short_header = {static_cast<std::uint8_t>('$'), 0x02U};
    RtspStreamDemuxer short_demuxer;
    CHECK(short_demuxer.feed(short_header.data(), short_header.size()).ok());
    CHECK_EQ(short_demuxer.finish().code, ErrorCode::TruncatedFrame);

    const std::vector<std::uint8_t> oversized = {
        static_cast<std::uint8_t>('$'), 0x02U, 0xFFU, 0xFFU};
    RtspStreamDemuxer oversized_demuxer;
    const Status oversized_status = oversized_demuxer.feed(oversized.data(), oversized.size());
    CHECK_EQ(oversized_status.code, ErrorCode::FrameTooLarge);

    RtspLimits small_limits;
    small_limits.max_interleaved_payload = 1U;
    RtspInterleavedFrame oversized_frame;
    CHECK_EQ(parse_rtsp_interleaved_frame(oversized.data(), oversized.size(),
                                          oversized_frame, small_limits)
                 .code,
             ErrorCode::FrameTooLarge);

    const std::vector<std::uint8_t> unregistered = {
        static_cast<std::uint8_t>('$'), 0x07U, 0x00U, 0x01U, 'x'};
    RtspStreamDemuxer unregistered_demuxer;
    CHECK_EQ(unregistered_demuxer.feed(unregistered.data(), unregistered.size()).code,
             ErrorCode::ChannelNotRegistered);

    RtspChannelRegistry registry;
    registry.register_channel(0);
    RtspInterleavedFrame unregistered_frame;
    CHECK_EQ(parse_rtsp_interleaved_frame(unregistered.data(), unregistered.size(),
                                         unregistered_frame, RtspLimits{}, &registry)
                 .code,
             ErrorCode::ChannelNotRegistered);

    RtspChannelRegistry range_registry;
    CHECK(range_registry.register_range(0, 3));
    CHECK(range_registry.is_registered(0));
    CHECK(range_registry.is_registered(3));
    CHECK(!range_registry.is_registered(4));
    CHECK(!range_registry.register_range(255, 256));
}

Status parse_rtsp_text(const std::string& text, RtspTextMessage& message) {
    const std::vector<std::uint8_t> bytes = bytes_from_string(text);
    return parse_rtsp_text_message(bytes.data(), bytes.size(), message);
}

void test_rtsp_smuggling_and_traversal() {
    const std::string conflicting_content_length =
        "DESCRIBE rtsp://camera.example/stream RTSP/1.0\r\n"
        "CSeq: 2\r\n"
        "Content-Length: 0\r\n"
        "Content-Length: 42\r\n"
        "\r\n";
    RtspTextMessage conflict_message;
    CHECK_EQ(parse_rtsp_text(conflicting_content_length, conflict_message).code,
             ErrorCode::DuplicateContentLength);

    const std::string injected_transport =
        "DESCRIBE rtsp://camera.example/stream RTSP/1.0\r\n"
        "CSeq: 1\r\n"
        "User-Agent: probe\r\n"
        "Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n"
        "\r\n";
    RtspTextMessage transport_message;
    CHECK_EQ(parse_rtsp_text(injected_transport, transport_message).code,
             ErrorCode::HeaderInjection);

    const std::string injected_session =
        "DESCRIBE rtsp://camera.example/stream RTSP/1.0\r\n"
        "CSeq: 1\r\n"
        "Session: injected-session\r\n"
        "\r\n";
    RtspTextMessage session_message;
    CHECK_EQ(parse_rtsp_text(injected_session, session_message).code,
             ErrorCode::HeaderInjection);

    const std::string duplicate_transport =
        "SETUP rtsp://camera.example/stream RTSP/1.0\r\n"
        "CSeq: 1\r\n"
        "Transport: RTP/AVP/TCP;interleaved=0\r\n"
        "Transport: RTP/AVP/TCP;interleaved=1\r\n"
        "\r\n";
    RtspTextMessage duplicate_transport_message;
    CHECK_EQ(parse_rtsp_text(duplicate_transport, duplicate_transport_message).code,
             ErrorCode::HeaderInjection);

    const std::string legitimate_play =
        "PLAY rtsp://camera.example/stream RTSP/1.0\r\n"
        "CSeq: 3\r\n"
        "Session: 12345678;timeout=60\r\n"
        "Range: npt=0.000-\r\n"
        "\r\n";
    RtspTextMessage play_message;
    CHECK(parse_rtsp_text(legitimate_play, play_message).ok());
    CHECK(play_message.find_header("Session") != nullptr);

    const std::string traversal_absolute =
        "DESCRIBE rtsp://camera.example/../../admin RTSP/1.0\r\n"
        "CSeq: 1\r\n\r\n";
    RtspTextMessage traversal_message;
    CHECK_EQ(parse_rtsp_text(traversal_absolute, traversal_message).code,
             ErrorCode::PathTraversal);

    const std::string traversal_encoded =
        "DESCRIBE rtsp://camera.example/%2e%2e/%2e%2e/admin RTSP/1.0\r\n"
        "CSeq: 1\r\n\r\n";
    RtspTextMessage encoded_message;
    CHECK_EQ(parse_rtsp_text(traversal_encoded, encoded_message).code,
             ErrorCode::PathTraversal);

    const std::string traversal_origin =
        "DESCRIBE /../../admin RTSP/1.0\r\n"
        "CSeq: 1\r\n\r\n";
    RtspTextMessage origin_message;
    CHECK_EQ(parse_rtsp_text(traversal_origin, origin_message).code,
             ErrorCode::PathTraversal);

    CHECK(rtsp_target_has_path_traversal("rtsp://host/../../admin"));
    CHECK(rtsp_target_has_path_traversal("rtsp://host/..\\..\\admin"));
    CHECK(!rtsp_target_has_path_traversal("rtsp://host:554/live/stream?token=abc"));
    CHECK(!rtsp_target_has_path_traversal("/live/camera-01/main"));
}

void test_srtp_fixed_authentication_and_header() {
    const AuthKey key = test_auth_key();
    const std::vector<std::uint8_t> packet = hex_decode(kFixedSrtpHex);

    SrtpSession session;
    SrtpHeaderInfo header;
    const Status status = session.verify(packet.data(), packet.size(), key.data(),
                                         key.size(), &header);
    CHECK(status.ok());
    CHECK_EQ(header.version, static_cast<std::uint8_t>(2));
    CHECK(!header.padding);
    CHECK(!header.extension);
    CHECK_EQ(header.csrc_count, static_cast<std::uint8_t>(0));
    CHECK(header.marker);
    CHECK_EQ(header.payload_type, static_cast<std::uint8_t>(96));
    CHECK_EQ(header.sequence, static_cast<std::uint16_t>(1));
    CHECK_EQ(header.timestamp, UINT32_C(0x11223344));
    CHECK_EQ(header.ssrc, UINT32_C(0x12345678));
    CHECK_EQ(header.tag_offset, static_cast<std::size_t>(16));
    CHECK_EQ(header.rtp_header_length, kSrtpHeaderSize);
    CHECK_EQ(session.roc(), static_cast<std::uint32_t>(0));
    CHECK_EQ(session.last_sequence(), static_cast<std::uint16_t>(1));

    CHECK_EQ(session.verify(packet.data(), packet.size(), key.data(), key.size()).code,
             ErrorCode::SrtpReplay);

    std::vector<std::uint8_t> tampered_payload = packet;
    tampered_payload[12] ^= 0xFFU;
    CHECK_EQ(session.verify(tampered_payload.data(), tampered_payload.size(),
                            key.data(), key.size()).code,
             ErrorCode::AuthMismatch);

    std::vector<std::uint8_t> tampered_tag = packet;
    tampered_tag[tampered_tag.size() - 1U] ^= 0x01U;
    CHECK_EQ(session.verify(tampered_tag.data(), tampered_tag.size(),
                            key.data(), key.size()).code,
             ErrorCode::AuthMismatch);

    AuthKey wrong_key = key;
    wrong_key[0] ^= 0x01U;
    SrtpSession wrong_key_session;
    CHECK_EQ(wrong_key_session.verify(packet.data(), packet.size(), wrong_key.data(),
                                       wrong_key.size()).code,
             ErrorCode::AuthMismatch);
}

void test_srtp_extension_and_csrc_bounds() {
    const AuthKey key = test_auth_key();

    std::vector<std::uint8_t> valid_extension;
    append_bytes(valid_extension, {0x90U, 0xE0U});
    append_u16(valid_extension, 1);
    append_u32(valid_extension, 0x11223344U);
    append_u32(valid_extension, 0x12345678U);
    append_u16(valid_extension, 0xABCDU);
    append_u16(valid_extension, 1);
    append_bytes(valid_extension, {0x01U, 0x02U, 0x03U, 0x04U});
    append_bytes(valid_extension, {0xAAU, 0xBBU, 0xCCU, 0xDDU});

    std::vector<std::uint8_t> authenticated = valid_extension;
    append_u32(authenticated, 0);
    std::uint8_t tag[kHmacSha180TagSize];
    hmac_sha1_80(key.data(), key.size(), authenticated.data(), authenticated.size(), tag);
    valid_extension.insert(valid_extension.end(), tag, tag + kHmacSha180TagSize);

    SrtpSession session;
    SrtpHeaderInfo header;
    CHECK(session.verify(valid_extension.data(), valid_extension.size(), key.data(),
                         key.size(), &header).ok());
    CHECK(header.extension);
    CHECK_EQ(header.extension_length_words, static_cast<std::uint16_t>(1));
    CHECK_EQ(header.extension_total_length, static_cast<std::size_t>(8));
    CHECK_EQ(header.rtp_header_length, static_cast<std::size_t>(20));

    std::vector<std::uint8_t> bad_extension(26, 0);
    bad_extension[0] = 0x90U;
    bad_extension[1] = 0x80U;
    store_be16(bad_extension.data() + 2U, 1);
    store_be32(bad_extension.data() + 4U, 0x11223344U);
    store_be32(bad_extension.data() + 8U, 0x12345678U);
    store_be16(bad_extension.data() + 12U, 0x0000U);
    store_be16(bad_extension.data() + 14U, 16);
    SrtpHeaderInfo parsed;
    CHECK_EQ(parse_srtp_header(bad_extension.data(), bad_extension.size(), parsed).code,
             ErrorCode::SrtpLayoutOutOfBounds);

    std::vector<std::uint8_t> bad_csrc(kSrtpMinimumPacketSize, 0);
    bad_csrc[0] = 0x81U;
    bad_csrc[1] = 0x80U;
    CHECK_EQ(parse_srtp_header(bad_csrc.data(), bad_csrc.size(), parsed).code,
             ErrorCode::SrtpLayoutOutOfBounds);

    const std::vector<std::uint8_t> too_short(kSrtpHeaderSize + 4U, 0);
    CHECK_EQ(parse_srtp_header(too_short.data(), too_short.size(), parsed).code,
             ErrorCode::BadRtpHeader);
}

void test_srtp_index_estimation_replay_window_and_jump() {
    const AuthKey key = test_auth_key();

    std::uint64_t estimated = 0;
    CHECK(estimate_srtp_index(0, 65535, 0, estimated).ok());
    CHECK_EQ(estimated, UINT64_C(0x0000000000010000));
    CHECK(estimate_srtp_index(1, 0, 65535, estimated).ok());
    CHECK_EQ(estimated, UINT64_C(0x000000000000FFFF));
    CHECK(estimate_srtp_index(0, 100, 60000, estimated).ok());
    CHECK_EQ(estimated, (UINT64_C(0xFFFFFFFF) << 16) | UINT64_C(60000));
    CHECK(estimate_srtp_index(0, 0, 32768, estimated).ok());
    CHECK_EQ(estimated, UINT64_C(0x0000000000008000));
    CHECK(estimate_srtp_index(1, 65535, 32767, estimated).ok());
    CHECK_EQ(estimated, UINT64_C(0x0000000000017FFF));

    SrtpSession rollover;
    SrtpFixture high_sequence;
    high_sequence.sequence = 65535;
    const std::vector<std::uint8_t> before_rollover = make_srtp_packet(key, 0, high_sequence);
    CHECK(rollover.verify(before_rollover.data(), before_rollover.size(),
                          key.data(), key.size()).ok());

    SrtpFixture low_sequence;
    low_sequence.sequence = 0;
    const std::vector<std::uint8_t> after_rollover = make_srtp_packet(key, 1, low_sequence);
    CHECK(rollover.verify(after_rollover.data(), after_rollover.size(),
                          key.data(), key.size()).ok());
    CHECK_EQ(rollover.roc(), static_cast<std::uint32_t>(1));
    CHECK_EQ(rollover.last_sequence(), static_cast<std::uint16_t>(0));
    CHECK_EQ(rollover.verify(before_rollover.data(), before_rollover.size(),
                              key.data(), key.size()).code,
             ErrorCode::SrtpReplay);

    SrtpSession window_session;
    std::vector<std::uint8_t> first_packet;
    std::vector<std::uint8_t> last_packet;
    for (std::uint16_t sequence = 1; sequence <= 70; ++sequence) {
        SrtpFixture fixture;
        fixture.sequence = sequence;
        fixture.payload = {static_cast<std::uint8_t>(sequence), 0xBBU, 0xCCU, 0xDDU};
        std::vector<std::uint8_t> packet = make_srtp_packet(key, 0, fixture);
        const Status status =
            window_session.verify(packet.data(), packet.size(), key.data(), key.size());
        CHECK(status.ok());
        if (sequence == 1) first_packet = packet;
        if (sequence == 70) last_packet = packet;
    }

    CHECK_EQ(window_session.verify(last_packet.data(), last_packet.size(),
                                   key.data(), key.size()).code,
             ErrorCode::SrtpReplay);
    CHECK_EQ(window_session.verify(first_packet.data(), first_packet.size(),
                                   key.data(), key.size()).code,
             ErrorCode::SrtpIndexStale);
    CHECK_EQ(window_session.replay_guard().window_bits(), static_cast<std::size_t>(64));

    SrtpSession jump_session;
    SrtpFixture base_fixture;
    base_fixture.sequence = 100;
    const std::vector<std::uint8_t> base_packet = make_srtp_packet(key, 0, base_fixture);
    CHECK(jump_session.verify(base_packet.data(), base_packet.size(), key.data(),
                              key.size()).ok());

    SrtpFixture jump_fixture;
    jump_fixture.sequence = 60000;
    const std::vector<std::uint8_t> jump_packet = make_srtp_packet(key, 0, jump_fixture);
    CHECK_EQ(jump_session.verify(jump_packet.data(), jump_packet.size(), key.data(),
                                 key.size()).code,
             ErrorCode::RocDesync);
}

void test_srtcp_authentication_monotonicity_and_plaintext_rejection() {
    const AuthKey key = test_auth_key();
    const std::vector<std::uint8_t> fixed_packet = hex_decode(kFixedSrtcpHex);

    SrtcpSession session;
    SrtcpPacketInfo info;
    const Status status = session.verify(fixed_packet.data(), fixed_packet.size(),
                                        key.data(), key.size(), &info);
    CHECK(status.ok());
    CHECK(info.encrypted);
    CHECK_EQ(info.index, static_cast<std::uint32_t>(1));
    CHECK_EQ(info.control_word, UINT32_C(0x80000001));
    CHECK_EQ(info.tag_offset, static_cast<std::size_t>(20));
    CHECK_EQ(session.verify(fixed_packet.data(), fixed_packet.size(), key.data(),
                            key.size()).code,
             ErrorCode::SrtcpIndexReplay);

    const std::vector<std::uint8_t> index_two = make_srtcp_packet(key, 2);
    const std::vector<std::uint8_t> index_three = make_srtcp_packet(key, 3);
    SrtcpSession monotonic_session;
    CHECK(monotonic_session.verify(index_two.data(), index_two.size(), key.data(),
                                   key.size()).ok());
    CHECK(monotonic_session.verify(index_three.data(), index_three.size(), key.data(),
                                   key.size()).ok());
    CHECK_EQ(monotonic_session.verify(index_three.data(), index_three.size(),
                                      key.data(), key.size()).code,
             ErrorCode::SrtcpIndexReplay);
    CHECK_EQ(monotonic_session.verify(index_two.data(), index_two.size(), key.data(),
                                      key.size()).code,
             ErrorCode::SrtcpIndexStale);

    const std::vector<std::uint8_t> plaintext = make_srtcp_packet(key, 2, false);
    SrtcpSession plaintext_session;
    CHECK_EQ(plaintext_session.verify(plaintext.data(), plaintext.size(), key.data(),
                                      key.size()).code,
             ErrorCode::SrtcpPlaintext);

    const std::vector<std::uint8_t> tampered = make_srtcp_packet(key, 4);
    std::vector<std::uint8_t> bad_tag = tampered;
    bad_tag[bad_tag.size() - 1U] ^= 0x01U;
    SrtcpSession tamper_session;
    CHECK_EQ(tamper_session.verify(bad_tag.data(), bad_tag.size(), key.data(),
                                   key.size()).code,
             ErrorCode::AuthMismatch);

    SrtcpIndexGuard guard;
    CHECK(guard.accept(0).ok());
    CHECK_EQ(guard.accept(0).code, ErrorCode::SrtcpIndexReplay);
    CHECK(guard.accept(1).ok());
    CHECK_EQ(guard.accept(0).code, ErrorCode::SrtcpIndexStale);
}

}  // namespace

int main() {
    struct TestCase {
        const char* name;
        void (*function)();
    };

    const TestCase tests[] = {
        {"sha1_hmac_known_vectors", test_sha1_and_hmac_known_vectors},
        {"rtsp_compliant_framing_chunking_and_media_auth",
         test_rtsp_compliant_framing_and_chunking},
        {"rtsp_framing_errors", test_rtsp_framing_errors},
        {"rtsp_smuggling_and_path_traversal", test_rtsp_smuggling_and_traversal},
        {"srtp_fixed_authentication_and_header", test_srtp_fixed_authentication_and_header},
        {"srtp_extension_and_csrc_bounds", test_srtp_extension_and_csrc_bounds},
        {"srtp_index_replay_window_and_roc_jump",
         test_srtp_index_estimation_replay_window_and_jump},
        {"srtcp_auth_monotonic_and_plaintext",
         test_srtcp_authentication_monotonicity_and_plaintext_rejection},
    };

    for (const TestCase& test : tests) {
        const int failures_before = g_check_failures;
        std::printf("[RUN ] %s\n", test.name);
        test.function();
        if (g_check_failures == failures_before) {
            std::printf("[PASS] %s\n", test.name);
        } else {
            ++g_test_failures;
            std::printf("[FAIL] %s\n", test.name);
        }
    }

    std::printf("\n%s: %d check failure(s), %d test failure(s)\n",
                g_test_failures == 0 ? "ALL TESTS PASSED" : "TESTS FAILED",
                g_check_failures, g_test_failures);
    return g_check_failures == 0 && g_test_failures == 0 ? 0 : 1;
}
