#include <chrono>
#include <vector>

#include "rdma_sim/rdma_sim.hpp"
#include "test_framework.hpp"

using namespace rdma_sim;

namespace {

struct Harness {
    AddressSpace as;
    MmuNotifier notifier;
    Device dev{as, notifier};
};

}  // namespace

TEST_CASE(advise_prefetch_explicit_populates_nic_table) {
    Harness h;
    std::uint64_t a = 0;
    CHECK_EQ(h.as.allocate(3U * kPageSize, a), SimStatus::kSuccess);
    auto mr = h.dev.register_mr(
        a, 3U * kPageSize,
        Access::kLocalWrite | Access::kRemoteRead, MrMode::kOdp);
    CHECK(mr.ok());
    CHECK_EQ(h.dev.nic_translation_count(), 0U);

    Device::AdviseRequest req;
    req.lkey = mr.value.lkey;
    req.addr = a;
    req.length = 3U * kPageSize;
    req.access = Access::kLocalWrite;
    req.flags = AdviseFlag::kPrefetch;
    CHECK_EQ(h.dev.advise_mr(req), SimStatus::kSuccess);
    CHECK_EQ(h.dev.nic_translation_count(), 3U);
    CHECK_EQ(h.dev.stats().page_faults, 3U);

    std::uint8_t buf[32] = {5};
    std::vector<Sge> sgl = {Sge{a + 40U, 32U, mr.value.lkey}};
    CHECK_EQ(h.dev.dma_write(sgl, buf), SimStatus::kSuccess);
    CHECK_EQ(h.dev.stats().page_faults, 3U);
}

TEST_CASE(advise_prefetch_async_drains_before_dma) {
    Harness h;
    std::uint64_t a = 0;
    CHECK_EQ(h.as.allocate(2U * kPageSize, a), SimStatus::kSuccess);
    auto mr = h.dev.register_mr(
        a, 2U * kPageSize,
        Access::kLocalWrite | Access::kRemoteRead, MrMode::kOdp);
    CHECK(mr.ok());

    Device::AdviseRequest req;
    req.lkey = mr.value.lkey;
    req.addr = a;
    req.length = 2U * kPageSize;
    req.access = Access::kRemoteRead;
    CHECK_EQ(h.dev.advise_mr_async(req), SimStatus::kSuccess);
    h.dev.drain_advise();
    CHECK_EQ(h.dev.nic_translation_count(), 2U);

    std::uint8_t buf[16] = {};
    std::vector<Sge> sgl = {Sge{a + kPageSize - 4U, 8U, mr.value.lkey}};
    CHECK_EQ(h.dev.dma_read(sgl, buf), SimStatus::kSuccess);
}

TEST_CASE(advise_prefetch_permission_and_range_checks) {
    Harness h;
    std::uint64_t a = 0;
    CHECK_EQ(h.as.allocate(2U * kPageSize, a), SimStatus::kSuccess);
    auto mr = h.dev.register_mr(a, 2U * kPageSize, Access::kRemoteRead,
                                MrMode::kOdp);
    CHECK(mr.ok());

    Device::AdviseRequest req;
    req.lkey = mr.value.lkey;
    req.addr = a;
    req.length = kPageSize;
    req.access = Access::kLocalWrite;
    CHECK_EQ(h.dev.advise_mr(req), SimStatus::kPermissionDenied);

    req.access = Access::kRemoteRead;
    req.addr = a + (2U * kPageSize);
    CHECK_EQ(h.dev.advise_mr(req), SimStatus::kOutOfRange);

    req.lkey = 0x77777777U;
    req.addr = a;
    CHECK_EQ(h.dev.advise_mr(req), SimStatus::kInvalidKey);

    req.lkey = mr.value.lkey;
    req.length = 17U;
    CHECK_EQ(h.dev.advise_mr(req), SimStatus::kInvalidArgument);
}

