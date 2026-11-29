#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "ibrc/ibrc.hpp"
#include "qp_test_util.hpp"
#include "test_framework.hpp"

namespace {

void fill_pattern(ibrc::MemoryRegion& memory) {
    for (std::size_t index = 0; index < memory.size(); ++index) {
        memory.data()[index] = static_cast<std::uint8_t>(index + 1u);
    }
}

std::vector<std::uint8_t> slice(const ibrc::MemoryRegion& memory,
                                std::size_t offset, std::size_t length) {
    std::vector<std::uint8_t> data(length);
    if (length != 0) {
        std::memcpy(data.data(), memory.data() + offset, length);
    }
    return data;
}

}  // namespace

using ibrc::MessageOp;
using ibrc::PacketKind;
using ibrc::RcQp;
using ibrc::WorkRequest;

TEST_CASE(qp_read_pipeline_assigns_contiguous_psn_ranges_in_order) {
    ibrc::MemoryRegion memory(64, 0x55u);
    fill_pattern(memory);
    RcQp a(qp_test::make_config(1, 2, 4, 0));
    RcQp b(qp_test::make_config(2, 1, 4, 0), &memory);
    qp_test::bring_up(a);
    qp_test::bring_up(b);

    CHECK(a.post_send(WorkRequest::make_read(1, 0, 0x55u, 10)));
    CHECK(a.post_send(WorkRequest::make_read(2, 16, 0x55u, 6)));
    CHECK(a.post_send(WorkRequest::make_read(3, 32, 0x55u, 20)));

    const std::vector<ibrc::Packet> requests = a.poll(0);
    CHECK_EQ(requests.size(), static_cast<std::size_t>(3));
    qp_test::deliver(requests, b, 0);

    const std::vector<ibrc::Packet> responses = b.poll(0);
    CHECK_EQ(responses.size(), static_cast<std::size_t>(10));
    for (std::size_t index = 0; index < responses.size(); ++index) {
        CHECK_EQ(responses[index].bth.psn,
                 static_cast<std::uint32_t>(index));
        CHECK_TRUE(ibrc::opcode_family(responses[index].bth.opcode) ==
                   ibrc::MessageFamily::ReadResponse);
    }
    CHECK_TRUE(ibrc::opcode_kind(responses[0].bth.opcode) ==
               PacketKind::First);
    CHECK_TRUE(ibrc::opcode_kind(responses[2].bth.opcode) ==
               PacketKind::Last);
    CHECK_TRUE(ibrc::opcode_kind(responses[3].bth.opcode) ==
               PacketKind::First);
    CHECK_TRUE(ibrc::opcode_kind(responses[4].bth.opcode) ==
               PacketKind::Last);
    CHECK_TRUE(ibrc::opcode_kind(responses[5].bth.opcode) ==
               PacketKind::First);
    CHECK_TRUE(ibrc::opcode_kind(responses[9].bth.opcode) ==
               PacketKind::Last);

    qp_test::deliver(responses, a, 0);
    const std::vector<ibrc::SendCompletion> completions =
        a.take_send_completions();
    CHECK_EQ(completions.size(), static_cast<std::size_t>(3));
    CHECK_TRUE(completions[0].op == MessageOp::Read);
    CHECK_EQ(completions[0].wr_id, 1u);
    CHECK(completions[0].result == slice(memory, 0, 10));
    CHECK_EQ(completions[1].wr_id, 2u);
    CHECK(completions[1].result == slice(memory, 16, 6));
    CHECK_EQ(completions[2].wr_id, 3u);
    CHECK(completions[2].result == slice(memory, 32, 20));

    const std::vector<ibrc::Packet> acks = a.poll(0);
    CHECK_EQ(acks.size(), static_cast<std::size_t>(3));
    qp_test::deliver(acks, b, 0);
    CHECK_EQ(b.read_inflight(), 0u);
    CHECK_EQ(a.retry_count(), 0u);
    CHECK_EQ(a.rnr_retry_count(), 0u);
}

