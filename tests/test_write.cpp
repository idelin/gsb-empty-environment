#include "tests.hpp"
#include "test_harness.hpp"

#include "iscsi/write_flow.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

using namespace iscsi;

namespace test {
namespace {

constexpr std::uint32_t kItt = 0x01020304u;
constexpr std::uint32_t kTtt = 0x05060708u;

std::vector<std::uint8_t> pattern(std::uint32_t offset, std::uint32_t length) {
    std::vector<std::uint8_t> data(length);
    for (std::uint32_t index = 0; index < length; ++index) {
        data[index] = static_cast<std::uint8_t>((offset + index) & 0xffu);
    }
    return data;
}

WriteUpdate send_chunk(WriteFlow& flow,
                       std::uint32_t ttt,
                       std::uint32_t offset,
                       std::uint32_t data_sn,
                       std::uint32_t length,
                       bool final) {
    return flow.on_data_out(Pdu::data_out(kItt, ttt, 0u, data_sn, offset,
                                          pattern(offset, length), 0u, final));
}

void test_concurrent_r2t_and_wrap_free_data_sn_sequences() {
    WriteFlowConfig config;
    config.initial_r2t = true;
    config.first_burst_length = 1024u;
    config.max_burst_length = 1024u;
    config.max_recv_data_segment_length = 256u;
    config.max_outstanding_r2t = 2u;

    WriteFlow flow(config, 4096u, kTtt);
    WriteUpdate update = flow.begin({});
    CHECK(update.action == WriteAction::R2tRequired);
    CHECK_EQ(update.r2t_requests.size(), static_cast<std::size_t>(2));
    CHECK_EQ(update.r2t_requests[0].r2t_sn, 0u);
    CHECK_EQ(update.r2t_requests[0].buffer_offset, 0u);
    CHECK_EQ(update.r2t_requests[0].desired_length, 1024u);
    CHECK_EQ(update.r2t_requests[1].r2t_sn, 1u);
    CHECK_EQ(update.r2t_requests[1].buffer_offset, 1024u);

    // Complete the second R2T sequence first.  Each R2T sequence has its own
    // DataSN sequence starting at zero.
    update = send_chunk(flow, kTtt, 1024u, 0u, 256u, false);
    CHECK(update.action == WriteAction::DataExpected);
    update = send_chunk(flow, kTtt, 1280u, 1u, 256u, false);
    CHECK(update.action == WriteAction::DataExpected);
    update = send_chunk(flow, kTtt, 1536u, 2u, 256u, false);
    CHECK(update.action == WriteAction::DataExpected);
    update = send_chunk(flow, kTtt, 1792u, 3u, 256u, true);
    CHECK(update.action == WriteAction::R2tRequired);
    CHECK_EQ(update.r2t_requests.size(), static_cast<std::size_t>(1));
    CHECK_EQ(update.r2t_requests[0].r2t_sn, 2u);
    CHECK_EQ(update.r2t_requests[0].buffer_offset, 2048u);
    CHECK_EQ(update.r2t_requests[0].desired_length, 1024u);

    update = send_chunk(flow, kTtt, 0u, 0u, 256u, false);
    CHECK(update.action == WriteAction::DataExpected);
    update = send_chunk(flow, kTtt, 256u, 1u, 256u, false);
    CHECK(update.action == WriteAction::DataExpected);
    update = send_chunk(flow, kTtt, 512u, 2u, 256u, false);
    CHECK(update.action == WriteAction::DataExpected);
    update = send_chunk(flow, kTtt, 768u, 3u, 256u, true);
    CHECK(update.action == WriteAction::R2tRequired);
    CHECK_EQ(update.r2t_requests.size(), static_cast<std::size_t>(1));
    CHECK_EQ(update.r2t_requests[0].r2t_sn, 3u);
    CHECK_EQ(update.r2t_requests[0].buffer_offset, 3072u);

    // R2T #3 may complete while R2T #2 is still outstanding.
    update = send_chunk(flow, kTtt, 3072u, 0u, 256u, false);
    CHECK(update.action == WriteAction::DataExpected);
    update = send_chunk(flow, kTtt, 3328u, 1u, 256u, false);
    CHECK(update.action == WriteAction::DataExpected);
    update = send_chunk(flow, kTtt, 3584u, 2u, 256u, false);
    CHECK(update.action == WriteAction::DataExpected);
    update = send_chunk(flow, kTtt, 3840u, 3u, 256u, true);
    CHECK(update.action == WriteAction::DataExpected);
    CHECK(!flow.complete());

    update = send_chunk(flow, kTtt, 2048u, 0u, 256u, false);
    CHECK(update.action == WriteAction::DataExpected);
    update = send_chunk(flow, kTtt, 2304u, 1u, 256u, false);
    CHECK(update.action == WriteAction::DataExpected);
    update = send_chunk(flow, kTtt, 2560u, 2u, 256u, false);
    CHECK(update.action == WriteAction::DataExpected);
    update = send_chunk(flow, kTtt, 2816u, 3u, 256u, true);
    CHECK(update.action == WriteAction::Complete);
    CHECK(flow.complete());
    CHECK_EQ(flow.received_length(), 4096u);
    CHECK(flow.received_data() == pattern(0u, 4096u));
}

void test_unsolicited_and_first_burst() {
    WriteFlowConfig config;
    config.initial_r2t = false;
    config.first_burst_length = 512u;
    config.max_burst_length = 1024u;
    config.max_recv_data_segment_length = 256u;
    config.max_outstanding_r2t = 1u;

    WriteFlow flow(config, 2048u, kTtt);
    WriteUpdate update = flow.begin(pattern(0u, 100u));
    CHECK(update.action == WriteAction::DataExpected);
    CHECK_EQ(update.expected_data_sn, 0u);

    update = send_chunk(flow, kInvalidTargetTransferTag, 100u, 0u, 200u, false);
    CHECK(update.action == WriteAction::DataExpected);
    CHECK_EQ(update.expected_data_sn, 1u);

    update = send_chunk(flow, kInvalidTargetTransferTag, 300u, 1u, 212u, true);
    CHECK(update.action == WriteAction::R2tRequired);
    CHECK_EQ(update.r2t_requests.size(), static_cast<std::size_t>(1));
    CHECK_EQ(update.r2t_requests[0].buffer_offset, 512u);
    CHECK_EQ(update.r2t_requests[0].desired_length, 1024u);

    update = send_chunk(flow, kTtt, 512u, 0u, 256u, false);
    CHECK(update.action == WriteAction::DataExpected);
    update = send_chunk(flow, kTtt, 768u, 1u, 256u, false);
    CHECK(update.action == WriteAction::DataExpected);
    update = send_chunk(flow, kTtt, 1024u, 2u, 256u, false);
    CHECK(update.action == WriteAction::DataExpected);
    update = send_chunk(flow, kTtt, 1280u, 3u, 256u, true);
    CHECK(update.action == WriteAction::R2tRequired);
    CHECK_EQ(update.r2t_requests.size(), static_cast<std::size_t>(1));
    CHECK_EQ(update.r2t_requests[0].buffer_offset, 1536u);
    CHECK_EQ(update.r2t_requests[0].desired_length, 512u);

    update = send_chunk(flow, kTtt, 1536u, 0u, 256u, false);
    CHECK(update.action == WriteAction::DataExpected);
    update = send_chunk(flow, kTtt, 1792u, 1u, 256u, true);
    CHECK(update.action == WriteAction::Complete);
    CHECK(flow.received_data() == pattern(0u, 2048u));
}

void test_write_protocol_errors() {
    WriteFlowConfig config;
    config.initial_r2t = true;
    config.first_burst_length = 1024u;
    config.max_burst_length = 1024u;
    config.max_recv_data_segment_length = 256u;
    config.max_outstanding_r2t = 1u;

    {
        WriteFlow flow(config, 1024u, kTtt);
        CHECK(flow.begin({}).action == WriteAction::R2tRequired);
        WriteUpdate update = flow.on_data_out(
            Pdu::data_out(kItt, 0x9999u, 0u, 0u, 0u, pattern(0u, 256u)));
        CHECK(update.action == WriteAction::ProtocolError);
        CHECK(update.error == WriteError::InvalidTargetTransferTag);
    }
    {
        WriteFlow flow(config, 1024u, kTtt);
        CHECK(flow.begin({}).action == WriteAction::R2tRequired);
        WriteUpdate update = flow.on_data_out(
            Pdu::data_out(kItt, kTtt, 0u, 0u, 1u, pattern(0u, 256u)));
        CHECK(update.action == WriteAction::ProtocolError);
        CHECK(update.error == WriteError::InvalidBufferOffset);
    }
    {
        WriteFlow flow(config, 1024u, kTtt);
        CHECK(flow.begin({}).action == WriteAction::R2tRequired);
        WriteUpdate update = flow.on_data_out(
            Pdu::data_out(kItt, kTtt, 0u, 1u, 0u, pattern(0u, 256u)));
        CHECK(update.action == WriteAction::ProtocolError);
        CHECK(update.error == WriteError::InvalidDataSn);
    }
    {
        WriteFlow flow(config, 1024u, kTtt);
        CHECK(flow.begin({}).action == WriteAction::R2tRequired);
        WriteUpdate update = flow.on_data_out(
            Pdu::data_out(kItt, kTtt, 0u, 0u, 0u, pattern(0u, 257u)));
        CHECK(update.action == WriteAction::ProtocolError);
        CHECK(update.error == WriteError::DataSegmentTooLarge);
    }
    {
        WriteFlow flow(config, 1024u, kTtt);
        CHECK(flow.begin({}).action == WriteAction::R2tRequired);
        WriteUpdate update = flow.on_data_out(
            Pdu::data_out(kItt, kTtt, 0u, 0u, 0u, pattern(0u, 256u), 0u, true));
        CHECK(update.action == WriteAction::ProtocolError);
        CHECK(update.error == WriteError::UnexpectedFinalBit);
    }
    {
        WriteFlowConfig overrun_config = config;
        overrun_config.max_recv_data_segment_length = 512u;
        WriteFlow flow(overrun_config, 256u, kTtt);
        CHECK(flow.begin({}).action == WriteAction::R2tRequired);
        WriteUpdate update = flow.on_data_out(
            Pdu::data_out(kItt, kTtt, 0u, 0u, 0u, pattern(0u, 300u)));
        CHECK(update.action == WriteAction::ProtocolError);
        CHECK(update.error == WriteError::DataOverrun);
    }
    {
        WriteFlowConfig initial_config = config;
        initial_config.initial_r2t = false;
        initial_config.first_burst_length = 512u;
        initial_config.max_burst_length = 1024u;
        initial_config.max_recv_data_segment_length = 1024u;
        WriteFlow flow(initial_config, 2048u, kTtt);
        WriteUpdate update = flow.begin(pattern(0u, 600u));
        CHECK(update.action == WriteAction::ProtocolError);
        CHECK(update.error == WriteError::FirstBurstLengthExceeded);
    }
    {
        WriteFlowConfig initial_config = config;
        initial_config.initial_r2t = false;
        initial_config.first_burst_length = 512u;
        WriteFlow flow(initial_config, 2048u, kTtt);
        CHECK(flow.begin(pattern(0u, 100u)).action == WriteAction::DataExpected);
        CHECK(send_chunk(flow, kInvalidTargetTransferTag, 100u, 0u, 200u, false)
                  .action == WriteAction::DataExpected);
        CHECK(send_chunk(flow, kInvalidTargetTransferTag, 300u, 1u, 200u, false)
                  .action == WriteAction::DataExpected);
        WriteUpdate update =
            send_chunk(flow, kInvalidTargetTransferTag, 500u, 2u, 20u, false);
        CHECK(update.action == WriteAction::ProtocolError);
        CHECK(update.error == WriteError::FirstBurstLengthExceeded);
    }
    {
        WriteFlow flow(config, 1024u, kTtt);
        CHECK(flow.begin({}).action == WriteAction::R2tRequired);
        WriteUpdate update =
            send_chunk(flow, kInvalidTargetTransferTag, 0u, 0u, 256u, false);
        CHECK(update.action == WriteAction::ProtocolError);
        CHECK(update.error == WriteError::InitialR2TViolation);
    }
    {
        WriteFlowConfig no_immediate = config;
        no_immediate.immediate_data = false;
        WriteFlow flow(no_immediate, 1024u, kTtt);
        WriteUpdate update = flow.begin(pattern(0u, 16u));
        CHECK(update.action == WriteAction::ProtocolError);
        CHECK(update.error == WriteError::ImmediateDataNotSupported);
    }
}

} // namespace

void run_write_tests() {
    test_concurrent_r2t_and_wrap_free_data_sn_sequences();
    test_unsolicited_and_first_burst();
    test_write_protocol_errors();
}

} // namespace test
