#include "uringcore/ring.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <vector>

namespace {

using namespace uringcore;

int g_failures = 0;

#define CHECK(condition)                                                      \
    do {                                                                      \
        if (!(condition)) {                                                   \
            std::cerr << __FILE__ << ':' << __LINE__                          \
                      << ": CHECK failed: " #condition << '\n';               \
            ++g_failures;                                                     \
        }                                                                     \
    } while (false)

RingConfig make_config(uint32_t sq_entries, uint32_t cq_entries) {
    RingConfig config;
    config.sq_entries = sq_entries;
    config.cq_entries = cq_entries;
    return config;
}

struct Fixture {
    ManualBackend backend;
    Ring ring;

    explicit Fixture(RingConfig config)
        : backend(), ring(config, &backend) {}
};

std::vector<CQE> take_all(Ring& ring) {
    std::vector<CQE> result;
    while (const CQE* cqe = ring.peek_cqe()) {
        result.push_back(*cqe);
        (void)ring.cqe_seen();
    }
    return result;
}

std::size_t count_user_data(const std::vector<CQE>& cqes, uint64_t user_data) {
    std::size_t count = 0;
    for (const CQE& cqe : cqes) {
        if (cqe.user_data == user_data) {
            ++count;
        }
    }
    return count;
}

int32_t result_of(const std::vector<CQE>& cqes, uint64_t user_data) {
    for (const CQE& cqe : cqes) {
        if (cqe.user_data == user_data) {
            return cqe.res;
        }
    }
    return 1;
}

SQE data_sqe(uint32_t user_data, uint32_t len, uint8_t flags) {
    SQE sqe;
    sqe.opcode = IORING_OP_READ;
    sqe.user_data = user_data;
    sqe.len = len;
    sqe.flags = flags;
    sqe.buf_index = 0;
    sqe.fd = 1;
    return sqe;
}

SQE nop_sqe(uint32_t user_data, uint8_t flags) {
    SQE sqe;
    sqe.opcode = IORING_OP_NOP;
    sqe.user_data = user_data;
    sqe.flags = flags;
    return sqe;
}

SQE linked_timeout_sqe(uint32_t user_data, uint32_t timeout_ms, uint8_t flags) {
    SQE sqe;
    sqe.opcode = IORING_OP_LINK_TIMEOUT;
    sqe.user_data = user_data;
    sqe.timeout_ms = timeout_ms;
    sqe.flags = flags;
    return sqe;
}

SQE cancel_sqe(uint32_t user_data, uint64_t target) {
    SQE sqe;
    sqe.opcode = IORING_OP_ASYNC_CANCEL;
    sqe.user_data = user_data;
    sqe.cancel_user_data = target;
    return sqe;
}

void test_soft_link_short_read_cascade() {
    Fixture fixture(make_config(8, 16));
    uint8_t storage[16]{};
    CHECK(fixture.ring.register_buffers({FixedBuffer{storage, sizeof(storage)}}) ==
          0);

    CHECK(fixture.ring.push_sqe(data_sqe(1, 8, IOSQE_IO_LINK)));
    CHECK(fixture.ring.push_sqe(data_sqe(2, 8, IOSQE_IO_LINK)));
    CHECK(fixture.ring.push_sqe(nop_sqe(3, 0)));
    CHECK(fixture.ring.push_sqe(nop_sqe(4, 0)));
    CHECK(fixture.ring.submit() == 4);

    CHECK(fixture.backend.pending_count() == 1);
    CHECK(fixture.backend.complete_user_data(1, 4));
    CHECK(fixture.backend.pending_count() == 0);

    const std::vector<CQE> cqes = take_all(fixture.ring);
    CHECK(cqes.size() == 4);
    CHECK(count_user_data(cqes, 1) == 1);
    CHECK(count_user_data(cqes, 2) == 1);
    CHECK(count_user_data(cqes, 3) == 1);
    CHECK(count_user_data(cqes, 4) == 1);
    CHECK(result_of(cqes, 1) == 4);
    CHECK(result_of(cqes, 2) == errors::kCanceled);
    CHECK(result_of(cqes, 3) == errors::kCanceled);
    CHECK(result_of(cqes, 4) == 0);
}

void test_hard_link_continues_after_error_and_short_read() {
    {
        Fixture fixture(make_config(8, 16));
        uint8_t storage[16]{};
        CHECK(fixture.ring.register_buffers(
                  {FixedBuffer{storage, sizeof(storage)}}) == 0);

        CHECK(fixture.ring.push_sqe(
            data_sqe(1, 8, static_cast<uint8_t>(IOSQE_IO_LINK |
                                                IOSQE_IO_HARDLINK))));
        CHECK(fixture.ring.push_sqe(data_sqe(2, 8, 0)));
        CHECK(fixture.ring.submit() == 2);
        CHECK(fixture.backend.pending_count() == 1);

        CHECK(fixture.backend.complete_user_data(1, errors::kIo));
        CHECK(fixture.backend.pending_count() == 1);
        CHECK(fixture.backend.complete_user_data(2, 8));

        const std::vector<CQE> cqes = take_all(fixture.ring);
        CHECK(cqes.size() == 2);
        CHECK(result_of(cqes, 1) == errors::kIo);
        CHECK(result_of(cqes, 2) == 8);
    }

    {
        Fixture fixture(make_config(8, 16));
        uint8_t storage[16]{};
        CHECK(fixture.ring.register_buffers(
                  {FixedBuffer{storage, sizeof(storage)}}) == 0);

        CHECK(fixture.ring.push_sqe(
            data_sqe(1, 8, static_cast<uint8_t>(IOSQE_IO_LINK |
                                                IOSQE_IO_HARDLINK))));
        CHECK(fixture.ring.push_sqe(data_sqe(2, 8, 0)));
        CHECK(fixture.ring.submit() == 2);
        CHECK(fixture.backend.complete_user_data(1, 3));
        CHECK(fixture.backend.complete_user_data(2, 8));

        const std::vector<CQE> cqes = take_all(fixture.ring);
        CHECK(cqes.size() == 2);
        CHECK(result_of(cqes, 1) == 3);
        CHECK(result_of(cqes, 2) == 8);
    }
}

void test_mixed_link_flags() {
    {
        Fixture fixture(make_config(8, 16));
        uint8_t storage[8]{};
        CHECK(fixture.ring.register_buffers(
                  {FixedBuffer{storage, sizeof(storage)}}) == 0);

        CHECK(fixture.ring.push_sqe(data_sqe(1, 8, IOSQE_IO_LINK)));
        CHECK(fixture.ring.push_sqe(
            nop_sqe(2, static_cast<uint8_t>(IOSQE_IO_LINK |
                                            IOSQE_IO_HARDLINK))));
        CHECK(fixture.ring.push_sqe(nop_sqe(3, 0)));
        CHECK(fixture.ring.submit() == 3);
        CHECK(fixture.backend.complete_user_data(1, errors::kIo));

        const std::vector<CQE> cqes = take_all(fixture.ring);
        CHECK(cqes.size() == 3);
        CHECK(result_of(cqes, 1) == errors::kIo);
        CHECK(result_of(cqes, 2) == errors::kCanceled);
        CHECK(result_of(cqes, 3) == errors::kCanceled);
    }

    {
        Fixture fixture(make_config(8, 16));
        uint8_t storage[8]{};
        CHECK(fixture.ring.register_buffers(
                  {FixedBuffer{storage, sizeof(storage)}}) == 0);

        CHECK(fixture.ring.push_sqe(
            data_sqe(1, 8, static_cast<uint8_t>(IOSQE_IO_LINK |
                                                IOSQE_IO_HARDLINK))));
        CHECK(fixture.ring.push_sqe(data_sqe(2, 8, IOSQE_IO_LINK)));
        CHECK(fixture.ring.push_sqe(nop_sqe(3, 0)));
        CHECK(fixture.ring.submit() == 3);

        CHECK(fixture.backend.complete_user_data(1, errors::kIo));
        CHECK(fixture.backend.pending_count() == 1);
        CHECK(fixture.backend.complete_user_data(2, errors::kIo));

        const std::vector<CQE> cqes = take_all(fixture.ring);
        CHECK(cqes.size() == 3);
        CHECK(result_of(cqes, 1) == errors::kIo);
        CHECK(result_of(cqes, 2) == errors::kIo);
        CHECK(result_of(cqes, 3) == errors::kCanceled);
    }

    {
        Fixture fixture(make_config(8, 16));
        uint8_t storage[8]{};
        CHECK(fixture.ring.register_buffers(
                  {FixedBuffer{storage, sizeof(storage)}}) == 0);

        CHECK(fixture.ring.push_sqe(data_sqe(1, 8, IOSQE_IO_LINK)));
        CHECK(fixture.ring.push_sqe(
            data_sqe(2, 8, static_cast<uint8_t>(IOSQE_IO_LINK |
                                                IOSQE_IO_HARDLINK))));
        CHECK(fixture.ring.push_sqe(nop_sqe(3, 0)));
        CHECK(fixture.ring.submit() == 3);

        CHECK(fixture.backend.complete_user_data(1, 8));
        CHECK(fixture.backend.pending_count() == 1);
        CHECK(fixture.backend.complete_user_data(2, errors::kIo));

        const std::vector<CQE> cqes = take_all(fixture.ring);
        CHECK(cqes.size() == 3);
        CHECK(result_of(cqes, 1) == 8);
        CHECK(result_of(cqes, 2) == errors::kIo);
        CHECK(result_of(cqes, 3) == 0);
    }
}

void test_drain_global_barrier() {
    Fixture fixture(make_config(8, 16));
    uint8_t storage[8]{};
    CHECK(fixture.ring.register_buffers({FixedBuffer{storage, sizeof(storage)}}) ==
          0);

    CHECK(fixture.ring.push_sqe(data_sqe(1, 8, 0)));
    CHECK(fixture.ring.push_sqe(
        nop_sqe(2, static_cast<uint8_t>(IOSQE_IO_DRAIN | IOSQE_IO_LINK))));
    CHECK(fixture.ring.push_sqe(nop_sqe(3, 0)));
    CHECK(fixture.ring.push_sqe(nop_sqe(4, 0)));
    CHECK(fixture.ring.submit() == 4);

    CHECK(fixture.backend.pending_count() == 1);
    CHECK(fixture.ring.cq_total_ready() == 0);
    CHECK(fixture.ring.peek_cqe() == nullptr);

    CHECK(fixture.backend.complete_user_data(1, 8));
    const std::vector<CQE> cqes = take_all(fixture.ring);
    CHECK(cqes.size() == 4);
    CHECK(result_of(cqes, 1) == 8);
    CHECK(result_of(cqes, 2) == 0);
    CHECK(result_of(cqes, 3) == 0);
    CHECK(result_of(cqes, 4) == 0);
}

void test_drain_read_holds_later_requests() {
    Fixture fixture(make_config(8, 16));
    uint8_t storage[8]{};
    CHECK(fixture.ring.register_buffers({FixedBuffer{storage, sizeof(storage)}}) ==
          0);

    CHECK(fixture.ring.push_sqe(data_sqe(1, 8, IOSQE_IO_DRAIN)));
    CHECK(fixture.ring.push_sqe(nop_sqe(2, 0)));
    CHECK(fixture.ring.submit() == 2);

    CHECK(fixture.backend.pending_count() == 1);
    CHECK(fixture.ring.cq_total_ready() == 0);

    CHECK(fixture.backend.complete_user_data(1, 8));
    const std::vector<CQE> cqes = take_all(fixture.ring);
    CHECK(cqes.size() == 2);
    CHECK(result_of(cqes, 1) == 8);
    CHECK(result_of(cqes, 2) == 0);
}


void test_late_linked_successor() {
    {
        Fixture fixture(make_config(8, 16));
        uint8_t storage[8]{};
        CHECK(fixture.ring.register_buffers(
                  {FixedBuffer{storage, sizeof(storage)}}) == 0);

        CHECK(fixture.ring.push_sqe(data_sqe(1, 8, IOSQE_IO_LINK)));
        CHECK(fixture.ring.submit() == 1);
        CHECK(fixture.backend.complete_user_data(1, 8));

        CHECK(fixture.ring.push_sqe(nop_sqe(2, 0)));
        CHECK(fixture.ring.submit() == 1);

        const std::vector<CQE> cqes = take_all(fixture.ring);
        CHECK(cqes.size() == 2);
        CHECK(result_of(cqes, 1) == 8);
        CHECK(result_of(cqes, 2) == 0);
    }

    {
        Fixture fixture(make_config(8, 16));
        uint8_t storage[8]{};
        CHECK(fixture.ring.register_buffers(
                  {FixedBuffer{storage, sizeof(storage)}}) == 0);

        CHECK(fixture.ring.push_sqe(data_sqe(1, 8, IOSQE_IO_LINK)));
        CHECK(fixture.ring.submit() == 1);
        CHECK(fixture.backend.complete_user_data(1, errors::kIo));

        CHECK(fixture.ring.push_sqe(nop_sqe(2, 0)));
        CHECK(fixture.ring.submit() == 1);

        const std::vector<CQE> cqes = take_all(fixture.ring);
        CHECK(cqes.size() == 2);
        CHECK(result_of(cqes, 1) == errors::kIo);
        CHECK(result_of(cqes, 2) == errors::kCanceled);
    }
}

void test_link_timeout_early_completion() {
    Fixture fixture(make_config(8, 16));
    uint8_t storage[8]{};
    CHECK(fixture.ring.register_buffers({FixedBuffer{storage, sizeof(storage)}}) ==
          0);

    CHECK(fixture.ring.push_sqe(data_sqe(1, 8, IOSQE_IO_LINK)));
    CHECK(fixture.ring.push_sqe(linked_timeout_sqe(2, 100, 0)));
    CHECK(fixture.ring.submit() == 2);

    fixture.ring.advance_time(50);
    CHECK(fixture.backend.complete_user_data(1, 8));

    const std::vector<CQE> cqes = take_all(fixture.ring);
    CHECK(cqes.size() == 2);
    CHECK(result_of(cqes, 1) == 8);
    CHECK(result_of(cqes, 2) == errors::kCanceled);

    fixture.ring.advance_time(1000);
    CHECK(take_all(fixture.ring).empty());
}

void test_link_timeout_expiry_cancels_target() {
    Fixture fixture(make_config(8, 16));
    uint8_t storage[8]{};
    CHECK(fixture.ring.register_buffers({FixedBuffer{storage, sizeof(storage)}}) ==
          0);

    CHECK(fixture.ring.push_sqe(data_sqe(1, 8, IOSQE_IO_LINK)));
    CHECK(fixture.ring.push_sqe(linked_timeout_sqe(2, 100, 0)));
    CHECK(fixture.ring.submit() == 2);
    CHECK(fixture.backend.pending_count() == 1);

    fixture.ring.advance_time(99);
    CHECK(take_all(fixture.ring).empty());
    fixture.ring.advance_time(1);
    CHECK(fixture.backend.pending_count() == 0);

    const std::vector<CQE> cqes = take_all(fixture.ring);
    CHECK(cqes.size() == 2);
    CHECK(result_of(cqes, 1) == errors::kCanceled);
    CHECK(result_of(cqes, 2) == errors::kTimedOut);

    fixture.ring.advance_time(1000);
    CHECK(take_all(fixture.ring).empty());
}

void test_link_timeout_hard_link_continues() {
    Fixture fixture(make_config(8, 16));
    uint8_t storage[8]{};
    CHECK(fixture.ring.register_buffers({FixedBuffer{storage, sizeof(storage)}}) ==
          0);

    CHECK(fixture.ring.push_sqe(data_sqe(1, 8, IOSQE_IO_LINK)));
    CHECK(fixture.ring.push_sqe(linked_timeout_sqe(
        2, 10, static_cast<uint8_t>(IOSQE_IO_LINK | IOSQE_IO_HARDLINK))));
    CHECK(fixture.ring.push_sqe(nop_sqe(3, 0)));
    CHECK(fixture.ring.submit() == 3);

    fixture.ring.advance_time(10);
    const std::vector<CQE> cqes = take_all(fixture.ring);
    CHECK(cqes.size() == 3);
    CHECK(result_of(cqes, 1) == errors::kCanceled);
    CHECK(result_of(cqes, 2) == errors::kTimedOut);
    CHECK(result_of(cqes, 3) == 0);
}

void test_link_timeout_cascades_soft_chain() {
    Fixture fixture(make_config(8, 16));
    uint8_t storage[8]{};
    CHECK(fixture.ring.register_buffers({FixedBuffer{storage, sizeof(storage)}}) ==
          0);

    CHECK(fixture.ring.push_sqe(data_sqe(1, 8, IOSQE_IO_LINK)));
    CHECK(fixture.ring.push_sqe(linked_timeout_sqe(2, 25, IOSQE_IO_LINK)));
    CHECK(fixture.ring.push_sqe(data_sqe(3, 8, 0)));
    CHECK(fixture.ring.submit() == 3);

    fixture.ring.advance_time(25);
    const std::vector<CQE> cqes = take_all(fixture.ring);
    CHECK(cqes.size() == 3);
    CHECK(result_of(cqes, 1) == errors::kCanceled);
    CHECK(result_of(cqes, 2) == errors::kTimedOut);
    CHECK(result_of(cqes, 3) == errors::kCanceled);
    CHECK(fixture.backend.pending_count() == 0);
}

void test_async_cancel_armed_timeout() {
    Fixture fixture(make_config(8, 16));
    uint8_t storage[8]{};
    CHECK(fixture.ring.register_buffers({FixedBuffer{storage, sizeof(storage)}}) ==
          0);

    CHECK(fixture.ring.push_sqe(data_sqe(1, 8, IOSQE_IO_LINK)));
    CHECK(fixture.ring.push_sqe(linked_timeout_sqe(2, 100, 0)));
    CHECK(fixture.ring.push_sqe(cancel_sqe(3, 2)));
    CHECK(fixture.ring.submit() == 3);

    fixture.ring.advance_time(1000);
    const std::vector<CQE> cqes = take_all(fixture.ring);
    CHECK(cqes.size() == 2);
    CHECK(result_of(cqes, 2) == errors::kCanceled);
    CHECK(result_of(cqes, 3) == 0);
    CHECK(fixture.backend.pending_count() == 1);

    CHECK(fixture.backend.complete_user_data(1, 8));
    const std::vector<CQE> final_cqes = take_all(fixture.ring);
    CHECK(final_cqes.size() == 1);
    CHECK(result_of(final_cqes, 1) == 8);
}

void test_fixed_buffer_bounds() {
    Fixture fixture(make_config(8, 16));
    uint8_t storage[32]{};
    CHECK(fixture.ring.register_buffers({FixedBuffer{storage, sizeof(storage)}}) ==
          0);
    CHECK(fixture.ring.register_buffers({FixedBuffer{nullptr, 8}}) ==
          errors::kInvalid);
    CHECK(fixture.ring.register_buffers({FixedBuffer{storage, sizeof(storage)}}) ==
          0);

    SQE valid = data_sqe(1, 32, 0);
    CHECK(fixture.ring.push_sqe(valid));

    SQE over_end = data_sqe(2, 32, 0);
    over_end.buf_offset = 1;
    CHECK(fixture.ring.push_sqe(over_end));

    SQE bad_index = data_sqe(3, 1, 0);
    bad_index.buf_index = 1;
    CHECK(fixture.ring.push_sqe(bad_index));

    SQE after_end = data_sqe(4, 1, 0);
    after_end.buf_offset = 32;
    CHECK(fixture.ring.push_sqe(after_end));

    SQE zero_at_end = data_sqe(5, 0, 0);
    zero_at_end.buf_offset = 32;
    CHECK(fixture.ring.push_sqe(zero_at_end));

    CHECK(fixture.ring.submit() == 5);
    CHECK(fixture.backend.pending_count() == 2);
    CHECK(fixture.backend.complete_user_data(1, 32));
    CHECK(fixture.backend.complete_user_data(5, 0));

    const std::vector<CQE> cqes = take_all(fixture.ring);
    CHECK(cqes.size() == 5);
    CHECK(result_of(cqes, 1) == 32);
    CHECK(result_of(cqes, 2) == errors::kFault);
    CHECK(result_of(cqes, 3) == errors::kFault);
    CHECK(result_of(cqes, 4) == errors::kFault);
    CHECK(result_of(cqes, 5) == 0);
}

void test_async_cancel_waiting_and_in_flight() {
    {
        Fixture fixture(make_config(8, 16));
        uint8_t storage[8]{};
        CHECK(fixture.ring.register_buffers(
                  {FixedBuffer{storage, sizeof(storage)}}) == 0);

        CHECK(fixture.ring.push_sqe(data_sqe(1, 8, IOSQE_IO_LINK)));
        CHECK(fixture.ring.push_sqe(data_sqe(2, 8, 0)));
        CHECK(fixture.ring.push_sqe(cancel_sqe(3, 2)));
        CHECK(fixture.ring.submit() == 3);

        CHECK(fixture.backend.pending_count() == 1);
        std::vector<CQE> cqes = take_all(fixture.ring);
        CHECK(cqes.size() == 2);
        CHECK(result_of(cqes, 2) == errors::kCanceled);
        CHECK(result_of(cqes, 3) == 0);

        CHECK(fixture.backend.complete_user_data(1, 8));
        cqes = take_all(fixture.ring);
        CHECK(cqes.size() == 1);
        CHECK(result_of(cqes, 1) == 8);
    }

    {
        Fixture fixture(make_config(8, 16));
        uint8_t storage[8]{};
        CHECK(fixture.ring.register_buffers(
                  {FixedBuffer{storage, sizeof(storage)}}) == 0);

        CHECK(fixture.ring.push_sqe(data_sqe(1, 8, 0)));
        CHECK(fixture.ring.push_sqe(cancel_sqe(2, 1)));
        CHECK(fixture.ring.submit() == 2);
        CHECK(fixture.backend.pending_count() == 0);

        const std::vector<CQE> cqes = take_all(fixture.ring);
        CHECK(cqes.size() == 2);
        CHECK(result_of(cqes, 1) == errors::kCanceled);
        CHECK(result_of(cqes, 2) == 0);
    }
}

void test_async_cancel_completed_and_missing() {
    Fixture fixture(make_config(8, 16));
    CHECK(fixture.ring.push_sqe(nop_sqe(1, 0)));
    CHECK(fixture.ring.push_sqe(cancel_sqe(2, 1)));
    CHECK(fixture.ring.push_sqe(cancel_sqe(3, 999)));
    CHECK(fixture.ring.submit() == 3);

    const std::vector<CQE> cqes = take_all(fixture.ring);
    CHECK(cqes.size() == 3);
    CHECK(result_of(cqes, 1) == 0);
    CHECK(result_of(cqes, 2) == errors::kAlready);
    CHECK(result_of(cqes, 3) == errors::kNoEntry);
}

void test_cq_overflow_drains_in_order() {
    Fixture fixture(make_config(8, 2));
    uint8_t storage[8]{};
    CHECK(fixture.ring.register_buffers({FixedBuffer{storage, sizeof(storage)}}) ==
          0);

    for (uint32_t user_data = 1; user_data <= 5; ++user_data) {
        CHECK(fixture.ring.push_sqe(data_sqe(user_data, 1, 0)));
    }
    CHECK(fixture.ring.submit() == 5);
    CHECK(fixture.backend.pending_count() == 5);

    for (uint32_t user_data = 1; user_data <= 5; ++user_data) {
        CHECK(fixture.backend.complete_user_data(user_data, 1));
    }

    CHECK(fixture.ring.cq_ready_count() == 2);
    CHECK(fixture.ring.overflow_count() == 3);
    CHECK(fixture.ring.cq_total_ready() == 5);
    CHECK((fixture.ring.sq_flags() & IORING_SQ_CQ_OVERFLOW) != 0u);

    const CQE* first = fixture.ring.peek_cqe();
    CHECK(first != nullptr);
    CHECK(first != nullptr && first->user_data == 1);
    CHECK(fixture.ring.cqe_seen(first));

    CHECK(fixture.ring.cq_ready_count() == 2);
    CHECK(fixture.ring.overflow_count() == 2);
    const CQE* second = fixture.ring.peek_cqe();
    CHECK(second != nullptr && second->user_data == 2);

    const std::vector<CQE> rest = take_all(fixture.ring);
    CHECK(rest.size() == 4);
    CHECK(rest[0].user_data == 2);
    CHECK(rest[1].user_data == 3);
    CHECK(rest[2].user_data == 4);
    CHECK(rest[3].user_data == 5);
    CHECK(fixture.ring.overflow_count() == 0);
    CHECK((fixture.ring.sq_flags() & IORING_SQ_CQ_OVERFLOW) == 0u);
}

void test_overflow_cancel_stress_exactly_once() {
    Fixture fixture(make_config(128, 8));
    uint8_t storage[8]{};
    CHECK(fixture.ring.register_buffers({FixedBuffer{storage, sizeof(storage)}}) ==
          0);

    for (uint32_t user_data = 1; user_data <= 60; ++user_data) {
        CHECK(fixture.ring.push_sqe(data_sqe(user_data, 1, 0)));
    }
    for (uint32_t offset = 0; offset < 10; ++offset) {
        CHECK(fixture.ring.push_sqe(
            cancel_sqe(1001u + offset, static_cast<uint64_t>(offset) + 1u)));
    }
    CHECK(fixture.ring.submit() == 70);
    CHECK(fixture.backend.pending_count() == 50);

    for (uint32_t user_data = 11; user_data <= 60; ++user_data) {
        CHECK(fixture.backend.complete_user_data(user_data, 1));
    }

    CHECK(fixture.ring.cq_total_ready() == 70);
    CHECK((fixture.ring.sq_flags() & IORING_SQ_CQ_OVERFLOW) != 0u);
    const std::vector<CQE> cqes = take_all(fixture.ring);
    CHECK(cqes.size() == 70);
    CHECK(fixture.ring.overflow_count() == 0);
    CHECK((fixture.ring.sq_flags() & IORING_SQ_CQ_OVERFLOW) == 0u);

    for (uint64_t user_data = 1; user_data <= 60; ++user_data) {
        CHECK(count_user_data(cqes, user_data) == 1);
        const int32_t expected =
            user_data <= 10 ? errors::kCanceled : 1;
        CHECK(result_of(cqes, user_data) == expected);
    }
    for (uint64_t user_data = 1001; user_data <= 1010; ++user_data) {
        CHECK(count_user_data(cqes, user_data) == 1);
        CHECK(result_of(cqes, user_data) == 0);
    }
}

void test_uint32_ring_wrap_and_full_detection() {
    RingConfig config = make_config(8, 4);
    const uint32_t near_max = std::numeric_limits<uint32_t>::max();
    config.initial_sq_head = near_max - 2u;
    config.initial_sq_tail = near_max - 2u;
    config.initial_cq_head = near_max - 1u;
    config.initial_cq_tail = near_max - 1u;

    Fixture fixture(config);

    for (uint32_t i = 0; i < 8; ++i) {
        CHECK(fixture.ring.push_sqe(nop_sqe(i + 1u, 0)));
    }
    CHECK(fixture.ring.get_sqe() == nullptr);
    CHECK(fixture.ring.submit() == 8);
    CHECK(fixture.ring.sq_head() == 5u);
    CHECK(fixture.ring.sq_tail() == 5u);

    std::vector<CQE> cqes = take_all(fixture.ring);
    CHECK(cqes.size() == 8);
    for (std::size_t i = 0; i < cqes.size(); ++i) {
        CHECK(cqes[i].user_data == static_cast<uint64_t>(i) + 1u);
    }
    CHECK(fixture.ring.cq_head() == 6u);
    CHECK(fixture.ring.cq_tail() == 6u);

    for (uint32_t i = 0; i < 8; ++i) {
        CHECK(fixture.ring.push_sqe(nop_sqe(i + 101u, 0)));
    }
    CHECK(fixture.ring.get_sqe() == nullptr);
    CHECK(fixture.ring.submit() == 8);
    cqes = take_all(fixture.ring);
    CHECK(cqes.size() == 8);
    for (std::size_t i = 0; i < cqes.size(); ++i) {
        CHECK(cqes[i].user_data == static_cast<uint64_t>(i) + 101u);
    }
    CHECK(fixture.ring.sq_head() == 13u);
    CHECK(fixture.ring.cq_head() == 14u);
}

void test_exactly_one_cqe_per_sqe() {
    Fixture fixture(make_config(16, 4));
    uint8_t storage[16]{};
    CHECK(fixture.ring.register_buffers({FixedBuffer{storage, sizeof(storage)}}) ==
          0);

    CHECK(fixture.ring.push_sqe(data_sqe(1, 8, IOSQE_IO_LINK)));
    CHECK(fixture.ring.push_sqe(data_sqe(2, 8, IOSQE_IO_LINK)));
    CHECK(fixture.ring.push_sqe(linked_timeout_sqe(3, 5, 0)));
    CHECK(fixture.ring.submit() == 3);

    CHECK(fixture.backend.complete_user_data(1, errors::kIo));
    fixture.ring.advance_time(10);

    CHECK(fixture.ring.push_sqe(nop_sqe(4, IOSQE_IO_DRAIN)));
    CHECK(fixture.ring.push_sqe(cancel_sqe(5, 1)));
    CHECK(fixture.ring.push_sqe(nop_sqe(6, 0)));
    CHECK(fixture.ring.submit() == 3);

    const std::vector<CQE> cqes = take_all(fixture.ring);
    CHECK(cqes.size() == 6);
    for (uint64_t user_data = 1; user_data <= 6; ++user_data) {
        CHECK(count_user_data(cqes, user_data) == 1);
    }
    CHECK(result_of(cqes, 1) == errors::kIo);
    CHECK(result_of(cqes, 2) == errors::kCanceled);
    CHECK(result_of(cqes, 3) == errors::kCanceled);
    CHECK(result_of(cqes, 4) == 0);
    CHECK(result_of(cqes, 5) == errors::kAlready);
    CHECK(result_of(cqes, 6) == 0);
}

}  // namespace

int main() {
    test_soft_link_short_read_cascade();
    test_hard_link_continues_after_error_and_short_read();
    test_mixed_link_flags();
    test_drain_global_barrier();
    test_drain_read_holds_later_requests();
    test_late_linked_successor();
    test_link_timeout_early_completion();
    test_link_timeout_expiry_cancels_target();
    test_link_timeout_hard_link_continues();
    test_link_timeout_cascades_soft_chain();
    test_async_cancel_armed_timeout();
    test_fixed_buffer_bounds();
    test_async_cancel_waiting_and_in_flight();
    test_async_cancel_completed_and_missing();
    test_cq_overflow_drains_in_order();
    test_overflow_cancel_stress_exactly_once();
    test_uint32_ring_wrap_and_full_detection();
    test_exactly_one_cqe_per_sqe();

    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "all ring tests passed\n";
    return 0;
}
