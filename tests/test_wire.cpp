#include "mini_test.hpp"
#include "frame_builder.hpp"

#include "rdma_guard/byte_order.hpp"
#include "rdma_guard/wire.hpp"

#include <cstring>

using namespace rdma_guard;
using namespace rdma_guard::wire;
using namespace mgtest;

TEST_CASE("big-endian helpers round trip all field widths") {
    uint8_t buffer[8] = {};
    storeBe16(buffer, 0x1234);
    CHECK_EQ(loadBe16(buffer), 0x1234u);

    storeBe24(buffer, 0xABCDEF);
    CHECK_EQ(loadBe24(buffer), 0xABCDEFu);

    storeBe32(buffer, 0xCAFEBABE);
    CHECK_EQ(loadBe32(buffer), 0xCAFEBABEu);

    storeBe64(buffer, 0x0102030405060708ull);
    CHECK_EQ(loadBe64(buffer), 0x0102030405060708ull);
}

TEST_CASE("parse a RoCEv2 RDMA Write Only frame field by field") {
    FrameBuilder builder;
    builder.setOpcode(0x0A)
        .setQp(0x123456)
        .setPsn(0xABCDEF)
        .setPkey(0x8001)
        .setSolicited(true)
        .setAckRequest(true)
        .setReth(0x100000001234ull, 0x778899AAu, 64)
        .addPayloadBytes(64, 0x5A);
    std::vector<uint8_t> frame = builder.buildRoceV2();

    PacketView packet;
    ParseError error = parsePacket(frame.data(), frame.size(),
                                   FrameFormat::RoceV2Udp, packet);
    CHECK_EQ(static_cast<int>(error), static_cast<int>(ParseError::None));
    CHECK_EQ(packet.bth_offset, size_t{8});
    CHECK_EQ(packet.udp.source_port, 40000u);
    CHECK_EQ(packet.udp.destination_port, 4791u);
    CHECK_EQ(packet.udp.length, static_cast<uint16_t>(frame.size()));

    CHECK_EQ(packet.bth.opcode, 0x0Au);
    CHECK_TRUE(packet.bth.solicited_event);
    CHECK_TRUE(packet.bth.ack_request);
    CHECK_EQ(packet.bth.pad_count, 0u);
    CHECK_EQ(packet.bth.pkey, 0x8001u);
    CHECK_EQ(packet.bth.destination_qp, 0x123456u);
    CHECK_EQ(packet.bth.psn, 0xABCDEFu);

    CHECK_TRUE(packet.has_reth);
    CHECK_EQ(packet.reth_offset, size_t{20});
    CHECK_EQ(packet.reth.virtual_address, 0x100000001234ull);
    CHECK_EQ(packet.reth.rkey, 0x778899AAu);
    CHECK_EQ(packet.reth.length, 64u);
    CHECK_EQ(packet.payload_offset, size_t{36});
    CHECK_EQ(packet.length - packet.payload_offset, size_t{64});
    CHECK_EQ(frame[packet.payload_offset], 0x5A);
}

TEST_CASE("parse raw BTH frame without UDP envelope") {
    FrameBuilder builder;
    builder.setOpcode(0x0C).setQp(0x000007).setPsn(0x00002A)
        .setReth(0x2000, 0x11112222u, 128);
    std::vector<uint8_t> frame = builder.buildBth();

    PacketView packet;
    ParseError error = parsePacket(frame.data(), frame.size(),
                                   FrameFormat::Bth, packet);
    CHECK_EQ(static_cast<int>(error), static_cast<int>(ParseError::None));
    CHECK_EQ(packet.bth_offset, size_t{0});
    CHECK_EQ(packet.bth.opcode, 0x0Cu);
    CHECK_EQ(packet.bth.destination_qp, 7u);
    CHECK_EQ(packet.bth.psn, 42u);
    CHECK_TRUE(packet.has_reth);
    CHECK_EQ(packet.reth.virtual_address, 0x2000ull);
}

