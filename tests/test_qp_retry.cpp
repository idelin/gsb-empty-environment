#include <cstddef>
#include <cstdint>
#include <vector>

#include "ibrc/ibrc.hpp"
#include "qp_test_util.hpp"
#include "test_framework.hpp"

namespace {

std::vector<std::uint8_t> payload_bytes(std::size_t size,
                                        std::uint8_t seed = 1) {
    std::vector<std::uint8_t> data(size);
    for (std::size_t index = 0; index < size; ++index) {
        data[index] = static_cast<std::uint8_t>(
            static_cast<std::uint32_t>(seed) +
            static_cast<std::uint32_t>(index));
    }
    return data;
}

}  // namespace

using ibrc::NakCode;
using ibrc::QpErrorCode;
using ibrc::QpState;
using ibrc::RcQp;
using ibrc::WorkRequest;

TEST_CASE(qp_out_of_order_triggers_nak_and_go_back_n) {
    RcQp a(qp_test::make_config(1, 2, 4, 0));
    RcQp b(qp_test::make_config(2, 1, 4, 0));
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(b.post_recv(50, 32));
    const std::vector<std::uint8_t> payload = payload_bytes(12, 0x30);
    CHECK(a.post_send(WorkRequest::make_send(51, payload)));

    const std::vector<ibrc::Packet> sent = a.poll(0);
    CHECK_EQ(sent.size(), static_cast<std::size_t>(3));
    b.receive(sent[0], 0);
    b.receive(sent[2], 0);
    b.receive(sent[2], 0);
    const std::vector<ibrc::Packet> naks = b.poll(0);
    CHECK_EQ(naks.size(), static_cast<std::size_t>(1));
    CHECK_TRUE(naks[0].aeth.is_nak());
    CHECK_TRUE(naks[0].aeth.nak_code() == NakCode::PsnSequenceError);
    CHECK_EQ(naks[0].bth.psn, 1u);

    a.receive(naks[0], 0);
    CHECK_EQ(a.retry_count(), 1u);
    CHECK_EQ(a.rnr_retry_count(), 0u);
    CHECK_TRUE(a.state() == QpState::Rts);

    const std::vector<ibrc::Packet> retransmitted = a.poll(0);
    CHECK_EQ(retransmitted.size(), static_cast<std::size_t>(3));
    CHECK_EQ(retransmitted[0].bth.psn, 0u);
    CHECK_EQ(retransmitted[1].bth.psn, 1u);
    CHECK_EQ(retransmitted[2].bth.psn, 2u);
    qp_test::deliver(retransmitted, b, 0);
    qp_test::pump(a, b, 0);
    const std::vector<ibrc::RecvCompletion> recvs = b.take_recv_completions();
    CHECK_EQ(recvs.size(), static_cast<std::size_t>(1));
    CHECK(recvs[0].data == payload);
    CHECK_EQ(a.take_send_completions().size(), static_cast<std::size_t>(1));
    CHECK_EQ(a.retry_count(), 1u);
    CHECK_EQ(a.rnr_retry_count(), 0u);
}

TEST_CASE(qp_go_back_n_across_psn_wrap) {
    const std::uint32_t base = 0xFFFFFEu;
    RcQp a(qp_test::make_config(1, 2, 4, base));
    RcQp b(qp_test::make_config(2, 1, 4, base));
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(b.post_recv(1, 32));
    const std::vector<std::uint8_t> payload = payload_bytes(12, 0x70);
    CHECK(a.post_send(WorkRequest::make_send(2, payload)));
    const std::vector<ibrc::Packet> sent = a.poll(0);
    CHECK_EQ(sent.size(), static_cast<std::size_t>(3));
    CHECK_EQ(sent[0].bth.psn, 0xFFFFFEu);
    CHECK_EQ(sent[1].bth.psn, 0xFFFFFFu);
    CHECK_EQ(sent[2].bth.psn, 0u);

    b.receive(sent[0], 0);
    b.receive(sent[2], 0);
    const std::vector<ibrc::Packet> naks = b.poll(0);
    CHECK_EQ(naks.size(), static_cast<std::size_t>(1));
    CHECK_EQ(naks[0].bth.psn, 0xFFFFFFu);
    a.receive(naks[0], 0);

    const std::vector<ibrc::Packet> retransmitted = a.poll(0);
    CHECK_EQ(retransmitted.size(), static_cast<std::size_t>(3));
    CHECK_EQ(retransmitted[0].bth.psn, 0xFFFFFEu);
    CHECK_EQ(retransmitted[1].bth.psn, 0xFFFFFFu);
    CHECK_EQ(retransmitted[2].bth.psn, 0u);
    qp_test::deliver(retransmitted, b, 0);
    qp_test::pump(a, b, 0);
    CHECK_EQ(b.take_recv_completions().size(), static_cast<std::size_t>(1));
    CHECK_EQ(a.take_send_completions().size(), static_cast<std::size_t>(1));
    CHECK_EQ(a.retry_count(), 1u);
}

