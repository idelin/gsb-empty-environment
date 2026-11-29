#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ibrc/packet.hpp"
#include "test_framework.hpp"

namespace {

std::vector<std::uint8_t> bytes_from(const char* text) {
    std::vector<std::uint8_t> data;
    while (*text != '\0') {
        data.push_back(static_cast<std::uint8_t>(*text));
        ++text;
    }
    return data;
}

bool payload_equal(const std::vector<std::uint8_t>& lhs,
                   const std::vector<std::uint8_t>& rhs) {
    return lhs == rhs;
}

}  // namespace

using ibrc::MessageFamily;
using ibrc::Packet;
using ibrc::PacketKind;
using ibrc::ReassemblyStatus;

TEST_CASE(packet_roundtrip_send_only_with_padding) {
    Packet packet;
    packet.bth.opcode = ibrc::kOpSendOnly;
    packet.bth.psn = 0xABCDEFu;
    packet.bth.dest_qp = 0x010203u;
    packet.bth.pkey = 0xFFFFu;
    packet.bth.ack_req = true;
    packet.payload = bytes_from("hello");
    packet.bth.pad_count = ibrc::padding_for(packet.payload.size());

    const std::vector<std::uint8_t> wire = ibrc::serialize_packet(packet);
    CHECK_EQ(wire.size(), static_cast<std::size_t>(20));
    CHECK_EQ(wire[0], ibrc::kOpSendOnly);
    CHECK_EQ(wire[9], 0xABu);
    CHECK_EQ(wire[10], 0xCDu);
    CHECK_EQ(wire[11], 0xEFu);

    std::string error;
    const std::optional<Packet> decoded =
        ibrc::parse_packet(wire.data(), wire.size(), &error);
    CHECK(decoded.has_value());
    CHECK(error.empty());
    CHECK_EQ(decoded->bth.opcode, packet.bth.opcode);
    CHECK_EQ(decoded->bth.psn, packet.bth.psn);
    CHECK_EQ(decoded->bth.dest_qp, packet.bth.dest_qp);
    CHECK_EQ(decoded->bth.pad_count, 3u);
    CHECK(payload_equal(decoded->payload, packet.payload));
}

TEST_CASE(packet_roundtrip_write_reth_and_immediate) {
    Packet write;
    write.bth.opcode = ibrc::kOpWriteOnly;
    write.bth.psn = 9;
    write.bth.dest_qp = 2;
    write.has_reth = true;
    write.reth.virtual_address = 0x1000;
    write.reth.rkey = 0x55;
    write.reth.length = 3;
    write.payload = {1, 2, 3};
    write.bth.pad_count = 1;

    const std::vector<std::uint8_t> wire = ibrc::serialize_packet(write);
    const std::optional<Packet> decoded =
        ibrc::parse_packet(wire.data(), wire.size());
    CHECK(decoded.has_value());
    CHECK(decoded->has_reth);
    CHECK_EQ(decoded->reth.virtual_address, 0x1000u);
    CHECK_EQ(decoded->reth.rkey, 0x55u);
    CHECK_EQ(decoded->reth.length, 3u);
    CHECK(payload_equal(decoded->payload, write.payload));

    Packet immediate;
    immediate.bth.opcode = ibrc::kOpSendOnlyImm;
    immediate.bth.psn = 10;
    immediate.has_imm = true;
    immediate.immediate = 0xDEADBEEFu;
    immediate.payload = {9, 8, 7, 6, 5, 4};
    immediate.bth.pad_count =
        ibrc::padding_for(immediate.payload.size());
    const std::vector<std::uint8_t> imm_wire =
        ibrc::serialize_packet(immediate);
    const std::optional<Packet> imm_decoded =
        ibrc::parse_packet(imm_wire.data(), imm_wire.size());
    CHECK(imm_decoded.has_value());
    CHECK(imm_decoded->has_imm);
    CHECK_EQ(imm_decoded->immediate, 0xDEADBEEFu);
    CHECK(payload_equal(imm_decoded->payload, immediate.payload));
}

