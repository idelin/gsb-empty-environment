#include <cstddef>
#include <cstdint>
#include <vector>

#include "ibrc/ibrc.hpp"
#include "qp_test_util.hpp"
#include "test_framework.hpp"

namespace {

std::vector<std::uint8_t> pattern(std::size_t size,
                                  std::uint8_t seed = 0x20) {
    std::vector<std::uint8_t> data(size);
    for (std::size_t index = 0; index < size; ++index) {
        data[index] = static_cast<std::uint8_t>(
            static_cast<std::uint32_t>(seed) +
            static_cast<std::uint32_t>(index));
    }
    return data;
}

}  // namespace

using ibrc::MessageOp;
using ibrc::QpErrorCode;
using ibrc::QpState;
using ibrc::RcQp;
using ibrc::WorkRequest;

TEST_CASE(qp_state_machine_transitions) {
    RcQp qp(qp_test::make_config(1, 2, 8, 0));
    CHECK_TRUE(qp.state() == QpState::Reset);
    CHECK(!qp.post_recv(1, 16));
    CHECK(!qp.post_send(WorkRequest::make_send(1, {1, 2, 3})));
    CHECK(!qp.rtr());
    CHECK(!qp.rts());
    CHECK(qp.init());
    CHECK(!qp.init());
    CHECK_TRUE(qp.state() == QpState::Init);
    CHECK(!qp.rts());
    CHECK(qp.rtr());
    CHECK(!qp.rtr());
    CHECK_TRUE(qp.state() == QpState::Rtr);
    CHECK(qp.post_recv(1, 16));
    CHECK(qp.rts());
    CHECK_TRUE(qp.state() == QpState::Rts);
    CHECK(qp.post_send(WorkRequest::make_send(2, {1, 2, 3})));
    CHECK(qp.transition_to_error(QpErrorCode::InvalidPacket));
    CHECK_TRUE(qp.state() == QpState::Error);
    CHECK_TRUE(qp.error() == QpErrorCode::InvalidPacket);
    CHECK(!qp.transition_to_error(QpErrorCode::InvalidPsn));
    qp.reset();
    CHECK_TRUE(qp.state() == QpState::Reset);
    CHECK_EQ(qp.retry_count(), 0u);
    CHECK_EQ(qp.rnr_retry_count(), 0u);
}

TEST_CASE(qp_send_receive_multipacket) {
    RcQp a(qp_test::make_config(1, 2, 8, 0));
    RcQp b(qp_test::make_config(2, 1, 8, 0));
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(b.post_recv(91, 64));
    const std::vector<std::uint8_t> payload = pattern(20);
    CHECK(a.post_send(WorkRequest::make_send(7, payload)));
    qp_test::pump(a, b, 0);

    const std::vector<ibrc::SendCompletion> sends = a.take_send_completions();
    CHECK_EQ(sends.size(), static_cast<std::size_t>(1));
    CHECK_EQ(sends[0].wr_id, 7u);
    CHECK_TRUE(sends[0].success);
    CHECK_TRUE(sends[0].op == MessageOp::Send);

    const std::vector<ibrc::RecvCompletion> recvs = b.take_recv_completions();
    CHECK_EQ(recvs.size(), static_cast<std::size_t>(1));
    CHECK_EQ(recvs[0].wr_id, 91u);
    CHECK_TRUE(recvs[0].success);
    CHECK(recvs[0].data == payload);
    CHECK_EQ(b.expected_psn(), 3u);
    CHECK_EQ(a.retry_count(), 0u);
    CHECK_EQ(a.rnr_retry_count(), 0u);
}

TEST_CASE(qp_send_psn_wrap_ffffff_to_zero) {
    const std::uint32_t base = 0xFFFFFEu;
    RcQp a(qp_test::make_config(1, 2, 8, base));
    RcQp b(qp_test::make_config(2, 1, 8, base));
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(b.post_recv(3, 64));
    const std::vector<std::uint8_t> payload = pattern(24, 0x80);
    CHECK(a.post_send(WorkRequest::make_send(5, payload)));
    qp_test::pump(a, b, 0);

    const std::vector<ibrc::RecvCompletion> recvs = b.take_recv_completions();
    CHECK_EQ(recvs.size(), static_cast<std::size_t>(1));
    CHECK(recvs[0].data == payload);
    CHECK_EQ(a.send_psn(), 1u);
    CHECK_EQ(b.expected_psn(), 1u);
    CHECK_EQ(a.take_send_completions().size(), static_cast<std::size_t>(1));
}