TEST_CASE(qp_duplicate_read_request_replays_cached_response) {
    ibrc::MemoryRegion memory(32, 0x11u);
    fill_pattern(memory);
    RcQp a(qp_test::make_config(1, 2, 4, 0));
    RcQp b(qp_test::make_config(2, 1, 4, 0), &memory);
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(a.post_send(WorkRequest::make_read(1, 4, 0x11u, 10)));
    const std::vector<ibrc::Packet> requests = a.poll(0);
    CHECK_EQ(requests.size(), static_cast<std::size_t>(1));
    b.receive(requests[0], 0);
    const std::vector<ibrc::Packet> responses = b.poll(0);
    CHECK_EQ(responses.size(), static_cast<std::size_t>(3));

    qp_test::deliver(responses, a, 0);
    const std::vector<ibrc::SendCompletion> completions =
        a.take_send_completions();
    CHECK_EQ(completions.size(), static_cast<std::size_t>(1));
    CHECK(completions[0].result == slice(memory, 4, 10));

    const std::vector<ibrc::Packet> acks = a.poll(0);
    CHECK_EQ(acks.size(), static_cast<std::size_t>(1));
    qp_test::deliver(acks, b, 0);
    CHECK_EQ(b.read_inflight(), 0u);

    for (std::size_t index = 0; index < memory.size(); ++index) {
        memory.data()[index] = 0xEEu;
    }
    b.receive(requests[0], 0);
    const std::vector<ibrc::Packet> replayed = b.poll(0);
    CHECK_EQ(replayed.size(), static_cast<std::size_t>(3));
    for (std::size_t index = 0; index < replayed.size(); ++index) {
        CHECK_EQ(replayed[index].bth.psn, responses[index].bth.psn);
        CHECK(ibrc::serialize_packet(replayed[index]) ==
              ibrc::serialize_packet(responses[index]));
    }

    qp_test::deliver(replayed, a, 0);
    CHECK_EQ(a.take_send_completions().size(), static_cast<std::size_t>(0));
    CHECK_EQ(b.read_inflight(), 0u);
}

TEST_CASE(qp_duplicate_atomic_does_not_execute_twice) {
    ibrc::MemoryRegion memory(32, 0x33u);
    CHECK(memory.store_u64(0, 10));
    RcQp a(qp_test::make_config(1, 2, 8, 0));
    RcQp b(qp_test::make_config(2, 1, 8, 0), &memory);
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(a.post_send(
        WorkRequest::make_atomic_fetch_add(1, 0, 0x33u, 5)));

    const std::vector<ibrc::Packet> requests = a.poll(0);
    CHECK_EQ(requests.size(), static_cast<std::size_t>(1));
    b.receive(requests[0], 0);
    const std::vector<ibrc::Packet> acks = b.poll(0);
    CHECK_EQ(acks.size(), static_cast<std::size_t>(1));
    CHECK_EQ(acks[0].bth.opcode, ibrc::kOpAtomicAck);

    std::uint64_t value = 0;
    CHECK(memory.load_u64(0, &value));
    CHECK_EQ(value, 15u);

    a.receive(acks[0], 0);
    const std::vector<ibrc::SendCompletion> completions =
        a.take_send_completions();
    CHECK_EQ(completions.size(), static_cast<std::size_t>(1));
    CHECK_TRUE(completions[0].op == MessageOp::Atomic);
    CHECK_EQ(completions[0].atomic_result, 10u);

    const std::vector<ibrc::Packet> ack_acks = a.poll(0);
    CHECK_EQ(ack_acks.size(), static_cast<std::size_t>(1));
    qp_test::deliver(ack_acks, b, 0);

    CHECK(memory.store_u64(0, 99));
    b.receive(requests[0], 0);
    CHECK(memory.load_u64(0, &value));
    CHECK_EQ(value, 99u);
    const std::vector<ibrc::Packet> replayed = b.poll(0);
    CHECK_EQ(replayed.size(), static_cast<std::size_t>(1));
    CHECK_EQ(replayed[0].bth.opcode, ibrc::kOpAtomicAck);
    CHECK_EQ(replayed[0].bth.psn, acks[0].bth.psn);
    CHECK_EQ(ibrc::detail::load_be64(replayed[0].payload.data()), 10u);

    a.receive(replayed[0], 0);
    CHECK_EQ(a.take_send_completions().size(), static_cast<std::size_t>(0));
    CHECK(memory.load_u64(0, &value));
    CHECK_EQ(value, 99u);
}