TEST_CASE(packet_roundtrip_ack_nak_and_read_request) {
    const Packet ack = ibrc::make_ack_packet(0xFFFFFEu, 7, 0xFFFFu, 3);
    const std::vector<std::uint8_t> ack_wire = ibrc::serialize_packet(ack);
    CHECK_EQ(ack_wire.size(), static_cast<std::size_t>(16));
    const std::optional<Packet> ack_decoded =
        ibrc::parse_packet(ack_wire.data(), ack_wire.size());
    CHECK(ack_decoded.has_value());
    CHECK(ack_decoded->has_aeth);
    CHECK(ack_decoded->aeth.is_ack());
    CHECK_EQ(ack_decoded->bth.psn, 0xFFFFFEu);
    CHECK_EQ(ack_decoded->aeth.msn, 7u);

    const Packet nak = ibrc::make_nak_packet(
        ibrc::NakCode::PsnSequenceError, 0xFFFFFFu, 8, 0xFFFFu, 3);
    const std::vector<std::uint8_t> nak_wire = ibrc::serialize_packet(nak);
    const std::optional<Packet> nak_decoded =
        ibrc::parse_packet(nak_wire.data(), nak_wire.size());
    CHECK(nak_decoded.has_value());
    CHECK(nak_decoded->aeth.is_nak());
    CHECK_TRUE(nak_decoded->aeth.nak_code() ==
               ibrc::NakCode::PsnSequenceError);

    const ibrc::SegmentedMessage read =
        ibrc::segment_read_request(0x4000, 0x99, 64, 0xFFFFFFu, 0xFFFFu, 5);
    CHECK_EQ(read.packets.size(), static_cast<std::size_t>(1));
    CHECK_TRUE(ibrc::opcode_family(read.packets[0].bth.opcode) ==
               MessageFamily::ReadRequest);
    const std::vector<std::uint8_t> read_wire =
        ibrc::serialize_packet(read.packets[0]);
    const std::optional<Packet> read_decoded =
        ibrc::parse_packet(read_wire.data(), read_wire.size());
    CHECK(read_decoded.has_value());
    CHECK_EQ(read_decoded->reth.length, 64u);
    CHECK_EQ(read_decoded->bth.psn, 0xFFFFFFu);
}

TEST_CASE(packet_rejects_malformed_wire) {
    const std::uint8_t short_bytes[4] = {0, 0, 0, 0};
    CHECK(!ibrc::parse_packet(short_bytes, sizeof(short_bytes)).has_value());

    std::vector<std::uint8_t> unknown(12, 0);
    unknown[0] = 0x7F;
    CHECK(!ibrc::parse_packet(unknown.data(), unknown.size()).has_value());

    const ibrc::SegmentedMessage read =
        ibrc::segment_read_request(0, 0, 4, 0, 0xFFFFu, 1);
    std::vector<std::uint8_t> wire =
        ibrc::serialize_packet(read.packets[0]);
    wire.push_back(0);
    CHECK(!ibrc::parse_packet(wire.data(), wire.size()).has_value());
}

TEST_CASE(segmentation_send_first_middle_last) {
    const std::vector<std::uint8_t> data = bytes_from("0123456789");
    const ibrc::SegmentedMessage segmented = ibrc::segment_send_or_write(
        ibrc::MessageOp::Send, data, 0xFFFFFFu, 4, 0xFFFFu, 7);
    CHECK_EQ(segmented.packets.size(), static_cast<std::size_t>(3));
    CHECK_TRUE(ibrc::opcode_kind(segmented.packets[0].bth.opcode) ==
               PacketKind::First);
    CHECK_TRUE(ibrc::opcode_kind(segmented.packets[1].bth.opcode) ==
               PacketKind::Middle);
    CHECK_TRUE(ibrc::opcode_kind(segmented.packets[2].bth.opcode) ==
               PacketKind::Last);
    CHECK_EQ(segmented.packets[0].payload.size(), static_cast<std::size_t>(4));
    CHECK_EQ(segmented.packets[2].payload.size(), static_cast<std::size_t>(2));
    CHECK_EQ(segmented.packets[0].bth.psn, 0xFFFFFFu);
    CHECK_EQ(segmented.packets[1].bth.psn, 0u);
    CHECK_EQ(segmented.packets[2].bth.psn, 1u);
    CHECK(!segmented.packets[0].bth.ack_req);
    CHECK(segmented.packets[2].bth.ack_req);
    CHECK(!segmented.packets[0].has_reth);
}

