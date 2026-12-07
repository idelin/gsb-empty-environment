#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace vtl;
using namespace vtl_test;

// 映射/拆分的对齐与拓扑校验。
VTL_TEST(LargePageSplit, TopologyAndAlignment) {
    VtlMemoryCore core = makeCore(true);

    CHECK_EQ(core.map2M(0x1000, kPermsReadWrite, kPermsReadWrite).code(),
             ErrorCode::InvalidGpaAlignment);
    CHECK_EQ(core.map4K(0x1001, kPermsReadWrite, kPermsReadWrite).code(),
             ErrorCode::InvalidGpaAlignment);

    const uint64_t base = kPageSize2M; // 0x200000
    CHECK(core.map2M(base, kPermsReadWrite, kPermsKernelCode).ok());
    CHECK_EQ(core.frameCount(), kFramesPerLargePage);
    CHECK_EQ(core.largeRegionCount(), 1U);
    CHECK_EQ(core.map2M(base, kPermsReadWrite, kPermsReadWrite).code(),
             ErrorCode::AlreadyMapped);

    CHECK_EQ(core.splitLargePage(0x1000).code(),
             ErrorCode::InvalidGpaAlignment);
    CHECK_EQ(core.splitLargePage(0x400000).code(), ErrorCode::NotLargePage);
    CHECK(core.splitLargePage(base).ok());
    CHECK(core.isLargePageSplit(base));
    CHECK_EQ(core.splitLargePage(base).code(), ErrorCode::AlreadySplit);
}

// 未拆分大页上的粗粒度修改原子传播到全部 512 个规范帧；
// 拆分后所有子帧继承拆分前的权限与掩码。
VTL_TEST(LargePageSplit, CoarsePropagationAndInheritance) {
    VtlMemoryCore core = makeCore(true);
    const uint64_t base = 0x200000;
    const PagePerms coarseVtl0 = perms(true, true, false, false);
    const PagePerms coarseVtl1 = perms(true, true, false, true);
    CHECK(core.map2M(base, coarseVtl0, coarseVtl1).ok());

    CHECK(core.modifyVtlProtectionMask(Caller::Vtl1, base, PageSize::Size2M,
                                       ProtectionMask::ReadOnly)
              .ok());
    CHECK(core.modifyPermissions(Caller::Vtl1, base, PageSize::Size2M,
                                 TargetVtl::Vtl0, coarseVtl0)
              .ok());
    CHECK(core.modifyPermissions(Caller::Vtl1, base, PageSize::Size2M,
                                 TargetVtl::Vtl1, coarseVtl1)
              .ok());

    for (uint64_t index = 0; index < kFramesPerLargePage; ++index) {
        const uint64_t frameGpa = base + index * kPageSize4K;
        std::optional<FrameState> frame = core.frameAt(frameGpa);
        CHECK(frame.has_value());
        CHECK_EQ(frame->mask, ProtectionMask::ReadOnly);
        CHECK_EQ(frame->vtl0, coarseVtl0);
        CHECK_EQ(frame->vtl1, coarseVtl1);
        CHECK(frame->vtl1.kernelExecute);
        CHECK(core.checkAccess(frameGpa, Vtl::Vtl0, Access::Read).value());
        CHECK(!core.checkAccess(frameGpa, Vtl::Vtl0, Access::Write).value());
        CHECK(core.checkAccess(frameGpa, Vtl::Vtl1, Access::KernelExecute)
                  .value());
    }

    const uint64_t generationBeforeSplit = core.tlbGeneration();
    CHECK(core.splitLargePage(base).ok());
    CHECK(core.tlbGeneration() > generationBeforeSplit);

    // 拆分即继承：每个 4 KiB 子页保持粗页最后状态，无别名分叉。
    for (uint64_t index = 0; index < kFramesPerLargePage; ++index) {
        const uint64_t frameGpa = base + index * kPageSize4K;
        std::optional<FrameState> frame = core.frameAt(frameGpa);
        CHECK(frame.has_value());
        CHECK_EQ(frame->mask, ProtectionMask::ReadOnly);
        CHECK_EQ(frame->vtl0, coarseVtl0);
        CHECK_EQ(frame->vtl1, coarseVtl1);
        CHECK_EQ(frame->hvci, HvciState::Writable);
    }
}

