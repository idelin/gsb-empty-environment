#include <atomic>
#include <chrono>
#include <thread>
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

TEST_CASE(odp_fault_retries_when_invalidation_races_fill) {
    Harness h;
    std::uint64_t a = 0;
    CHECK_EQ(h.as.allocate(2U * kPageSize, a), SimStatus::kSuccess);
    auto mr = h.dev.register_mr(
        a, 2U * kPageSize,
        Access::kLocalWrite | Access::kRemoteRead, MrMode::kOdp);
    CHECK(mr.ok());

    std::atomic<bool> fired{false};
    h.dev.set_fault_hook([&](std::uint64_t va) {
        if (fired.exchange(true)) {
            return;
        }
        CHECK_EQ(va, a);
        // Simulate an OS swap-out landing exactly between the sequence
        // sample and the NIC-mapping commit. The fence must reject it.
        CHECK_EQ(h.dev.os_reclaim(va, kPageSize), SimStatus::kSuccess);
    });

    std::uint8_t buf[32] = {};
    for (std::uint8_t& b : buf) {
        b = 7U;
    }
    std::vector<Sge> sgl = {Sge{a, 32U, mr.value.lkey}};
    CHECK_EQ(h.dev.dma_write(sgl, buf), SimStatus::kSuccess);
    CHECK(fired.load());
    CHECK(h.dev.stats().fault_retries >= 1U);
    CHECK_EQ(h.dev.stats().stale_stomps, 0U);
    CHECK(h.dev.nic_translation_valid(a));

    std::uint8_t back[32] = {};
    CHECK_EQ(h.dev.dma_read(sgl, back), SimStatus::kSuccess);
    for (std::uint8_t b : back) {
        CHECK_EQ(b, 7U);
    }
}

TEST_CASE(odp_fault_waits_for_active_invalidation) {
    Harness h;
    std::uint64_t a = 0;
    CHECK_EQ(h.as.allocate(kPageSize, a), SimStatus::kSuccess);
    auto mr = h.dev.register_mr(a, kPageSize, Access::kLocalWrite,
                                MrMode::kOdp);
    CHECK(mr.ok());

    h.notifier.invalidate_range_start(a, a + kPageSize);
    std::atomic<bool> dma_done{false};
    std::thread worker([&]() {
        std::uint8_t buf[8] = {1};
        std::vector<Sge> sgl = {Sge{a, 8U, mr.value.lkey}};
        CHECK_EQ(h.dev.dma_write(sgl, buf), SimStatus::kSuccess);
        dma_done.store(true);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(!dma_done.load());
    h.notifier.invalidate_range_end(a, a + kPageSize);
    worker.join();
    CHECK(dma_done.load());
    CHECK_EQ(h.dev.stats().stale_stomps, 0U);
}

TEST_CASE(odp_reclaim_zaps_nic_and_refetches_latest_frame) {
    Harness h;
    std::uint64_t a = 0;
    CHECK_EQ(h.as.allocate(kPageSize, a), SimStatus::kSuccess);
    auto mr = h.dev.register_mr(
        a, kPageSize,
        Access::kLocalWrite | Access::kRemoteRead, MrMode::kOdp);
    CHECK(mr.ok());

    std::uint8_t original[16] = {};
    for (unsigned i = 0; i < 16U; ++i) {
        original[i] = static_cast<std::uint8_t>(i + 1U);
    }
    std::vector<Sge> sgl = {Sge{a, 16U, mr.value.lkey}};
    CHECK_EQ(h.dev.dma_write(sgl, original), SimStatus::kSuccess);
    CHECK(h.dev.nic_translation_valid(a));

    CHECK_EQ(h.dev.os_reclaim(a, kPageSize), SimStatus::kSuccess);
    CHECK(!h.as.is_present(a));
    CHECK(!h.dev.nic_translation_valid(a));

    std::uint8_t recovered[16] = {};
    CHECK_EQ(h.dev.dma_read(sgl, recovered), SimStatus::kSuccess);
    for (unsigned i = 0; i < 16U; ++i) {
        CHECK_EQ(recovered[i], original[i]);
    }
    CHECK(h.dev.nic_translation_valid(a));
    CHECK_EQ(h.dev.stats().stale_stomps, 0U);
}

TEST_CASE(odp_migration_publishes_new_generation) {
    Harness h;
    std::uint64_t a = 0;
    CHECK_EQ(h.as.allocate(kPageSize, a), SimStatus::kSuccess);
    auto mr = h.dev.register_mr(
        a, kPageSize,
        Access::kLocalWrite | Access::kRemoteRead, MrMode::kOdp);
    CHECK(mr.ok());

    std::uint8_t payload[8] = {9, 8, 7, 6, 5, 4, 3, 2};
    std::vector<Sge> sgl = {Sge{a + 100U, 8U, mr.value.lkey}};
    CHECK_EQ(h.dev.dma_write(sgl, payload), SimStatus::kSuccess);
    AddressSpace::ResolvedPage before;
    CHECK_EQ(h.as.resolve_page(a, before), SimStatus::kSuccess);

    CHECK_EQ(h.dev.os_migrate(a, kPageSize), SimStatus::kSuccess);
    AddressSpace::ResolvedPage after;
    CHECK_EQ(h.as.resolve_page(a, after), SimStatus::kSuccess);
    CHECK_NE(before.generation, after.generation);
    CHECK(!before.frame->alive);
    CHECK(after.frame->alive);

    std::uint8_t got[8] = {};
    CHECK_EQ(h.dev.dma_read(sgl, got), SimStatus::kSuccess);
    for (unsigned i = 0; i < 8U; ++i) {
        CHECK_EQ(got[i], payload[i]);
    }
    CHECK_EQ(h.dev.stats().stale_stomps, 0U);
}

TEST_CASE(odp_dma_after_munmap_fails_without_stale_write) {
    Harness h;
    std::uint64_t a = 0;
    CHECK_EQ(h.as.allocate(kPageSize, a), SimStatus::kSuccess);
    auto mr = h.dev.register_mr(a, kPageSize, Access::kLocalWrite,
                                MrMode::kOdp);
    CHECK(mr.ok());

    std::uint8_t buf[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    std::vector<Sge> sgl = {Sge{a, 8U, mr.value.lkey}};
    CHECK_EQ(h.dev.dma_write(sgl, buf), SimStatus::kSuccess);
    CHECK_EQ(h.dev.os_munmap(a, kPageSize), SimStatus::kSuccess);
    CHECK_EQ(h.dev.dma_write(sgl, buf), SimStatus::kUnmapped);
    CHECK_EQ(h.dev.stats().stale_stomps, 0U);
}