TEST_CASE("truncated frames are rejected with the right error") {
    std::vector<uint8_t> frame(4, 0);
    PacketView packet;
    CHECK_EQ(static_cast<int>(parsePacket(frame.data(), frame.size(),
                                           FrameFormat::RoceV2Udp, packet)),
             static_cast<int>(ParseError::FrameTooShort));

    // UDP length field is consistent with a buffer containing only UDP + 6 BTH bytes.
    FrameBuilder partial_bth;
    partial_bth.setOpcode(0x0A).setReth(0x1000, 1u, 16)
        .setUdpLengthOverride(static_cast<uint16_t>(8 + 6));
    std::vector<uint8_t> partial = partial_bth.buildRoceV2();
    CHECK_EQ(static_cast<int>(parsePacket(partial.data(), 8 + 6,
                                           FrameFormat::RoceV2Udp, packet)),
             static_cast<int>(ParseError::BthTruncated));

    // Full BTH but only half of RETH, with a matching UDP length.
    FrameBuilder partial_reth;
    partial_reth.setOpcode(0x0A).setReth(0x1000, 1u, 16)
        .setUdpLengthOverride(static_cast<uint16_t>(8 + 12 + 8));
    std::vector<uint8_t> reth_cut = partial_reth.buildRoceV2();
    CHECK_EQ(static_cast<int>(parsePacket(reth_cut.data(), 8 + 12 + 8,
                                           FrameFormat::RoceV2Udp, packet)),
             static_cast<int>(ParseError::RethTruncated));

    // UDP length claims more bytes than the buffer.
    FrameBuilder bad;
    bad.setUdpLengthOverride(9999);
    std::vector<uint8_t> bad_frame = bad.buildRoceV2();
    CHECK_EQ(static_cast<int>(parsePacket(bad_frame.data(), bad_frame.size(),
                                           FrameFormat::RoceV2Udp, packet)),
             static_cast<int>(ParseError::UdpTruncated));

    // UDP length below the header size.
    std::vector<uint8_t> tiny_udp(8, 0);
    storeBe16(tiny_udp.data() + 4, 4);
    CHECK_EQ(static_cast<int>(parsePacket(tiny_udp.data(), tiny_udp.size(),
                                           FrameFormat::RoceV2Udp, packet)),
             static_cast<int>(ParseError::UdpLengthInvalid));

    CHECK_EQ(parsePacket(nullptr, 0, FrameFormat::Bth, packet),
             ParseError::FrameTooShort);
}

TEST_CASE("opcode table marks exactly the RETH memory-request opcodes") {
    const uint8_t reth_ops[] = {0x06, 0x0A, 0x0B, 0x0C, 0x13, 0x14,
                                 0x26, 0x2A, 0x2B};
    for (uint8_t op : reth_ops) {
        CHECK_TRUE(opcodeCarriesReth(op));
        CHECK_TRUE(isMemoryAccessOpcode(op));
        CHECK_NE(requiredAccessForOpcode(op), kAccessNone);
    }

    const uint8_t no_reth_ops[] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05,
                                    0x07, 0x08, 0x09, 0x0D, 0x0E, 0x0F,
                                    0x10, 0x11, 0x12, 0x44, 0x80};
    for (uint8_t op : no_reth_ops) {
        CHECK_TRUE(!opcodeCarriesReth(op));
        CHECK_EQ(requiredAccessForOpcode(op), kAccessNone);
    }

    CHECK_EQ(requiredAccessForOpcode(0x06), kAccessRemoteWrite);
    CHECK_EQ(requiredAccessForOpcode(0x0A), kAccessRemoteWrite);
    CHECK_EQ(requiredAccessForOpcode(0x0B), kAccessRemoteWrite);
    CHECK_EQ(requiredAccessForOpcode(0x0C), kAccessRemoteRead);
    CHECK_EQ(requiredAccessForOpcode(0x13), kAccessRemoteAtomic);
    CHECK_EQ(requiredAccessForOpcode(0x14), kAccessRemoteAtomic);

    OpcodeInfo unknown = describeOpcode(0x7F);
    CHECK_TRUE(!unknown.known);
    OpcodeInfo known_cnp = describeOpcode(0x80);
    CHECK_TRUE(known_cnp.known);
    CHECK_EQ(known_cnp.message_class, MessageClass::Other);
}