TEST_CASE(qp_two_sends_pipeline_in_order) {
    RcQp a(qp_test::make_config(1, 2, 4, 0));
    RcQp b(qp_test::make_config(2, 1, 4, 0));
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(b.post_recv(1, 32));
    CHECK(b.post_recv(2, 32));
    const std::vector<std::uint8_t> first = pattern(9, 1);
    const std::vector<std::uint8_t> second = pattern(13, 100);
    CHECK(a.post_send(WorkRequest::make_send(11, first)));
    CHECK(a.post_send(WorkRequest::make_send(12, second)));
    qp_test::pump(a, b, 0);

    const std::vector<ibrc::RecvCompletion> recvs = b.take_recv_completions();
    CHECK_EQ(recvs.size(), static_cast<std::size_t>(2));
    CHECK_EQ(recvs[0].wr_id, 1u);
    CHECK(recvs[0].data == first);
    CHECK_EQ(recvs[1].wr_id, 2u);
    CHECK(recvs[1].data == second);
    CHECK_EQ(a.take_send_completions().size(), static_cast<std::size_t>(2));
}

TEST_CASE(qp_write_updates_remote_memory) {
    ibrc::MemoryRegion memory(64, 0xA5u);
    RcQp a(qp_test::make_config(1, 2, 8, 0));
    RcQp b(qp_test::make_config(2, 1, 8, 0), &memory);
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    const std::vector<std::uint8_t> payload = pattern(21, 0x10);
    CHECK(a.post_send(WorkRequest::make_write(21, 8, 0xA5u, payload)));
    qp_test::pump(a, b, 0);

    std::vector<std::uint8_t> actual(21);
    CHECK(memory.read(8, actual.data(), actual.size()));
    CHECK(actual == payload);
    CHECK_EQ(a.take_send_completions().size(), static_cast<std::size_t>(1));
    CHECK_EQ(b.take_recv_completions().size(), static_cast<std::size_t>(0));
}

TEST_CASE(qp_duplicate_send_is_idempotent) {
    RcQp a(qp_test::make_config(1, 2, 16, 0));
    RcQp b(qp_test::make_config(2, 1, 16, 0));
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(b.post_recv(77, 32));
    const std::vector<std::uint8_t> payload = pattern(8, 4);
    CHECK(a.post_send(WorkRequest::make_send(76, payload)));
    const std::vector<ibrc::Packet> sent = a.poll(0);
    CHECK_EQ(sent.size(), static_cast<std::size_t>(1));
    b.receive(sent[0], 0);
    const std::vector<ibrc::Packet> acks = b.poll(0);
    CHECK_EQ(acks.size(), static_cast<std::size_t>(1));
    a.receive(acks[0], 0);

    b.receive(sent[0], 0);
    const std::vector<ibrc::Packet> duplicate_acks = b.poll(0);
    CHECK_EQ(duplicate_acks.size(), static_cast<std::size_t>(1));
    CHECK_TRUE(duplicate_acks[0].aeth.is_ack());

    const std::vector<ibrc::RecvCompletion> recvs = b.take_recv_completions();
    CHECK_EQ(recvs.size(), static_cast<std::size_t>(1));
    CHECK(recvs[0].data == payload);
    CHECK_EQ(a.take_send_completions().size(), static_cast<std::size_t>(1));
}

TEST_CASE(qp_recv_length_error_is_reported) {
    RcQp a(qp_test::make_config(1, 2, 8, 0));
    RcQp b(qp_test::make_config(2, 1, 8, 0));
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(b.post_recv(9, 2));
    CHECK(a.post_send(WorkRequest::make_send(10, pattern(6))));
    qp_test::pump(a, b, 0);

    const std::vector<ibrc::RecvCompletion> recvs = b.take_recv_completions();
    CHECK_EQ(recvs.size(), static_cast<std::size_t>(1));
    CHECK(!recvs[0].success);
    CHECK_TRUE(recvs[0].error == QpErrorCode::LocalLength);
    CHECK_EQ(a.take_send_completions().size(), static_cast<std::size_t>(1));
}

TEST_CASE(qp_send_with_immediate_delivers_immediate) {
    RcQp a(qp_test::make_config(1, 2, 16, 0));
    RcQp b(qp_test::make_config(2, 1, 16, 0));
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(b.post_recv(4, 32));
    WorkRequest request = WorkRequest::make_send(5, pattern(8, 9));
    request.has_imm = true;
    request.immediate = 0xCAFEBABEu;
    CHECK(a.post_send(request));
    qp_test::pump(a, b, 0);

    const std::vector<ibrc::RecvCompletion> recvs = b.take_recv_completions();
    CHECK_EQ(recvs.size(), static_cast<std::size_t>(1));
    CHECK(recvs[0].has_imm);
    CHECK_EQ(recvs[0].immediate, 0xCAFEBABEu);
    CHECK(recvs[0].data == pattern(8, 9));
}