TEST_CASE(segmentation_write_reth_only_on_first_packet) {
    const std::vector<std::uint8_t> data = bytes_from("abcde");
    const ibrc::SegmentedMessage segmented = ibrc::segment_send_or_write(
        ibrc::MessageOp::Write, data, 10, 4, 0xFFFFu, 7, 0x2000, 0x44);
    CHECK_EQ(segmented.packets.size(), static_cast<std::size_t>(2));
    CHECK(segmented.packets[0].has_reth);
    CHECK_EQ(segmented.packets[0].reth.virtual_address, 0x2000u);
    CHECK_EQ(segmented.packets[0].reth.length, 5u);
    CHECK(!segmented.packets[1].has_reth);
}

TEST_CASE(segmentation_only_and_read_response) {
    const std::vector<std::uint8_t> data = bytes_from("wxyz");
    const ibrc::SegmentedMessage only = ibrc::segment_send_or_write(
        ibrc::MessageOp::Send, data, 3, 4, 0xFFFFu, 7);
    CHECK_EQ(only.packets.size(), static_cast<std::size_t>(1));
    CHECK_TRUE(ibrc::opcode_kind(only.packets[0].bth.opcode) ==
               PacketKind::Only);

    const std::vector<std::uint8_t> read_data = bytes_from("0123456789");
    const ibrc::SegmentedMessage response =
        ibrc::segment_read_response(read_data, 0xFFFFFEu, 4, 0xFFFFu, 7);
    CHECK_EQ(response.packets.size(), static_cast<std::size_t>(3));
    CHECK_TRUE(ibrc::opcode_family(response.packets[0].bth.opcode) ==
               MessageFamily::ReadResponse);
    CHECK_EQ(response.packets[0].bth.psn, 0xFFFFFEu);
    CHECK_EQ(response.packets[1].bth.psn, 0xFFFFFFu);
    CHECK_EQ(response.packets[2].bth.psn, 0u);
}

TEST_CASE(reassembler_accepts_complete_send_across_wrap) {
    const std::vector<std::uint8_t> data = bytes_from("0123456789");
    const ibrc::SegmentedMessage segmented = ibrc::segment_send_or_write(
        ibrc::MessageOp::Send, data, 0xFFFFFFu, 4, 0xFFFFu, 7);

    ibrc::MessageReassembler reassembler(1024);
    CHECK_TRUE(reassembler.accept(segmented.packets[0]) ==
               ReassemblyStatus::FirstAccepted);
    CHECK_TRUE(reassembler.accept(segmented.packets[1]) ==
               ReassemblyStatus::MiddleAccepted);
    CHECK_TRUE(reassembler.accept(segmented.packets[2]) ==
               ReassemblyStatus::Completed);
    CHECK(payload_equal(reassembler.data(), data));
    CHECK_TRUE(!reassembler.active());
}

TEST_CASE(reassembler_rejects_bad_sequences) {
    const std::vector<std::uint8_t> data = bytes_from("abcdefgh");
    const ibrc::SegmentedMessage segmented = ibrc::segment_send_or_write(
        ibrc::MessageOp::Send, data, 0, 4, 0xFFFFu, 7);
    ibrc::MessageReassembler reassembler(1024);
    CHECK_TRUE(reassembler.accept(segmented.packets[1]) ==
               ReassemblyStatus::UnexpectedPacket);
    CHECK_TRUE(reassembler.accept(segmented.packets[0]) ==
               ReassemblyStatus::FirstAccepted);
    CHECK_TRUE(reassembler.accept(segmented.packets[0]) ==
               ReassemblyStatus::UnexpectedPacket);
}

