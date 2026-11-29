#include <array>
#include <cstdint>

#include "ibrc/headers.hpp"
#include "test_framework.hpp"

using ibrc::Aeth;
using ibrc::Bth;
using ibrc::MessageFamily;
using ibrc::NakCode;
using ibrc::PacketKind;
using ibrc::Reth;

TEST_CASE(bth_roundtrip_and_wire_layout) {
    Bth bth;
    bth.opcode = ibrc::kOpWriteOnly;
    bth.pkey = 0x1234u;
    bth.dest_qp = 0xABCDEFu;
    bth.psn = 0x123456u;
    bth.pad_count = 2;
    bth.tver = 1;
    bth.solicited = true;
    bth.mig_req = true;
    bth.ack_req = true;

    std::array<std::uint8_t, ibrc::kBthSize> bytes{};
    ibrc::encode_bth(bth, bytes.data());
    CHECK_EQ(bytes[0], 0x0Au);
    CHECK_EQ(bytes[1], 0xE4u);
    CHECK_EQ(bytes[2], 0x12u);
    CHECK_EQ(bytes[3], 0x34u);
    CHECK_EQ(bytes[4], 0x00u);
    CHECK_EQ(bytes[5], 0xABu);
    CHECK_EQ(bytes[6], 0xCDu);
    CHECK_EQ(bytes[7], 0xEFu);
    CHECK_EQ(bytes[8], 0x80u);
    CHECK_EQ(bytes[9], 0x12u);
    CHECK_EQ(bytes[10], 0x34u);
    CHECK_EQ(bytes[11], 0x56u);

    const Bth decoded = ibrc::decode_bth(bytes.data());
    CHECK_EQ(decoded.opcode, bth.opcode);
    CHECK_EQ(decoded.pkey, bth.pkey);
    CHECK_EQ(decoded.dest_qp, bth.dest_qp);
    CHECK_EQ(decoded.psn, bth.psn);
    CHECK_EQ(decoded.pad_count, bth.pad_count);
    CHECK_EQ(decoded.tver, bth.tver);
    CHECK(decoded.solicited);
    CHECK(decoded.mig_req);
    CHECK(decoded.ack_req);
}

TEST_CASE(aeth_syndromes_and_timer_index) {
    const Aeth ack = ibrc::make_ack_aeth(0xABCDEFu);
    CHECK(ack.is_ack());
    CHECK(!ack.is_rnr());
    CHECK(!ack.is_nak());
    CHECK_EQ(ack.msn, 0xABCDEFu);

    const Aeth rnr = ibrc::make_rnr_aeth(16, 7);
    CHECK(rnr.is_rnr());
    CHECK(!rnr.is_ack());
    CHECK_EQ(rnr.timer_index(), 16u);
    CHECK_EQ(rnr.syndrome, 0x30u);
    CHECK_EQ(rnr.msn, 7u);

    const Aeth seq = ibrc::make_nak_aeth(NakCode::PsnSequenceError, 3);
    CHECK(seq.is_nak());
    CHECK_TRUE(seq.nak_code() == NakCode::PsnSequenceError);
    CHECK_EQ(seq.syndrome, 0x60u);

    const Aeth access =
        ibrc::make_nak_aeth(NakCode::RemoteAccessError, 3);
    CHECK_EQ(access.syndrome, 0x62u);
    CHECK_TRUE(access.nak_code() == NakCode::RemoteAccessError);

    std::array<std::uint8_t, ibrc::kAethSize> bytes{};
    ibrc::encode_aeth(access, bytes.data());
    CHECK_EQ(bytes[0], 0x62u);
    CHECK_EQ(bytes[1], 0x00u);
    CHECK_EQ(bytes[3], 0x03u);
    CHECK_EQ(ibrc::decode_aeth(bytes.data()).syndrome, 0x62u);
}

TEST_CASE(reth_roundtrip) {
    Reth reth;
    reth.virtual_address = 0x1122334455667788ull;
    reth.rkey = 0xDEADBEEFu;
    reth.length = 0x01020304u;

    std::array<std::uint8_t, ibrc::kRethSize> bytes{};
    ibrc::encode_reth(reth, bytes.data());
    CHECK_EQ(bytes[0], 0x11u);
    CHECK_EQ(bytes[7], 0x88u);
    CHECK_EQ(bytes[8], 0xDEu);
    CHECK_EQ(bytes[15], 0x04u);

    const Reth decoded = ibrc::decode_reth(bytes.data());
    CHECK_EQ(decoded.virtual_address, reth.virtual_address);
    CHECK_EQ(decoded.rkey, reth.rkey);
    CHECK_EQ(decoded.length, reth.length);
}

TEST_CASE(opcode_classification) {
    CHECK_TRUE(ibrc::opcode_family(ibrc::kOpSendOnly) ==
               MessageFamily::Send);
    CHECK_TRUE(ibrc::opcode_kind(ibrc::kOpSendOnly) == PacketKind::Only);
    CHECK_TRUE(ibrc::opcode_family(ibrc::kOpWriteFirst) ==
               MessageFamily::Write);
    CHECK_TRUE(ibrc::opcode_has_reth(ibrc::kOpWriteFirst));
    CHECK_TRUE(!ibrc::opcode_has_reth(ibrc::kOpWriteMiddle));
    CHECK_TRUE(ibrc::opcode_family(ibrc::kOpReadRequest) ==
               MessageFamily::ReadRequest);
    CHECK_TRUE(ibrc::opcode_kind(ibrc::kOpReadResponseLastImm) ==
               PacketKind::LastWithImmediate);
    CHECK_TRUE(ibrc::opcode_has_immediate(ibrc::kOpReadResponseLastImm));
    CHECK_TRUE(ibrc::opcode_family(ibrc::kOpAtomicAck) ==
               MessageFamily::Atomic);
    CHECK_TRUE(ibrc::opcode_family(ibrc::kOpAcknowledge) ==
               MessageFamily::Acknowledge);
    CHECK_TRUE(!ibrc::opcode_consumes_psn(ibrc::kOpAcknowledge));
    CHECK_TRUE(ibrc::opcode_consumes_psn(ibrc::kOpSendOnly));
}
