#include "rdma_sim/rdma_sim.hpp"
#include "test_framework.hpp"

using namespace rdma_sim;

namespace {

struct Harness {
    AddressSpace as;
    MmuNotifier notifier;
    Device dev{as, notifier};
};

Wqe make_wqe(std::uint64_t id) {
    Wqe wqe;
    wqe.wr_id = id;
    wqe.sgl.push_back(Sge{0U, 16U, 1U});
    return wqe;
}

}  // namespace

TEST_CASE(srq_one_shot_low_watermark_event) {
    Harness h;
    auto srq_num = h.dev.create_srq(Srq::Config{8U, 3U});
    CHECK(srq_num.ok());
    Srq* srq = h.dev.get_srq(srq_num.value);
    CHECK_NE(srq, nullptr);

    for (std::uint32_t i = 0; i < 5U; ++i) {
        CHECK_EQ(srq->post_recv(make_wqe(i)), SimStatus::kSuccess);
    }
    CHECK_EQ(srq->available(), 5U);

    CHECK_EQ(srq->consume().value.wr_id, 0U);
    CHECK_EQ(srq->consume().value.wr_id, 1U);
    EventMsg event{};
    CHECK(!srq->poll_event(event));

    auto third = srq->consume();
    CHECK(third.ok());
    CHECK_EQ(srq->available(), 2U);
    CHECK(srq->poll_event(event));
    CHECK_EQ(event.type, SimEvent::kSrqLimitReached);
    CHECK_EQ(event.srq_num, srq_num.value);
    CHECK_EQ(srq->srq_limit(), 0U);

    // Draining further must not duplicate the event.
    CHECK(srq->consume().ok());
    CHECK(srq->consume().ok());
    CHECK(!srq->poll_event(event));
    CHECK_EQ(srq->consume().status, SimStatus::kNoResources);
}

TEST_CASE(srq_rearm_requires_modify_srq) {
    Harness h;
    auto srq_num = h.dev.create_srq(Srq::Config{8U, 3U});
    CHECK(srq_num.ok());
    Srq* srq = h.dev.get_srq(srq_num.value);
    for (std::uint32_t i = 0; i < 3U; ++i) {
        CHECK_EQ(srq->post_recv(make_wqe(i)), SimStatus::kSuccess);
    }
    CHECK(srq->consume().ok());
    EventMsg event{};
    CHECK(srq->poll_event(event));

    // Refilling without rearming must never retrigger.
    CHECK_EQ(srq->post_recv(make_wqe(100U)), SimStatus::kSuccess);
    CHECK(srq->consume().ok());
    CHECK(!srq->poll_event(event));

    // Rearm with a threshold above current availability: immediate event,
    // again exactly once and again auto-cleared.
    CHECK_EQ(srq->available(), 2U);
    CHECK_EQ(srq->modify_srq(3U), SimStatus::kSuccess);
    CHECK(srq->poll_event(event));
    CHECK_EQ(srq->srq_limit(), 0U);

    // Rearm above current fill: event only after crossing downward.
    for (std::uint32_t i = 0; i < 4U; ++i) {
        CHECK_EQ(srq->post_recv(make_wqe(200U + i)), SimStatus::kSuccess);
    }
    CHECK_EQ(srq->available(), 6U);
    CHECK_EQ(srq->modify_srq(5U), SimStatus::kSuccess);
    CHECK(!srq->poll_event(event));
    while (srq->available() >= 5U) {
        CHECK(srq->consume().ok());
    }
    CHECK(srq->poll_event(event));
    CHECK_EQ(srq->srq_limit(), 0U);
}

TEST_CASE(srq_limit_zero_never_fires) {
    Harness h;
    auto srq_num = h.dev.create_srq(Srq::Config{4U, 0U});
    CHECK(srq_num.ok());
    Srq* srq = h.dev.get_srq(srq_num.value);
    for (std::uint32_t i = 0; i < 4U; ++i) {
        CHECK_EQ(srq->post_recv(make_wqe(i)), SimStatus::kSuccess);
    }
    while (srq->available() > 0U) {
        CHECK(srq->consume().ok());
    }
    EventMsg event{};
    CHECK(!srq->poll_event(event));
}

TEST_CASE(srq_pool_capacity_enforced) {
    Harness h;
    auto srq_num = h.dev.create_srq(Srq::Config{2U, 0U});
    CHECK(srq_num.ok());
    Srq* srq = h.dev.get_srq(srq_num.value);
    CHECK_EQ(srq->post_recv(make_wqe(1U)), SimStatus::kSuccess);
    CHECK_EQ(srq->post_recv(make_wqe(2U)), SimStatus::kSuccess);
    CHECK_EQ(srq->post_recv(make_wqe(3U)), SimStatus::kNoResources);
}

TEST_CASE(srq_shared_across_multiple_qps) {
    Harness h;
    auto srq_num = h.dev.create_srq(Srq::Config{16U, 4U});
    CHECK(srq_num.ok());
    Srq* srq = h.dev.get_srq(srq_num.value);
    auto qp0 = h.dev.create_qp(srq_num.value);
    auto qp1 = h.dev.create_qp(srq_num.value);
    auto qp2 = h.dev.create_qp(srq_num.value);
    CHECK(qp0.ok() && qp1.ok() && qp2.ok());

    for (std::uint32_t i = 0; i < 6U; ++i) {
        CHECK_EQ(srq->post_recv(make_wqe(i)), SimStatus::kSuccess);
    }
    std::uint64_t expected = 0;
    std::uint32_t qps[3] = {qp0.value, qp1.value, qp2.value};
    for (std::uint32_t i = 0; i < 6U; ++i) {
        auto wqe = h.dev.qp_recv_consume(qps[i % 3U]);
        CHECK(wqe.ok());
        CHECK_EQ(wqe.value.wr_id, expected++);
    }

    // Six consumed from six posted, limit 4 crossed exactly once overall,
    // regardless of which QP drained the pool.
    EventMsg event{};
    CHECK(srq->poll_event(event));
    CHECK_EQ(event.type, SimEvent::kSrqLimitReached);
    CHECK(!srq->poll_event(event));
    CHECK_EQ(srq->srq_limit(), 0U);
}