TEST_CASE(reassembler_detects_write_length_mismatch_and_overflow) {
    const std::vector<std::uint8_t> data = bytes_from("abcde");
    ibrc::SegmentedMessage segmented = ibrc::segment_send_or_write(
        ibrc::MessageOp::Write, data, 0, 4, 0xFFFFu, 7, 0, 0);
    segmented.packets[0].reth.length = 9;
    ibrc::MessageReassembler reassembler(1024);
    CHECK_TRUE(reassembler.accept(segmented.packets[0]) ==
               ReassemblyStatus::FirstAccepted);
    CHECK_TRUE(reassembler.accept(segmented.packets[1]) ==
               ReassemblyStatus::LengthMismatch);

    ibrc::SegmentedMessage big = ibrc::segment_send_or_write(
        ibrc::MessageOp::Send, bytes_from("01234567"), 0, 4, 0xFFFFu, 7);
    ibrc::MessageReassembler small(4);
    CHECK_TRUE(small.accept(big.packets[0]) ==
               ReassemblyStatus::FirstAccepted);
    CHECK_TRUE(small.accept(big.packets[1]) == ReassemblyStatus::TooLarge);
    ibrc::MessageReassembler tiny(3);
    CHECK_TRUE(tiny.accept(big.packets[0]) == ReassemblyStatus::TooLarge);
}

TEST_CASE(serialized_segmented_message_reassembles_from_wire) {
    const std::vector<std::uint8_t> data = bytes_from("wire-roundtrip!");
    const ibrc::SegmentedMessage segmented = ibrc::segment_send_or_write(
        ibrc::MessageOp::Send, data, 0xFFFFFEu, 4, 0xFFFFu, 9);
    ibrc::MessageReassembler reassembler(1024);
    for (std::size_t index = 0; index < segmented.packets.size(); ++index) {
        const std::vector<std::uint8_t> wire =
            ibrc::serialize_packet(segmented.packets[index]);
        std::string error;
        const std::optional<Packet> decoded =
            ibrc::parse_packet(wire.data(), wire.size(), &error);
        CHECK(decoded.has_value());
        CHECK(error.empty());
        const ReassemblyStatus status = reassembler.accept(*decoded);
        if (index + 1u == segmented.packets.size()) {
            CHECK_TRUE(status == ReassemblyStatus::Completed);
        }
    }
    CHECK(payload_equal(reassembler.data(), data));
}

TEST_CASE(atomic_request_roundtrip_wire) {
    const Packet request = ibrc::make_atomic_request(
        ibrc::AtomicOp::CompareSwap, 0x1122334455667788ull,
        0x8877665544332211ull, 0x2000, 0x55, 0xFFFFFEu, 0xFFFFu, 9);
    const std::vector<std::uint8_t> wire = ibrc::serialize_packet(request);
    CHECK_EQ(wire.size(), static_cast<std::size_t>(44));
    const std::optional<Packet> decoded =
        ibrc::parse_packet(wire.data(), wire.size());
    CHECK(decoded.has_value());
    CHECK(decoded->has_reth);
    CHECK(decoded->has_atomic);
    CHECK_EQ(decoded->reth.virtual_address, 0x2000u);
    CHECK_EQ(decoded->reth.rkey, 0x55u);
    CHECK_EQ(decoded->reth.length, 8u);
    CHECK_EQ(decoded->atomic_operand_a, 0x1122334455667788ull);
    CHECK_EQ(decoded->atomic_operand_b, 0x8877665544332211ull);
    CHECK_EQ(decoded->bth.psn, 0xFFFFFEu);
}