TEST_CASE(qp_cumulative_ack_advances_partial_wqe) {
    ibrc::QpConfig config = qp_test::make_config(1, 2, 4, 0);
    config.ack_every_packet = true;
    RcQp a(config);
    ibrc::QpConfig b_config = qp_test::make_config(2, 1, 4, 0);
    b_config.ack_every_packet = true;
    RcQp b(b_config);
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(b.post_recv(1, 32));
    CHECK(a.post_send(WorkRequest::make_send(2, pattern(12))));

    const std::vector<ibrc::Packet> sent = a.poll(0);
    CHECK_EQ(sent.size(), static_cast<std::size_t>(3));
    b.receive(sent[0], 0);
    b.receive(sent[1], 0);
    const std::vector<ibrc::Packet> acks = b.poll(0);
    CHECK_EQ(acks.size(), static_cast<std::size_t>(2));
    qp_test::deliver(acks, a, 0);
    CHECK_EQ(a.acked_psn(), 1u);
    CHECK_EQ(a.outstanding_send_jobs(), static_cast<std::size_t>(1));
    CHECK_EQ(a.take_send_completions().size(), static_cast<std::size_t>(0));

    b.receive(sent[2], 0);
    const std::vector<ibrc::Packet> final_ack = b.poll(0);
    CHECK_EQ(final_ack.size(), static_cast<std::size_t>(1));
    a.receive(final_ack[0], 0);
    CHECK_EQ(a.acked_psn(), 2u);
    CHECK_EQ(a.outstanding_send_jobs(), static_cast<std::size_t>(0));
    CHECK_EQ(a.take_send_completions().size(), static_cast<std::size_t>(1));
    CHECK_EQ(b.take_recv_completions().size(), static_cast<std::size_t>(1));
}

TEST_CASE(qp_duplicate_multipacket_interior_psn_is_idempotent) {
    RcQp a(qp_test::make_config(1, 2, 4, 0));
    RcQp b(qp_test::make_config(2, 1, 4, 0));
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(b.post_recv(1, 32));
    const std::vector<std::uint8_t> payload = pattern(12, 0x44);
    CHECK(a.post_send(WorkRequest::make_send(2, payload)));
    const std::vector<ibrc::Packet> sent = a.poll(0);
    CHECK_EQ(sent.size(), static_cast<std::size_t>(3));
    qp_test::deliver(sent, b, 0);
    const std::vector<ibrc::Packet> acks = b.poll(0);
    qp_test::deliver(acks, a, 0);
    CHECK_EQ(b.take_recv_completions().size(), static_cast<std::size_t>(1));

    b.receive(sent[1], 0);
    const std::vector<ibrc::Packet> duplicate_acks = b.poll(0);
    CHECK_EQ(duplicate_acks.size(), static_cast<std::size_t>(1));
    CHECK_TRUE(duplicate_acks[0].aeth.is_ack());
    CHECK_EQ(b.take_recv_completions().size(), static_cast<std::size_t>(0));
}

TEST_CASE(qp_send_zero_length_message) {
    RcQp a(qp_test::make_config(1, 2, 8, 0));
    RcQp b(qp_test::make_config(2, 1, 8, 0));
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(b.post_recv(1, 0));
    CHECK(a.post_send(WorkRequest::make_send(2, {})));
    qp_test::pump(a, b, 0);
    const std::vector<ibrc::RecvCompletion> recvs = b.take_recv_completions();
    CHECK_EQ(recvs.size(), static_cast<std::size_t>(1));
    CHECK(recvs[0].success);
    CHECK_EQ(recvs[0].data.size(), static_cast<std::size_t>(0));
    CHECK_EQ(a.take_send_completions().size(), static_cast<std::size_t>(1));
}

TEST_CASE(qp_small_send_window_still_drains_multipacket_message) {
    ibrc::QpConfig a_config = qp_test::make_config(1, 2, 4, 0, 1);
    RcQp a(a_config);
    RcQp b(qp_test::make_config(2, 1, 4, 0));
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(b.post_recv(1, 32));
    const std::vector<std::uint8_t> payload = pattern(12, 0x60);
    CHECK(a.post_send(WorkRequest::make_send(2, payload)));
    qp_test::pump(a, b, 0, 64);
    const std::vector<ibrc::RecvCompletion> recvs = b.take_recv_completions();
    CHECK_EQ(recvs.size(), static_cast<std::size_t>(1));
    CHECK(recvs[0].data == payload);
    CHECK_EQ(a.take_send_completions().size(), static_cast<std::size_t>(1));
    CHECK_EQ(a.retry_count(), 0u);
}
