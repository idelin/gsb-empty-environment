#include "tests.hpp"
#include "test_harness.hpp"

#include "iscsi/codec.hpp"
#include "iscsi/target_session.hpp"

#include <array>
#include <cstdint>
#include <vector>

using namespace iscsi;

namespace test {
namespace {

constexpr std::uint32_t kItt = 0x0a0b0c0du;

std::array<std::uint8_t, 16> write_cdb() {
    std::array<std::uint8_t, 16> cdb{};
    cdb[0] = 0x2au;
    return cdb;
}

std::vector<std::uint8_t> pattern(std::uint32_t offset, std::uint32_t length) {
    std::vector<std::uint8_t> data(length);
    for (std::uint32_t index = 0; index < length; ++index) {
        data[index] = static_cast<std::uint8_t>((offset + index) & 0xffu);
    }
    return data;
}

void test_automatic_write_and_nop() {
    TargetSessionConfig config;
    config.initial_r2t = true;
    config.first_burst_length = 512u;
    config.max_burst_length = 512u;
    config.max_recv_data_segment_length = 256u;
    config.max_outstanding_r2t = 1u;
    config.initial_exp_cmd_sn = 1u;
    config.initial_stat_sn = 1u;
    config.command_window = 8u;

    TargetSession session(config);
    const Pdu command = Pdu::scsi_command(
        kItt, 1u, 1u, 512u, write_cdb(), 0u, false, true);
    TargetResult result = session.receive_bytes(encode_pdu(command));
    CHECK_EQ(result.delivered_commands.size(), static_cast<std::size_t>(1));
    CHECK_EQ(result.outgoing.size(), static_cast<std::size_t>(1));
    CHECK(result.outgoing[0].opcode == Opcode::R2t);
    CHECK_EQ(result.outgoing[0].buffer_offset, 0u);
    CHECK_EQ(result.outgoing[0].desired_data_transfer_length, 512u);
    CHECK_EQ(result.outgoing[0].stat_sn, 1u);
    const std::uint32_t ttt = result.outgoing[0].target_transfer_tag;
    CHECK(ttt != kInvalidTargetTransferTag);
    CHECK_EQ(session.exp_cmd_sn(), 2u);

    result = session.receive_bytes(encode_pdu(
        Pdu::data_out(kItt, ttt, 1u, 0u, 0u, pattern(0u, 256u))));
    CHECK(result.outgoing.empty());

    result = session.receive_bytes(encode_pdu(
        Pdu::data_out(kItt, ttt, 1u, 1u, 256u, pattern(256u, 256u), 0u, true)));
    CHECK_EQ(result.completed_writes.size(), static_cast<std::size_t>(1));
    CHECK(result.completed_writes[0].data == pattern(0u, 512u));
    CHECK_EQ(result.outgoing.size(), static_cast<std::size_t>(1));
    CHECK(result.outgoing[0].opcode == Opcode::ScsiResponse);
    CHECK_EQ(result.outgoing[0].status, 0u);
    CHECK_EQ(result.outgoing[0].stat_sn, 1u);
    CHECK_EQ(session.stat_sn(), 2u);

    const Pdu nop = Pdu::nop_out(kItt, kInvalidTargetTransferTag, 1u, {0xdeu, 0xadu});
    result = session.receive_bytes(encode_pdu(nop));
    CHECK_EQ(result.outgoing.size(), static_cast<std::size_t>(1));
    CHECK(result.outgoing[0].opcode == Opcode::NopIn);
    CHECK(result.outgoing[0].data == std::vector<std::uint8_t>({0xdeu, 0xadu}));
    CHECK_EQ(result.outgoing[0].stat_sn, 2u);

    const Pdu no_response_nop =
        Pdu::nop_out(0xffffffffu, 0xffffffffu, 1u, {}, false);
    result = session.receive_bytes(encode_pdu(no_response_nop));
    CHECK(result.outgoing.empty());
    CHECK_EQ(session.stat_sn(), 3u);
}

void test_command_window_in_session() {
    TargetSessionConfig config;
    config.initial_exp_cmd_sn = 1u;
    config.command_window = 8u;
    TargetSession session(config);

    const std::array<std::uint8_t, 16> cdb{};
    TargetResult result = session.receive_bytes(encode_pdu(
        Pdu::scsi_command(kItt, 3u, 1u, 0u, cdb, 0u, true, false)));
    CHECK(result.delivered_commands.empty());
    CHECK_EQ(session.queued_commands(), static_cast<std::size_t>(1));

    result = session.receive_bytes(encode_pdu(
        Pdu::scsi_command(kItt + 1u, 2u, 1u, 0u, cdb, 0u, true, false)));
    CHECK(result.delivered_commands.empty());
    CHECK_EQ(session.queued_commands(), static_cast<std::size_t>(2));

    result = session.receive_bytes(encode_pdu(
        Pdu::scsi_command(kItt + 2u, 1u, 1u, 0u, cdb, 0u, true, false)));
    CHECK_EQ(result.delivered_commands.size(), static_cast<std::size_t>(3));
    CHECK_EQ(result.delivered_commands[0].cmd_sn, 1u);
    CHECK_EQ(result.delivered_commands[1].cmd_sn, 2u);
    CHECK_EQ(result.delivered_commands[2].cmd_sn, 3u);
    CHECK_EQ(session.exp_cmd_sn(), 4u);

    result = session.receive_bytes(encode_pdu(
        Pdu::scsi_command(kItt + 3u, 2u, 1u, 0u, cdb, 0u, true, false)));
    CHECK_EQ(result.dropped_commands.size(), static_cast<std::size_t>(1));
    CHECK_EQ(session.exp_cmd_sn(), 4u);
}

} // namespace

void run_session_tests() {
    test_automatic_write_and_nop();
    test_command_window_in_session();
}

} // namespace test
