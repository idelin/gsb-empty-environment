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

TEST_CASE(rkey_remote_permissions_enforced) {
    Harness h;
    std::uint64_t a = 0;
    CHECK_EQ(h.as.allocate(kPageSize, a), SimStatus::kSuccess);
    auto mr = h.dev.register_mr(
        a, kPageSize,
        Access::kLocalWrite | Access::kRemoteRead, MrMode::kPinned);
    CHECK(mr.ok());

    std::uint8_t buf[16] = {1, 2, 3, 4};
    std::vector<Sge> sgl = {Sge{a, 16U, mr.value.rkey}};
    CHECK_EQ(h.dev.rdma_read(sgl, buf), SimStatus::kSuccess);
    CHECK_EQ(h.dev.rdma_write(sgl, buf), SimStatus::kPermissionDenied);

    // An LKey is not a valid RKey on the wire.
    std::vector<Sge> local_sgl = {Sge{a, 16U, mr.value.lkey}};
    CHECK_EQ(h.dev.rdma_read(local_sgl, buf), SimStatus::kInvalidKey);

    auto writable = h.dev.register_mr(
        a, kPageSize,
        Access::kLocalWrite | Access::kRemoteWrite, MrMode::kPinned);
    CHECK(writable.ok());
    std::vector<Sge> w_sgl = {Sge{a, 16U, writable.value.rkey}};
    CHECK_EQ(h.dev.rdma_write(w_sgl, buf), SimStatus::kSuccess);
    CHECK_EQ(h.dev.rdma_read(w_sgl, buf), SimStatus::kPermissionDenied);
}

TEST_CASE(notifier_active_count_and_monotonic_sequence) {
    Harness h;
    std::uint64_t a = 0;
    CHECK_EQ(h.as.allocate(2U * kPageSize, a), SimStatus::kSuccess);
    std::uint64_t r1s = a;
    std::uint64_t r1e = a + kPageSize;
    std::uint64_t r2s = a + kPageSize;
    std::uint64_t r2e = a + (2U * kPageSize);

    std::uint64_t s0 = h.notifier.sample_seq();
    h.notifier.invalidate_range_start(r1s, r1e);
    std::uint64_t s1 = h.notifier.sample_seq();
    CHECK(s1 > s0);
    CHECK_EQ(h.notifier.active_count(r1s, r1e), 1U);

    // Nested overlapping invalidation increments the per-range active count.
    h.notifier.invalidate_range_start(r1s, r1e);
    CHECK_EQ(h.notifier.active_count(r1s, r1e), 2U);
    h.notifier.invalidate_range_end(r1s, r1e);
    CHECK_EQ(h.notifier.active_count(r1s, r1e), 1U);

    h.notifier.invalidate_range_start(r2s, r2e);
    CHECK_EQ(h.notifier.active_count(a, a + (2U * kPageSize)), 2U);
    CHECK_EQ(h.notifier.active_count(r2s, r2e), 1U);

    h.notifier.invalidate_range_end(r1s, r1e);
    h.notifier.invalidate_range_end(r2s, r2e);
    CHECK_EQ(h.notifier.active_count(a, a + (2U * kPageSize)), 0U);
    CHECK(h.notifier.sample_seq() > s1);
    h.notifier.wait_idle();
}

TEST_CASE(notifier_fence_rejects_seq_change) {
    Harness h;
    std::uint64_t a = 0;
    CHECK_EQ(h.as.allocate(kPageSize, a), SimStatus::kSuccess);
    std::uint64_t sampled = h.notifier.sample_seq();
    h.notifier.invalidate_range_start(a, a + kPageSize);
    CHECK(!h.notifier.commit_fence(a, a + kPageSize, sampled));
    h.notifier.invalidate_range_end(a, a + kPageSize);
    CHECK(!h.notifier.commit_fence(a, a + kPageSize, sampled));
    CHECK(h.notifier.commit_fence(a, a + kPageSize,
                                  h.notifier.sample_seq()));
}