TEST_CASE(qp_local_timeout_uses_retry_count_and_errors) {
    ibrc::QpConfig config = qp_test::make_config(1, 2, 4, 0);
    config.retry_limit = 2;
    config.retransmit_timeout_us = 1000;
    RcQp a(config);
    qp_test::bring_up(a);
    CHECK(a.post_send(WorkRequest::make_send(1, payload_bytes(8))));

    CHECK_EQ(a.poll(0).size(), static_cast<std::size_t>(2));
    CHECK_EQ(a.poll(1000).size(), static_cast<std::size_t>(2));
    CHECK_EQ(a.retry_count(), 1u);
    CHECK_EQ(a.poll(2000).size(), static_cast<std::size_t>(2));
    CHECK_EQ(a.retry_count(), 2u);
    CHECK_EQ(a.poll(3000).size(), static_cast<std::size_t>(0));
    CHECK_TRUE(a.state() == QpState::Error);
    CHECK_TRUE(a.error() == QpErrorCode::RetryExceeded);
    CHECK_EQ(a.retry_count(), 3u);
    CHECK_EQ(a.rnr_retry_count(), 0u);
    const std::vector<ibrc::SendCompletion> completions =
        a.take_send_completions();
    CHECK_EQ(completions.size(), static_cast<std::size_t>(1));
    CHECK(!completions[0].success);
    CHECK_TRUE(completions[0].error == QpErrorCode::RetryExceeded);
}

TEST_CASE(qp_rnr_backoff_retransmits_only_expected_psn) {
    RcQp a(qp_test::make_config(1, 2, 8, 0));
    RcQp b(qp_test::make_config(2, 1, 8, 0));
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(a.post_send(WorkRequest::make_send(1, payload_bytes(8))));

    const std::vector<ibrc::Packet> sent = a.poll(0);
    CHECK_EQ(sent.size(), static_cast<std::size_t>(1));
    b.receive(sent[0], 0);
    const std::vector<ibrc::Packet> rnrs = b.poll(0);
    CHECK_EQ(rnrs.size(), static_cast<std::size_t>(1));
    CHECK_TRUE(rnrs[0].aeth.is_rnr());
    CHECK_EQ(rnrs[0].aeth.timer_index(), 0u);
    CHECK_EQ(rnrs[0].bth.psn, 0u);

    a.receive(rnrs[0], 0);
    CHECK_EQ(a.rnr_retry_count(), 1u);
    CHECK_EQ(a.retry_count(), 0u);
    CHECK_EQ(a.poll(5).size(), static_cast<std::size_t>(0));
    const std::vector<ibrc::Packet> retry = a.poll(10);
    CHECK_EQ(retry.size(), static_cast<std::size_t>(1));
    CHECK_EQ(retry[0].bth.psn, 0u);

    CHECK(b.post_recv(2, 16));
    b.receive(retry[0], 10);
    const std::vector<ibrc::Packet> acks = b.poll(10);
    CHECK_EQ(acks.size(), static_cast<std::size_t>(1));
    a.receive(acks[0], 10);
    const std::vector<ibrc::RecvCompletion> recvs = b.take_recv_completions();
    CHECK_EQ(recvs.size(), static_cast<std::size_t>(1));
    CHECK_EQ(a.take_send_completions().size(), static_cast<std::size_t>(1));
    CHECK_EQ(a.rnr_retry_count(), 1u);
    CHECK_EQ(a.retry_count(), 0u);
}