TEST_CASE(qp_atomic_compare_swap) {
    ibrc::MemoryRegion memory(32, 0x33u);
    CHECK(memory.store_u64(8, 10));
    RcQp a(qp_test::make_config(1, 2, 8, 0));
    RcQp b(qp_test::make_config(2, 1, 8, 0), &memory);
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(a.post_send(WorkRequest::make_atomic_compare_swap(
        2, 8, 0x33u, 10, 77)));
    qp_test::pump(a, b, 0);

    std::uint64_t value = 0;
    CHECK(memory.load_u64(8, &value));
    CHECK_EQ(value, 77u);
    const std::vector<ibrc::SendCompletion> completions =
        a.take_send_completions();
    CHECK_EQ(completions.size(), static_cast<std::size_t>(1));
    CHECK_EQ(completions[0].atomic_result, 10u);
}

TEST_CASE(qp_read_resource_exhaustion_uses_rnr_and_resumes) {
    ibrc::MemoryRegion memory(32, 0x77u);
    fill_pattern(memory);
    RcQp a(qp_test::make_config(1, 2, 4, 0));
    ibrc::QpConfig b_config = qp_test::make_config(2, 1, 4, 0);
    b_config.max_read_jobs = 1;
    RcQp b(b_config, &memory);
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(a.post_send(WorkRequest::make_read(1, 0, 0x77u, 10)));
    CHECK(a.post_send(WorkRequest::make_read(2, 16, 0x77u, 6)));

    const std::vector<ibrc::Packet> requests = a.poll(0);
    CHECK_EQ(requests.size(), static_cast<std::size_t>(2));
    qp_test::deliver(requests, b, 0);
    const std::vector<ibrc::Packet> first_batch = b.poll(0);
    CHECK_EQ(first_batch.size(), static_cast<std::size_t>(4));
    CHECK_TRUE(first_batch[0].aeth.is_rnr());
    CHECK_EQ(first_batch[0].bth.psn, 1u);

    qp_test::deliver(first_batch, a, 0);
    CHECK_EQ(a.rnr_retry_count(), 1u);
    CHECK_EQ(a.take_send_completions().size(), static_cast<std::size_t>(1));
    CHECK(b.read_inflight() == 1u);

    const std::vector<ibrc::Packet> resume = a.poll(10);
    CHECK_EQ(resume.size(), static_cast<std::size_t>(2));
    CHECK_TRUE(resume[0].aeth.is_ack());
    CHECK_TRUE(ibrc::opcode_family(resume[1].bth.opcode) ==
               ibrc::MessageFamily::ReadRequest);
    CHECK_EQ(resume[1].bth.psn, 1u);
    qp_test::deliver(resume, b, 10);
    CHECK_EQ(b.read_inflight(), 1u);

    const std::vector<ibrc::Packet> second_batch = b.poll(10);
    CHECK_EQ(second_batch.size(), static_cast<std::size_t>(2));
    qp_test::deliver(second_batch, a, 10);
    const std::vector<ibrc::SendCompletion> completions =
        a.take_send_completions();
    CHECK_EQ(completions.size(), static_cast<std::size_t>(1));
    CHECK(completions[0].result == slice(memory, 16, 6));
    CHECK_EQ(a.retry_count(), 0u);
}

TEST_CASE(qp_rkey_mismatch_naks_and_errors_sender) {
    ibrc::MemoryRegion memory(32, 0x33u);
    CHECK(memory.store_u64(0, 1));
    RcQp a(qp_test::make_config(1, 2, 8, 0));
    RcQp b(qp_test::make_config(2, 1, 8, 0), &memory);
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(a.post_send(
        WorkRequest::make_atomic_fetch_add(1, 0, 0x44u, 5)));
    const std::vector<ibrc::Packet> requests = a.poll(0);
    CHECK_EQ(requests.size(), static_cast<std::size_t>(1));
    b.receive(requests[0], 0);
    const std::vector<ibrc::Packet> naks = b.poll(0);
    CHECK_EQ(naks.size(), static_cast<std::size_t>(1));
    CHECK_TRUE(naks[0].aeth.is_nak());
    CHECK_TRUE(naks[0].aeth.nak_code() == ibrc::NakCode::RemoteAccessError);

    a.receive(naks[0], 0);
    CHECK_TRUE(a.state() == ibrc::QpState::Error);
    CHECK_TRUE(a.error() == ibrc::QpErrorCode::RemoteAccess);
    const std::vector<ibrc::SendCompletion> completions =
        a.take_send_completions();
    CHECK_EQ(completions.size(), static_cast<std::size_t>(1));
    CHECK(!completions[0].success);
    CHECK_TRUE(completions[0].error == ibrc::QpErrorCode::RemoteAccess);
    std::uint64_t value = 0;
    CHECK(memory.load_u64(0, &value));
    CHECK_EQ(value, 1u);
}