TEST_CASE(advise_implicit_prefetch_on_first_dma) {
    Harness h;
    std::uint64_t a = 0;
    CHECK_EQ(h.as.allocate(2U * kPageSize, a), SimStatus::kSuccess);
    auto mr = h.dev.register_mr(
        a, 2U * kPageSize,
        Access::kLocalWrite | Access::kRemoteRead, MrMode::kOdp);
    CHECK(mr.ok());

    CHECK_EQ(h.dev.stats().page_faults, 0U);
    std::uint8_t out[64] = {};
    for (std::uint8_t& b : out) {
        b = 3U;
    }
    std::vector<Sge> sgl = {Sge{a + kPageSize - 8U, 16U, mr.value.lkey}};
    CHECK_EQ(h.dev.dma_write(sgl, out), SimStatus::kSuccess);
    CHECK_EQ(h.dev.stats().page_faults, 2U);

    CHECK_EQ(h.dev.os_reclaim(a, 2U * kPageSize), SimStatus::kSuccess);
    CHECK_EQ(h.dev.nic_translation_count(), 0U);
    Device::AdviseRequest req;
    req.lkey = mr.value.lkey;
    req.addr = a;
    req.length = 2U * kPageSize;
    req.access = Access::kLocalWrite;
    CHECK_EQ(h.dev.advise_mr(req), SimStatus::kSuccess);
    CHECK_EQ(h.dev.nic_translation_count(), 2U);

    std::uint8_t in[16] = {};
    CHECK_EQ(h.dev.dma_read(sgl, in), SimStatus::kSuccess);
    for (std::uint8_t b : in) {
        CHECK_EQ(b, 3U);
    }
}

TEST_CASE(advise_async_records_permission_failure) {
    Harness h;
    std::uint64_t a = 0;
    CHECK_EQ(h.as.allocate(kPageSize, a), SimStatus::kSuccess);
    auto mr = h.dev.register_mr(a, kPageSize, Access::kRemoteRead,
                                MrMode::kOdp);
    CHECK(mr.ok());

    Device::AdviseRequest ok_req;
    ok_req.lkey = mr.value.lkey;
    ok_req.addr = a;
    ok_req.length = kPageSize;
    ok_req.access = Access::kRemoteRead;
    CHECK_EQ(h.dev.advise_mr_async(ok_req), SimStatus::kSuccess);

    Device::AdviseRequest bad_req = ok_req;
    bad_req.access = Access::kLocalWrite;
    CHECK_EQ(h.dev.advise_mr_async(bad_req), SimStatus::kSuccess);
    h.dev.drain_advise();
    std::vector<SimStatus> results = h.dev.take_async_advise_results();
    CHECK_EQ(results.size(), 2U);
    CHECK_EQ(results[0], SimStatus::kSuccess);
    CHECK_EQ(results[1], SimStatus::kPermissionDenied);
}

TEST_CASE(advise_prefetch_then_invalidate_requires_refault) {
    Harness h;
    std::uint64_t a = 0;
    CHECK_EQ(h.as.allocate(kPageSize, a), SimStatus::kSuccess);
    auto mr = h.dev.register_mr(
        a, kPageSize,
        Access::kLocalWrite | Access::kRemoteRead, MrMode::kOdp);
    CHECK(mr.ok());
    Device::AdviseRequest req;
    req.lkey = mr.value.lkey;
    req.addr = a;
    req.length = kPageSize;
    req.access = Access::kLocalWrite;
    CHECK_EQ(h.dev.advise_mr(req), SimStatus::kSuccess);
    CHECK_EQ(h.dev.nic_translation_count(), 1U);

    CHECK_EQ(h.dev.os_reclaim(a, kPageSize), SimStatus::kSuccess);
    CHECK_EQ(h.dev.nic_translation_count(), 0U);
    bool hooked = false;
    h.dev.set_fault_hook([&](std::uint64_t) {
        if (hooked) {
            return;
        }
        hooked = true;
        CHECK_EQ(h.dev.os_reclaim(a, kPageSize), SimStatus::kSuccess);
    });
    std::uint8_t buf[8] = {6};
    std::vector<Sge> sgl = {Sge{a, 8U, mr.value.lkey}};
    CHECK_EQ(h.dev.dma_write(sgl, buf), SimStatus::kSuccess);
    CHECK(hooked);
    CHECK(h.dev.stats().fault_retries >= 1U);
    CHECK_EQ(h.dev.stats().stale_stomps, 0U);
}
