#include <cstring>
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

TEST_CASE(mr_registry_pinned_and_odp_dual_mode) {
    Harness h;
    std::uint64_t a = 0;
    CHECK_EQ(h.as.allocate(4U * kPageSize, a), SimStatus::kSuccess);

    auto pinned = h.dev.register_mr(
        a, 2U * kPageSize,
        Access::kLocalWrite | Access::kRemoteRead, MrMode::kPinned);
    CHECK(pinned.ok());
    CHECK_NE(pinned.value.lkey, pinned.value.rkey);
    CHECK_EQ(pinned.value.mode, MrMode::kPinned);
    CHECK_EQ(h.as.pin_count(a), 1U);
    CHECK_EQ(h.dev.nic_translation_count(), 2U);

    auto odp = h.dev.register_mr(
        a + (2U * kPageSize), 2U * kPageSize,
        Access::kLocalWrite | Access::kRemoteWrite, MrMode::kOdp);
    CHECK(odp.ok());
    CHECK_EQ(odp.value.mode, MrMode::kOdp);
    CHECK_EQ(h.as.pin_count(a + (2U * kPageSize)), 0U);
    CHECK_EQ(h.dev.nic_translation_count(), 2U);

    CHECK_EQ(h.dev.deregister_mr(pinned.value.lkey), SimStatus::kSuccess);
    CHECK_EQ(h.as.pin_count(a), 0U);
    CHECK_EQ(h.dev.nic_translation_count(), 0U);
}

TEST_CASE(mr_invalid_key_and_unmapped_rejected) {
    Harness h;
    std::uint64_t a = 0;
    CHECK_EQ(h.as.allocate(kPageSize, a), SimStatus::kSuccess);
    auto mr = h.dev.register_mr(a, kPageSize, Access::kLocalWrite,
                                MrMode::kOdp);
    CHECK(mr.ok());

    std::vector<Sge> sgl = {Sge{a, 8U, 0xdeadbeefU}};
    std::uint8_t buf[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    CHECK_EQ(h.dev.dma_write(sgl, buf), SimStatus::kInvalidKey);

    CHECK_EQ(h.dev.deregister_mr(mr.value.lkey), SimStatus::kSuccess);
    sgl[0].lkey = mr.value.lkey;
    CHECK_EQ(h.dev.dma_write(sgl, buf), SimStatus::kInvalidKey);
}

TEST_CASE(sgl_cross_page_translation_and_data) {
    Harness h;
    std::uint64_t a = 0;
    CHECK_EQ(h.as.allocate(4U * kPageSize, a), SimStatus::kSuccess);
    auto mr = h.dev.register_mr(
        a, 4U * kPageSize,
        Access::kLocalWrite | Access::kRemoteRead | Access::kRemoteWrite,
        MrMode::kOdp);
    CHECK(mr.ok());

    constexpr std::uint32_t kLen = 2U * kPageSize + 64U;
    std::vector<std::uint8_t> out(kLen);
    std::vector<std::uint8_t> in(kLen);
    for (std::uint32_t i = 0; i < kLen; ++i) {
        out[i] = static_cast<std::uint8_t>(i & 0xffU);
    }
    std::uint64_t start = a + kPageSize - 32U;
    std::vector<Sge> sgl = {
        Sge{start, kPageSize, mr.value.lkey},
        Sge{start + kPageSize, kPageSize, mr.value.lkey},
        Sge{start + (2U * kPageSize), 64U, mr.value.lkey}};
    CHECK_EQ(h.dev.dma_write(sgl, out.data()), SimStatus::kSuccess);
    CHECK_EQ(h.dev.stats().page_faults, 4U);
    CHECK_EQ(h.dev.dma_read(sgl, in.data()), SimStatus::kSuccess);
    CHECK(std::memcmp(out.data(), in.data(), kLen) == 0);
}

TEST_CASE(sgl_out_of_range_intercepted) {
    Harness h;
    std::uint64_t a = 0;
    CHECK_EQ(h.as.allocate(4U * kPageSize, a), SimStatus::kSuccess);
    auto mr = h.dev.register_mr(
        a, 3U * kPageSize, Access::kLocalWrite, MrMode::kOdp);
    CHECK(mr.ok());

    std::uint8_t buf[16] = {};
    std::vector<Sge> sgl = {
        Sge{a + (3U * kPageSize) - 8U, 16U, mr.value.lkey}};
    CHECK_EQ(h.dev.dma_write(sgl, buf), SimStatus::kOutOfRange);

    std::vector<Sge> beyond = {
        Sge{a + (4U * kPageSize), 8U, mr.value.lkey}};
    CHECK_EQ(h.dev.dma_write(beyond, buf), SimStatus::kOutOfRange);
}

TEST_CASE(sgl_permission_intercepted_across_pages) {
    Harness h;
    std::uint64_t a = 0;
    CHECK_EQ(h.as.allocate(2U * kPageSize, a), SimStatus::kSuccess);
    auto mr = h.dev.register_mr(a, 2U * kPageSize, Access::kRemoteRead,
                                MrMode::kOdp);
    CHECK(mr.ok());

    std::uint8_t wbuf[64] = {};
    std::uint8_t rbuf[64] = {};
    std::vector<Sge> write_sgl = {
        Sge{a + kPageSize - 16U, 32U, mr.value.lkey}};
    CHECK_EQ(h.dev.dma_write(write_sgl, wbuf),
             SimStatus::kPermissionDenied);

    std::vector<Sge> read_sgl = {
        Sge{a + kPageSize - 16U, 32U, mr.value.lkey}};
    CHECK_EQ(h.dev.dma_read(read_sgl, rbuf), SimStatus::kSuccess);
}

TEST_CASE(pinned_pages_cannot_be_reclaimed) {
    Harness h;
    std::uint64_t a = 0;
    CHECK_EQ(h.as.allocate(kPageSize, a), SimStatus::kSuccess);
    auto mr = h.dev.register_mr(a, kPageSize, Access::kLocalWrite,
                                MrMode::kPinned);
    CHECK(mr.ok());
    auto result = h.as.reclaim_range(a, kPageSize);
    CHECK_EQ(result.reclaimed, 0U);
    CHECK_EQ(result.skipped_pinned, 1U);
    CHECK(h.as.is_present(a));
}
