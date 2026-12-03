#include <cstdint>
#include <vector>

#include "opal_test.hpp"
#include "tcg_opal/tcg_opal.hpp"

using namespace tcg::opal;

OPAL_TEST(framing_header_sizes_and_layout) {
    OPAL_CHECK_EQ(kComPacketHeaderSize, 20u);
    OPAL_CHECK_EQ(kPacketHeaderSize, 24u);
    OPAL_CHECK_EQ(kSubPacketHeaderSize, 8u);

    std::vector<Token> tokens = {Token::tinyUint(0x01)};
    const std::vector<Byte> tokenBytes = encodeTokenStream(tokens);
    PacketFields packet;
    packet.tperSessionNumber = 0x11223344u;
    packet.hostSessionNumber = 0x55667788u;
    packet.sequenceNumber = 0x00000007u;
    packet.ackType = 0;
    packet.acknowledgement = 0;

    const std::vector<Byte> frame =
        buildLayeredComPacket(kOpalDiscoveryComId, packet, ByteView(tokenBytes));

    // token(1) + SubPacket header(8) = 9 -> Packet payload padded to 12;
    // Packet = 24 + 12 = 36; ComPacket = 20 + 36 = 56.
    OPAL_CHECK_EQ(frame.size(), 56u);

    // ComPacket header: leading reserved zero, ComID at offset 4 = 0x0001.
    OPAL_CHECK_EQ(frame[0], 0x00);
    OPAL_CHECK_EQ(frame[1], 0x00);
    OPAL_CHECK_EQ(frame[2], 0x00);
    OPAL_CHECK_EQ(frame[3], 0x00);
    OPAL_CHECK_EQ(frame[4], 0x00);
    OPAL_CHECK_EQ(frame[5], 0x01);
    OPAL_CHECK_EQ(frame[6], 0x00);
    OPAL_CHECK_EQ(frame[7], 0x00);
    // ComPacket Length at offset 16 = 36 (0x00000024).
    OPAL_CHECK_EQ(frame[16], 0x00);
    OPAL_CHECK_EQ(frame[17], 0x00);
    OPAL_CHECK_EQ(frame[18], 0x00);
    OPAL_CHECK_EQ(frame[19], 0x24);

    // Packet header starts at 20: session numbers.
    OPAL_CHECK_EQ(beLoad32(frame.data() + 20), 0x11223344u);
    OPAL_CHECK_EQ(beLoad32(frame.data() + 24), 0x55667788u);
    OPAL_CHECK_EQ(beLoad32(frame.data() + 28), 0x00000007u);
    // Packet Length at offset 20+20 = 40 -> 12.
    OPAL_CHECK_EQ(beLoad32(frame.data() + 40), 12u);

    // SubPacket starts at 44: kind 0, reserved zero, Length at 48 = 1.
    OPAL_CHECK_EQ(frame[44], 0x00);
    OPAL_CHECK_EQ(beLoad32(frame.data() + 48), 1u);
    // Token byte at 52 = 0x01; zero padding at 53..55.
    OPAL_CHECK_EQ(frame[52], 0x01);
    OPAL_CHECK_EQ(frame[53], 0x00);
    OPAL_CHECK_EQ(frame[54], 0x00);
    OPAL_CHECK_EQ(frame[55], 0x00);

    auto parsed = parseComPacket(ByteView(frame), true);
    OPAL_CHECK(parsed.ok());
    if (parsed.ok()) {
        OPAL_CHECK_EQ(parsed->com.comId, kOpalDiscoveryComId);
        OPAL_CHECK_EQ(parsed->com.length, 36u);
        OPAL_CHECK_EQ(parsed->packet.tperSessionNumber, 0x11223344u);
        OPAL_CHECK_EQ(parsed->packet.hostSessionNumber, 0x55667788u);
        OPAL_CHECK_EQ(parsed->packet.sequenceNumber, 7u);
        OPAL_CHECK_EQ(parsed->packet.length, 12u);
        OPAL_CHECK_EQ(parsed->sub.length, 1u);
        OPAL_CHECK_EQ(parsed->tokens.size(), 1u);
        auto stream = parseTokenStream(parsed->tokens);
        OPAL_CHECK(stream.ok());
        OPAL_CHECK_EQ((*stream)[0].asUint().value(), 1u);
    }
}