// 粒度互斥：未拆分时 4 KiB 修改被拒（必须先拆分）；拆分后 2 MiB
// 粗句柄成为失效别名，粗粒度修改一律拒绝。
VTL_TEST(LargePageSplit, GranularityMutexAndStaleAlias) {
    VtlMemoryCore unsplit = makeCore(true);
    const uint64_t base = 0x0;
    CHECK(unsplit.map2M(base, kPermsReadWrite, kPermsKernelCode).ok());

    CHECK_EQ(unsplit.modifyPermissions(Caller::Vtl1, base + kPageSize4K,
                                       PageSize::Size4K, TargetVtl::Vtl0,
                                       kPermsReadOnly)
                 .code(),
             ErrorCode::FineGrainedOnCoarsePage);
    CHECK_EQ(unsplit.modifyVtlProtectionMask(
                 Caller::Vtl1, base + kPageSize4K, PageSize::Size4K,
                 ProtectionMask::NoAccess)
                 .code(),
             ErrorCode::FineGrainedOnCoarsePage);
    // 只读翻译查询仍可经规范帧完成。
    CHECK(unsplit.checkAccess(base + kPageSize4K, Vtl::Vtl0, Access::Read)
              .value());

    VtlMemoryCore split = makeCore(true);
    const uint64_t largeBase = 0x200000;
    CHECK(split.map2M(largeBase, kPermsReadWrite, kPermsReadWrite).ok());
    CHECK(split.splitLargePage(largeBase).ok());

    CHECK_EQ(split.modifyVtlProtectionMask(Caller::Vtl1, largeBase,
                                           PageSize::Size2M,
                                           ProtectionMask::NoAccess)
                 .code(),
             ErrorCode::CoarseAliasSplit);
    CHECK_EQ(split.modifyPermissions(Caller::Vtl1, largeBase,
                                     PageSize::Size2M, TargetVtl::Vtl0,
                                     kPermsReadOnly)
                 .code(),
             ErrorCode::CoarseAliasSplit);
}

// 别名攻击端到端：VTL1 对 2 MiB 整页施加 NoAccess -> VTL0 尝试拆分后
// 借 4 KiB 别名改属性/改掩码均被拦截；VTL1 逐帧放行只影响目标子页，
// 兄弟帧保持保护，且旧 2 MiB 别名句柄永久失效。
VTL_TEST(LargePageSplit, AliasBypassAttackBlocked) {
    VtlMemoryCore core = makeCore(true);
    const uint64_t base = 0x0;
    CHECK(core.map2M(base, kPermsReadWrite, kPermsReadWrite).ok());

    CHECK(core.modifyVtlProtectionMask(Caller::Vtl1, base, PageSize::Size2M,
                                       ProtectionMask::NoAccess)
              .ok());
    CHECK(core.splitLargePage(base).ok());

    for (uint64_t index = 0; index < kFramesPerLargePage; ++index) {
        CHECK_EQ(core.frameAt(base + index * kPageSize4K)->mask,
                 ProtectionMask::NoAccess);
    }

    const uint64_t childA = base + 0x1000;
    const uint64_t childB = base + 0x2000;

    // VTL0 借拆分后的 4 KiB 别名恢复写/执行属性 -> 受保护页拒绝。
    Status attackPerms = core.modifyPermissions(
        Caller::Vtl0, childA, PageSize::Size4K, TargetVtl::Vtl0, kPermsAll);
    CHECK_EQ(attackPerms.code(), ErrorCode::ProtectedByVtl1);

    // VTL0 试图自行把掩码改回 ReadWrite -> 特权不足。
    Status attackMask = core.modifyVtlProtectionMask(
        Caller::Vtl0, childA, PageSize::Size4K, ProtectionMask::ReadWrite);
    CHECK_EQ(attackMask.code(), ErrorCode::InsufficientPrivilege);

    // 所有别名地址上的 VTL0 访问均被掩码压制。
    CHECK(!core.checkAccess(childA, Vtl::Vtl0, Access::Read).value());
    CHECK(!core.checkAccess(childA, Vtl::Vtl0, Access::Write).value());
    CHECK(!core.checkAccess(childB, Vtl::Vtl0, Access::Read).value());

    // VTL1 合法地只放行 childA 为只读；拆分后子页独立性得到保证。
    CHECK(core.modifyVtlProtectionMask(Caller::Vtl1, childA, PageSize::Size4K,
                                       ProtectionMask::ReadOnly)
              .ok());
    CHECK_EQ(core.frameAt(childA)->mask, ProtectionMask::ReadOnly);
    CHECK_EQ(core.frameAt(childB)->mask, ProtectionMask::NoAccess);
    CHECK(core.checkAccess(childA, Vtl::Vtl0, Access::Read).value());
    CHECK(!core.checkAccess(childA, Vtl::Vtl0, Access::Write).value());
    CHECK(!core.checkAccess(childB, Vtl::Vtl0, Access::Read).value());

    // 攻击者仍可尝试通过未拆分时代的 2 MiB 粗别名句柄整体改写 -> 拒绝。
    CHECK_EQ(core.modifyVtlProtectionMask(Caller::Vtl1, base, PageSize::Size2M,
                                         ProtectionMask::ReadWrite)
                 .code(),
             ErrorCode::CoarseAliasSplit);

    // 审计轨迹包含全部拦截事件。
    const std::vector<SecurityEvent> violations =
        core.eventsOf(EventKind::SecurityViolation);
    CHECK(violations.size() >= 2U);
}
