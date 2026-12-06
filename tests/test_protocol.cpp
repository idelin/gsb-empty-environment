#include "test_framework.hpp"

#include <string>

#include "rail50159/byte_codec.hpp"
#include "rail50159/frame_codec.hpp"

using namespace rail50159;

namespace {

Bytes testKey() {
    return bytesFromString("0123456789abcdef0123456789abcdef");
}

SecurityHeader sampleHeader() {
    SecurityHeader header;
    header.type = FrameType::Data;
    header.sender_etcs_id = 0x11112222U;
    header.receiver_etcs_id = 0x33334444U;
    header.connection_instance = 0xA5A5C3C3U;
    header.sequence = 0x87654321U;
    header.local_timestamp_us = 1'234'567'890ULL;
    header.echo_timestamp_us = 987'654'321ULL;
    header.nonce = 0x0102030405060708ULL;
    header.flags = static_cast<std::uint16_t>(FrameFlags::Retransmitted);
    return header;
}

}  // namespace

R50159_TEST(frame_codec_round_trip_preserves_all_header_fields) {
    FrameCodec codec(testKey());
    const SecurityHeader original = sampleHeader();
    const Bytes payload = bytesFromString("interlocking safety payload");
    const Bytes wire = codec.seal(original, payload);

    R50159_CHECK_EQ(wire.size(), kWireHeaderSize + payload.size());
    R50159_CHECK_EQ(readU32Le(wire.data()), kFrameMagic);
    R50159_CHECK_EQ(wire[4], kFrameVersion);
    R50159_CHECK_EQ(readU16Le(wire.data() + 6U), kWireHeaderSize);

    DecodedFrame decoded;
    R50159_CHECK_EQ(codec.open(wire, decoded), ErrorCode::Ok);
    R50159_CHECK_EQ(decoded.payload, payload);
    R50159_CHECK_EQ(decoded.header.type, original.type);
    R50159_CHECK_EQ(decoded.header.flags, original.flags);
    R50159_CHECK_EQ(decoded.header.auth_suite, AuthSuite::HmacSha256);
    R50159_CHECK_EQ(decoded.header.sender_etcs_id, original.sender_etcs_id);
    R50159_CHECK_EQ(decoded.header.receiver_etcs_id, original.receiver_etcs_id);
    R50159_CHECK_EQ(decoded.header.connection_instance, original.connection_instance);
    R50159_CHECK_EQ(decoded.header.sequence, original.sequence);
    R50159_CHECK_EQ(decoded.header.local_timestamp_us, original.local_timestamp_us);
    R50159_CHECK_EQ(decoded.header.echo_timestamp_us, original.echo_timestamp_us);
    R50159_CHECK_EQ(decoded.header.nonce, original.nonce);
    R50159_CHECK(decoded.header.crc32 != 0U);
}

R50159_TEST(frame_codec_rejects_short_bad_magic_and_bad_key) {
    FrameCodec codec(testKey());
    const Bytes payload = bytesFromString("x");
    const Bytes wire = codec.seal(sampleHeader(), payload);

    Bytes short_frame(wire.begin(), wire.begin() + 20);
    DecodedFrame decoded;
    R50159_CHECK_EQ(codec.open(short_frame, decoded), ErrorCode::FrameTooShort);

    Bytes bad_magic = wire;
    writeU32Le(bad_magic.data(), 0xDEADBEEFU);
    R50159_CHECK_EQ(codec.open(bad_magic, decoded), ErrorCode::MagicMismatch);

    Bytes bad_tag = wire;
    bad_tag[kMacFieldOffset] ^= 0x80U;
    R50159_CHECK_EQ(codec.open(bad_tag, decoded), ErrorCode::MacMismatch);

    FrameCodec wrong_key(Bytes(32U, 0x7AU));
    R50159_CHECK_EQ(wrong_key.open(wire, decoded), ErrorCode::MacMismatch);
}

R50159_TEST(crc_only_frame_is_explicit_downgrade) {
    const SecurityHeader header = sampleHeader();
    const Bytes payload = bytesFromString("crc-only forged frame");
    const Bytes crc_only = FrameCodec::encodeCrcOnly(header, payload);

    SecurityHeader parsed_header;
    std::array<std::uint8_t, kMacSize> parsed_mac{};
    Bytes parsed_payload;
    R50159_CHECK_EQ(FrameCodec::parseWire(crc_only, parsed_header, parsed_mac, parsed_payload),
                    ErrorCode::Ok);
    R50159_CHECK_EQ(parsed_header.auth_suite, AuthSuite::Crc32);
    R50159_CHECK_EQ(parsed_payload, payload);

    FrameCodec codec(testKey());
    DecodedFrame decoded;
    R50159_CHECK_EQ(codec.open(crc_only, decoded), ErrorCode::DowngradeRejected);
}

R50159_TEST(handshake_and_ack_payload_codecs_round_trip) {
    const Bytes hello = encodeHelloPayload(0x123456789ABCDEF0ULL);
    std::uint64_t client_nonce = 0;
    R50159_CHECK_EQ(decodeHelloPayload(hello, client_nonce), ErrorCode::Ok);
    R50159_CHECK_EQ(client_nonce, 0x123456789ABCDEF0ULL);

    const Bytes ack = encodeHelloAckPayload(111ULL, 222ULL);
    std::uint64_t server_nonce = 0;
    std::uint64_t client_echo = 0;
    R50159_CHECK_EQ(decodeHelloAckPayload(ack, server_nonce, client_echo), ErrorCode::Ok);
    R50159_CHECK_EQ(server_nonce, 111ULL);
    R50159_CHECK_EQ(client_echo, 222ULL);

    const Bytes confirm = encodeConfirmPayload(0xFFFFFFFFFFFFFFFFULL);
    std::uint64_t confirm_value = 0;
    R50159_CHECK_EQ(decodeConfirmPayload(confirm, confirm_value), ErrorCode::Ok);
    R50159_CHECK_EQ(confirm_value, 0xFFFFFFFFFFFFFFFFULL);

    const Bytes ack_payload = encodeAckPayload(0xCAFEBABEU);
    std::uint32_t acknowledged_sequence = 0;
    R50159_CHECK_EQ(decodeAckPayload(ack_payload, acknowledged_sequence), ErrorCode::Ok);
    R50159_CHECK_EQ(acknowledged_sequence, 0xCAFEBABEU);
}