OPAL_TEST(framing_round_trip_with_many_tokens) {
    std::vector<Token> tokens = {
        Token::tinyUint(10),
        Token::integer(std::uint64_t{999}),
        Token::text("ComPacket/Packet/SubPacket"),
        Token::uid(uid::kAdminSp),
    };
    const std::vector<Byte> tokenBytes = encodeTokenStream(tokens);
    PacketFields packet;
    packet.tperSessionNumber = 42;
    packet.hostSessionNumber = 7;
    packet.sequenceNumber = 3;
    const std::vector<Byte> frame =
        buildLayeredComPacket(kOpalDiscoveryComId, packet, ByteView(tokenBytes));

    auto parsed = parseComPacket(ByteView(frame));
    OPAL_CHECK(parsed.ok());
    auto stream = parseTokenStream(parsed->tokens);
    OPAL_CHECK(stream.ok());
    OPAL_CHECK_EQ(stream->size(), tokens.size());
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        OPAL_CHECK((*stream)[i].wire() == tokens[i].wire());
    }
}

OPAL_TEST(framing_rejects_truncated_and_tampered) {
    std::vector<Token> tokens = {Token::text("integrity")};
    const std::vector<Byte> tokenBytes = encodeTokenStream(tokens);
    const std::vector<Byte> frame =
        buildLayeredComPacket(kOpalDiscoveryComId, PacketFields{}, ByteView(tokenBytes));

    // Completely empty / short buffers.
    OPAL_CHECK_EQ(parseComPacket(ByteView{}).code(), OpalError::BufferTruncated);
    OPAL_CHECK_EQ(parseComPacket(ByteView(frame.data(), 10)).code(),
                  OpalError::BufferTruncated);

    // Truncated tail.
    OPAL_CHECK_EQ(parseComPacket(ByteView(frame.data(), frame.size() - 4)).code(),
                  OpalError::ComPacketLengthMismatch);

    // Declared ComPacket length larger than the buffer.
    std::vector<Byte> inflated = frame;
    beStore32(inflated.data() + 16, 0xFFFFFFFCu); // multiple of 4, exceeds buffer
    OPAL_CHECK_EQ(parseComPacket(ByteView(inflated)).code(),
                  OpalError::ComPacketLengthMismatch);

    // Non-zero leading Reserved field.
    std::vector<Byte> reservedTamper = frame;
    reservedTamper[3] = 0x01;
    OPAL_CHECK_EQ(parseComPacket(ByteView(reservedTamper), true).code(),
                  OpalError::InvalidComPacket);
    OPAL_CHECK(parseComPacket(ByteView(reservedTamper), false).ok());

    // Non-zero padding bytes are rejected in strict mode (hidden smuggling).
    std::vector<Byte> paddingTamper = frame;
    // Locate a padding byte: frame layout for name token "integrity" (9 bytes):
    // token stream = 1 (tiny cmd? no -- here tokens are raw stream; the only
    // token is text => short bytes 0xA9 + 9 data = 10 bytes). SubPacket wire
    // = 18 -> Packet payload aligned to 20 (2 pad bytes). Padding lives at
    // ComOffset 20 + PacketHdr 24 + SubHdr 8 + 18 = 70 and 71.
    bool foundPadding = false;
    for (std::size_t i = 60; i < paddingTamper.size(); ++i) {
        if (paddingTamper[i] == 0) {
            paddingTamper[i] = 0x5A;
            foundPadding = true;
            break;
        }
    }
    OPAL_CHECK(foundPadding);
    OPAL_CHECK_EQ(parseComPacket(ByteView(paddingTamper), true).code(),
                  OpalError::NonZeroPadding);
    OPAL_CHECK(parseComPacket(ByteView(paddingTamper), false).ok());

    // Misaligned ComPacket Length.
    std::vector<Byte> misaligned(kComPacketHeaderSize + 8, 0);
    beStore32(misaligned.data() + 16, 5);
    OPAL_CHECK_EQ(parseComPacket(ByteView(misaligned), true).code(),
                  OpalError::FrameAlignment);
}