TEST_CASE(qp_duplex_send_and_read_share_responder_psn_stream) {
    ibrc::MemoryRegion memory(32, 0x22u);
    fill_pattern(memory);
    RcQp a(qp_test::make_config(1, 2, 4, 0));
    RcQp b(qp_test::make_config(2, 1, 4, 0), &memory);
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(a.post_recv(1, 32));
    const std::vector<std::uint8_t> b_payload = {0x90, 0x91, 0x92,
                                                  0x93, 0x94};
    CHECK(b.post_send(WorkRequest::make_send(2, b_payload)));
    CHECK(a.post_send(WorkRequest::make_read(3, 8, 0x22u, 6)));

    const std::vector<ibrc::Packet> read_request = a.poll(0);
    CHECK_EQ(read_request.size(), static_cast<std::size_t>(1));
    qp_test::deliver(read_request, b, 0);

    const std::vector<ibrc::Packet> b_out = b.poll(0);
    CHECK_EQ(b_out.size(), static_cast<std::size_t>(4));
    CHECK_EQ(b_out[0].bth.psn, 0u);
    CHECK_EQ(b_out[1].bth.psn, 1u);
    CHECK_EQ(b_out[2].bth.psn, 2u);
    CHECK_EQ(b_out[3].bth.psn, 3u);
    qp_test::deliver(b_out, a, 0);

    const std::vector<ibrc::RecvCompletion> recvs =
        a.take_recv_completions();
    CHECK_EQ(recvs.size(), static_cast<std::size_t>(1));
    CHECK(recvs[0].data == b_payload);
    const std::vector<ibrc::SendCompletion> reads =
        a.take_send_completions();
    CHECK_EQ(reads.size(), static_cast<std::size_t>(1));
    CHECK(reads[0].result == slice(memory, 8, 6));

    const std::vector<ibrc::Packet> acks = a.poll(0);
    CHECK_EQ(acks.size(), static_cast<std::size_t>(2));
    qp_test::deliver(acks, b, 0);
    CHECK_EQ(b.take_send_completions().size(), static_cast<std::size_t>(1));
    CHECK_EQ(b.read_inflight(), 0u);
    CHECK_EQ(a.retry_count(), 0u);
    CHECK_EQ(b.retry_count(), 0u);
}

TEST_CASE(qp_read_response_drains_with_small_responder_window) {
    ibrc::MemoryRegion memory(32, 0x66u);
    fill_pattern(memory);
    RcQp a(qp_test::make_config(1, 2, 4, 0));
    ibrc::QpConfig b_config = qp_test::make_config(2, 1, 4, 0, 1);
    RcQp b(b_config, &memory);
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(a.post_send(WorkRequest::make_read(1, 0, 0x66u, 20)));
    qp_test::pump(a, b, 0, 64);
    const std::vector<ibrc::SendCompletion> completions =
        a.take_send_completions();
    CHECK_EQ(completions.size(), static_cast<std::size_t>(1));
    CHECK(completions[0].result == slice(memory, 0, 20));
    CHECK_EQ(b.read_inflight(), 0u);
    CHECK_EQ(a.retry_count(), 0u);
    CHECK_EQ(b.retry_count(), 0u);
}

TEST_CASE(qp_zero_read_jobs_forces_rnr) {
    ibrc::MemoryRegion memory(32, 0x12u);
    RcQp a(qp_test::make_config(1, 2, 4, 0));
    ibrc::QpConfig b_config = qp_test::make_config(2, 1, 4, 0);
    b_config.max_read_jobs = 0;
    RcQp b(b_config, &memory);
    qp_test::bring_up(a);
    qp_test::bring_up(b);
    CHECK(a.post_send(WorkRequest::make_read(1, 0, 0x12u, 8)));
    const std::vector<ibrc::Packet> requests = a.poll(0);
    CHECK_EQ(requests.size(), static_cast<std::size_t>(1));
    b.receive(requests[0], 0);
    const std::vector<ibrc::Packet> rnrs = b.poll(0);
    CHECK_EQ(rnrs.size(), static_cast<std::size_t>(1));
    CHECK_TRUE(rnrs[0].aeth.is_rnr());
    a.receive(rnrs[0], 0);
    CHECK_EQ(a.rnr_retry_count(), 1u);
    CHECK_EQ(a.retry_count(), 0u);
    CHECK_EQ(b.read_inflight(), 0u);
}