TEST_CASE(qp_rnr_timer_index_grows_and_caps) {
    CHECK_EQ(ibrc::rnr_timer_us(0), 10u);
    CHECK_EQ(ibrc::rnr_timer_us(1), 20u);
    CHECK_EQ(ibrc::rnr_timer_us(16), 655360u);
    CHECK_EQ(ibrc::rnr_timer_us(31), 655360u);
}

TEST_CASE(qp_rnr_retry_limit_seven_is_infinite) {
    RcQp a(qp_test::make_config(1, 2, 8, 0));
    RcQp b(qp_test::make_config(2, 1, 8, 0));
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(a.post_send(WorkRequest::make_send(1, payload_bytes(8))));

    std::uint64_t now = 0;
    std::vector<ibrc::Packet> data = a.poll(now);
    CHECK_EQ(data.size(), static_cast<std::size_t>(1));
    for (std::uint32_t attempt = 0; attempt < 18; ++attempt) {
        b.receive(data[0], now);
        const std::vector<ibrc::Packet> rnrs = b.poll(now);
        CHECK_EQ(rnrs.size(), static_cast<std::size_t>(1));
        CHECK_TRUE(rnrs[0].aeth.is_rnr());
        const std::uint8_t expected_index =
            attempt < 16u ? static_cast<std::uint8_t>(attempt) : 16u;
        CHECK_EQ(rnrs[0].aeth.timer_index(), expected_index);
        a.receive(rnrs[0], now);
        now += ibrc::rnr_timer_us(expected_index);
        data = a.poll(now);
        CHECK_EQ(data.size(), static_cast<std::size_t>(1));
        CHECK_TRUE(a.state() == QpState::Rts);
    }
    CHECK_EQ(a.rnr_retry_count(), 18u);
    CHECK_EQ(a.retry_count(), 0u);

    CHECK(b.post_recv(3, 16));
    b.receive(data[0], now);
    const std::vector<ibrc::Packet> acks = b.poll(now);
    CHECK_EQ(acks.size(), static_cast<std::size_t>(1));
    a.receive(acks[0], now);
    CHECK_EQ(a.take_send_completions().size(), static_cast<std::size_t>(1));
    CHECK_EQ(b.take_recv_completions().size(), static_cast<std::size_t>(1));
}

TEST_CASE(qp_rnr_finite_limit_transitions_to_error) {
    ibrc::QpConfig config = qp_test::make_config(1, 2, 8, 0);
    config.rnr_retry_limit = 2;
    RcQp a(config);
    RcQp b(qp_test::make_config(2, 1, 8, 0));
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(a.post_send(WorkRequest::make_send(1, payload_bytes(8))));

    std::uint64_t now = 0;
    std::vector<ibrc::Packet> data = a.poll(now);
    CHECK_EQ(data.size(), static_cast<std::size_t>(1));
    for (std::uint32_t attempt = 0; attempt < 3; ++attempt) {
        b.receive(data[0], now);
        const std::vector<ibrc::Packet> rnrs = b.poll(now);
        CHECK_EQ(rnrs.size(), static_cast<std::size_t>(1));
        a.receive(rnrs[0], now);
        if (attempt < 2) {
            CHECK_TRUE(a.state() == QpState::Rts);
            now += ibrc::rnr_timer_us(rnrs[0].aeth.timer_index());
            data = a.poll(now);
            CHECK_EQ(data.size(), static_cast<std::size_t>(1));
        }
    }
    CHECK_TRUE(a.state() == QpState::Error);
    CHECK_TRUE(a.error() == QpErrorCode::RnrRetryExceeded);
    CHECK_EQ(a.rnr_retry_count(), 3u);
    CHECK_EQ(a.retry_count(), 0u);
}
