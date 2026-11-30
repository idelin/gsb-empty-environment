#include "tests.hpp"
#include "test_harness.hpp"

#include "iscsi/codec.hpp"
#include "iscsi/crc32c.hpp"
#include "iscsi/target_session.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

using namespace iscsi;

namespace test {
namespace {

constexpr std::uint32_t kItt = 0x11223344u;
constexpr std::uint32_t kTtt = 0x55667788u;

std::array<std::uint8_t, 16> write_cdb() {
    std::array<std::uint8_t, 16> cdb{};
    cdb[0] = 0x2au;
    cdb[1] = 0x00u;
    cdb[8] = 0x00u;
    cdb[9] = 0x10u;
    return cdb;
}

Pdu sample_command(std::uint32_t cmd_sn,
                   bool immediate,
                   std::vector<std::uint8_t> data = {}) {
    return Pdu::scsi_command(kItt, cmd_sn, 1u, 1u, write_cdb(), 0u, false, true,
                             0u, immediate, std::move(data));
}

void test_crc32c() {
    const std::string value = "123456789";
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(value.data());
    CHECK_EQ(crc32c(bytes, value.size()), 0xe3069283u);

    Crc32c incremental;
    incremental.update(bytes, 4u);
    incremental.update(bytes + 4u, value.size() - 4u);
    CHECK_EQ(incremental.finish(), 0xe3069283u);
}

void test_command_round_trip() {
    Pdu command = sample_command(0x01020304u, true, {0xaau, 0xbbu, 0xccu});
    const auto bhs = command.encode_bhs();

    CHECK_EQ(bhs[0], 0x41u);
    CHECK_EQ(bhs[1], 0x20u);
    CHECK_EQ(bhs[5], 0x00u);
    CHECK_EQ(bhs[6], 0x00u);
    CHECK_EQ(bhs[7], 0x03u);
    CHECK_EQ(load_be32(bhs.data() + 20), 1u);
    CHECK_EQ(load_be32(bhs.data() + 24), 0x01020304u);
    CHECK_EQ(load_be32(bhs.data() + 28), 1u);
    CHECK_EQ(bhs[32], 0x2au);

    Pdu decoded = Pdu::from_bhs(bhs.data());
    CHECK(decoded.opcode == Opcode::ScsiCommand);
    CHECK(decoded.immediate);
    CHECK(decoded.command_write());
    CHECK_EQ(decoded.initiator_task_tag, kItt);
    CHECK_EQ(decoded.cmd_sn, 0x01020304u);
    CHECK_EQ(decoded.expected_data_transfer_length, 1u);
    CHECK_EQ(decoded.cdb[0], 0x2au);
}

void test_digest_frame_and_parser() {
    Pdu command = sample_command(7u, false, {0x01u, 0x02u, 0x03u});
    const DigestConfig digest{true, true};
    const std::vector<std::uint8_t> frame = encode_pdu(command, digest);

    CHECK_EQ(frame.size(), static_cast<std::size_t>(60));
    CHECK_EQ(frame[48], static_cast<std::uint8_t>(crc32c(frame.data(), 48u) >> 24u));
    CHECK_EQ(frame[52], 0x01u);
    CHECK_EQ(frame[53], 0x02u);
    CHECK_EQ(frame[54], 0x03u);
    CHECK_EQ(frame[55], 0x00u);
    CHECK_EQ(load_be32(frame.data() + 56),
             crc32c(frame.data() + 52, 4u));

    PduParser parser(digest);
    parser.append(frame.data(), 20u);
    ParseResult result = parser.next();
    CHECK(result.status == ParseStatus::NeedMore);
    CHECK_EQ(parser.buffered(), static_cast<std::size_t>(20));

    parser.append(frame.data() + 20u, frame.size() - 20u);
    result = parser.next();
    CHECK(result.status == ParseStatus::Pdu);
    CHECK(result.digest_error == DigestError::None);
    CHECK(result.pdu.opcode == Opcode::ScsiCommand);
    CHECK_EQ(result.pdu.cmd_sn, 7u);
    CHECK_EQ(result.pdu.data.size(), static_cast<std::size_t>(3));
    CHECK_EQ(result.pdu.data[2], 0x03u);
    CHECK_EQ(parser.buffered(), static_cast<std::size_t>(0));
}

void test_independent_digest_options() {
    const Pdu command = sample_command(9u, false, {0x11u, 0x22u});

    PduParser header_only(DigestConfig{true, false});
    header_only.append(encode_pdu(command, DigestConfig{true, false}));
    ParseResult result = header_only.next();
    CHECK(result.status == ParseStatus::Pdu);
    CHECK_EQ(result.pdu.cmd_sn, 9u);
    CHECK_EQ(result.pdu.data.size(), static_cast<std::size_t>(2));

    PduParser data_only(DigestConfig{false, true});
    data_only.append(encode_pdu(command, DigestConfig{false, true}));
    result = data_only.next();
    CHECK(result.status == ParseStatus::Pdu);
    CHECK_EQ(result.pdu.cmd_sn, 9u);
    CHECK_EQ(result.pdu.data[1], 0x22u);

    PduParser none(DigestConfig{});
    none.append(encode_pdu(command, DigestConfig{}));
    result = none.next();
    CHECK(result.status == ParseStatus::Pdu);
    CHECK_EQ(result.pdu.data.size(), static_cast<std::size_t>(2));
}

void test_24_bit_length_and_padding() {
    std::vector<std::uint8_t> payload(5u, 0x5au);
    Pdu data_out = Pdu::data_out(kItt, kTtt, 9u, 3u, 0u, payload, 0u, false);
    const auto bhs = data_out.encode_bhs();
    CHECK_EQ(bhs[5], 0x00u);
    CHECK_EQ(bhs[6], 0x00u);
    CHECK_EQ(bhs[7], 0x05u);
    CHECK_EQ(load_be32(bhs.data() + 32), 3u);
    CHECK_EQ(load_be32(bhs.data() + 36), 0u);

    const std::vector<std::uint8_t> frame = encode_pdu(data_out);
    CHECK_EQ(frame.size(), static_cast<std::size_t>(56));
    CHECK_EQ(frame[53], 0x00u);
    CHECK_EQ(frame[54], 0x00u);
    CHECK_EQ(frame[55], 0x00u);

    Pdu length_probe;
    length_probe.data.assign(0x010203u, 0u);
    const auto length_bhs = length_probe.encode_bhs();
    CHECK_EQ(length_bhs[5], 0x01u);
    CHECK_EQ(length_bhs[6], 0x02u);
    CHECK_EQ(length_bhs[7], 0x03u);

    std::vector<std::uint8_t> maximum(kMaxDataSegmentLength + 1u, 0u);
    Pdu too_large;
    too_large.data = std::move(maximum);
    bool threw = false;
    try {
        static_cast<void>(encode_pdu(too_large));
    } catch (const std::length_error&) {
        threw = true;
    }
    CHECK(threw);
}

void test_supported_headers() {
    const Pdu response = Pdu::scsi_response(kItt, 9u, 10u, 20u, 0x02u, 0u, 5u, 4u);
    const auto rsp = response.encode_bhs();
    CHECK_EQ(rsp[0], 0x21u);
    CHECK_EQ(rsp[2], 0x00u);
    CHECK_EQ(rsp[3], 0x02u);
    CHECK_EQ(load_be32(rsp.data() + 24), 9u);
    CHECK_EQ(load_be32(rsp.data() + 36), 4u);
    CHECK_EQ(load_be32(rsp.data() + 44), 5u);

    const Pdu data_in = Pdu::data_in(kItt, kTtt, 9u, 10u, 20u, 1u, 4096u, {1u, 2u},
                                     true, true, 0x02u, 0u, 0x0123456789abcdefull);
    const auto din = data_in.encode_bhs();
    CHECK_EQ(din[0], 0x25u);
    CHECK_EQ(din[1], 0x81u);
    CHECK_EQ(din[3], 0x02u);
    CHECK_EQ(load_be64(din.data() + 8), 0x0123456789abcdefull);
    CHECK_EQ(load_be32(din.data() + 36), 1u);
    CHECK_EQ(load_be32(din.data() + 40), 4096u);

    const Pdu r2t = Pdu::r2t(kItt, kTtt, 9u, 10u, 20u, 2u, 8192u, 4096u);
    const auto rt = r2t.encode_bhs();
    CHECK_EQ(rt[0], 0x31u);
    CHECK_EQ(load_be32(rt.data() + 36), 2u);
    CHECK_EQ(load_be32(rt.data() + 40), 8192u);
    CHECK_EQ(load_be32(rt.data() + 44), 4096u);

    const Pdu nop = Pdu::nop_out(kItt, kInvalidTargetTransferTag, 12u, {0x55u}, true);
    const auto no = nop.encode_bhs();
    CHECK_EQ(no[0], 0x40u);
    CHECK_EQ(load_be32(no.data() + 16), kItt);
    CHECK_EQ(load_be32(no.data() + 20), kInvalidTargetTransferTag);

    const Pdu reject = Pdu::reject(RejectReason::DataDigestError, kItt, 9u, 10u, 20u,
                                   0x1234u, std::vector<std::uint8_t>(48u, 0x7fu));
    const auto rj = reject.encode_bhs();
    CHECK_EQ(rj[0], 0x3fu);
    CHECK_EQ(rj[1], 0x03u);
    CHECK_EQ(load_be16(rj.data() + 2), 0x1234u);
    CHECK_EQ(load_be32(rj.data() + 24), 9u);
}

void test_digest_error_reject_does_not_advance_cmd_sn() {
    TargetSessionConfig config;
    config.digest = DigestConfig{true, true};
    config.initial_exp_cmd_sn = 1u;
    config.initial_stat_sn = 1u;
    config.command_window = 8u;

    const Pdu valid = sample_command(1u, false, {0x10u, 0x20u, 0x30u});
    std::vector<std::uint8_t> data_corrupt = encode_pdu(valid, config.digest);
    data_corrupt[52] ^= 0x01u;

    TargetSession data_session(config);
    TargetResult data_result = data_session.receive_bytes(data_corrupt);
    CHECK_EQ(data_result.outgoing.size(), static_cast<std::size_t>(1));
    CHECK_EQ(data_result.outgoing[0].opcode, Opcode::Reject);
    CHECK_EQ(data_result.outgoing[0].reject_reason,
             static_cast<std::uint8_t>(RejectReason::DataDigestError));
    CHECK_EQ(data_session.exp_cmd_sn(), 1u);
    CHECK_EQ(data_session.stat_sn(), 2u);

    TargetResult retry_result =
        data_session.receive_bytes(encode_pdu(valid, config.digest));
    CHECK_EQ(retry_result.delivered_commands.size(), static_cast<std::size_t>(1));
    CHECK_EQ(retry_result.delivered_commands[0].cmd_sn, 1u);
    CHECK_EQ(data_session.exp_cmd_sn(), 2u);

    std::vector<std::uint8_t> header_corrupt = encode_pdu(valid, config.digest);
    header_corrupt[2] ^= 0x80u;
    TargetSession header_session(config);
    TargetResult header_result = header_session.receive_bytes(header_corrupt);
    CHECK_EQ(header_result.outgoing.size(), static_cast<std::size_t>(1));
    CHECK_EQ(header_result.outgoing[0].opcode, Opcode::Reject);
    CHECK_EQ(header_result.outgoing[0].reject_reason,
             static_cast<std::uint8_t>(RejectReason::HeaderDigestError));
    CHECK_EQ(header_session.exp_cmd_sn(), 1u);

    TargetResult header_retry =
        header_session.receive_bytes(encode_pdu(valid, config.digest));
    CHECK_EQ(header_retry.delivered_commands.size(), static_cast<std::size_t>(1));
    CHECK_EQ(header_session.exp_cmd_sn(), 2u);
}

} // namespace

void run_codec_tests() {
    test_crc32c();
    test_command_round_trip();
    test_digest_frame_and_parser();
    test_independent_digest_options();
    test_24_bit_length_and_padding();
    test_supported_headers();
    test_digest_error_reject_does_not_advance_cmd_sn();
}

} // namespace test
