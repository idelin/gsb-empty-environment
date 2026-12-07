#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace vtl;
using namespace vtl_test;

// 掩码真值表：VTL0 SLAT 全权限时，四种 VTL1 掩码对四类访问的压制结果。
VTL_TEST(PermissionSuppression, MaskTruthTable) {
    VtlMemoryCore core = makeCore(/*hvciEnabled=*/false);
    const uint64_t gpa = 0x1000;
    CHECK(core.map4K(gpa, kPermsAll, kPermsAll).ok());

    struct MaskCase {
        ProtectionMask mask;
        bool read;
        bool write;
        bool userExecute;
        bool kernelExecute;
    };
    const MaskCase cases[] = {
        {ProtectionMask::ReadWrite, true, true, true, true},
        {ProtectionMask::ReadOnly, true, false, false, false},
        {ProtectionMask::NoExecute, true, true, false, false},
        {ProtectionMask::NoAccess, false, false, false, false},
    };

    for (const MaskCase& testCase : cases) {
        CHECK(core.modifyVtlProtectionMask(Caller::Vtl1, gpa, PageSize::Size4K,
                                           testCase.mask)
                  .ok());

        Result<PagePerms> effective = core.effectiveVtl0Permissions(gpa);
        CHECK(effective.ok());
        CHECK_EQ(effective.value().read, testCase.read);
        CHECK_EQ(effective.value().write, testCase.write);
        CHECK_EQ(effective.value().userExecute, testCase.userExecute);
        CHECK_EQ(effective.value().kernelExecute, testCase.kernelExecute);

        CHECK_EQ(core.checkAccess(gpa, Vtl::Vtl0, Access::Read).value(),
                 testCase.read);
        CHECK_EQ(core.checkAccess(gpa, Vtl::Vtl0, Access::Write).value(),
                 testCase.write);
        CHECK_EQ(core.checkAccess(gpa, Vtl::Vtl0, Access::UserExecute).value(),
                 testCase.userExecute);
        CHECK_EQ(core.checkAccess(gpa, Vtl::Vtl0, Access::KernelExecute).value(),
                 testCase.kernelExecute);

        // VTL1 自己的二级转换权限不受 VTL1 施加给 VTL0 的掩码影响。
        CHECK(core.checkAccess(gpa, Vtl::Vtl1, Access::KernelExecute).value());
        CHECK(core.checkAccess(gpa, Vtl::Vtl1, Access::Write).value());
    }
}

// 掩码与 VTL0 自身 SLAT 权限是 AND 关系：SLAT 未授予的位不会被掩码放大。
VTL_TEST(PermissionSuppression, MaskIntersectsVtl0Slat) {
    VtlMemoryCore core = makeCore(false);
    const uint64_t gpa = 0x2000;
    CHECK(core.map4K(gpa, perms(true, false, true, false), kPermsReadWrite)
              .ok());

    CHECK(core.modifyVtlProtectionMask(Caller::Vtl1, gpa, PageSize::Size4K,
                                       ProtectionMask::ReadWrite)
              .ok());
    Result<PagePerms> effective = core.effectiveVtl0Permissions(gpa);
    CHECK_EQ(effective.value(), perms(true, false, true, false));

    CHECK(core.modifyVtlProtectionMask(Caller::Vtl1, gpa, PageSize::Size4K,
                                       ProtectionMask::NoExecute)
              .ok());
    effective = core.effectiveVtl0Permissions(gpa);
    CHECK_EQ(effective.value(), perms(true, false, false, false));
    CHECK(!core.checkAccess(gpa, Vtl::Vtl0, Access::UserExecute).value());
}

// HvModifyVtlProtectionMask 只允许 VTL1 调用；VTL0 调用被拒且掩码不变。
VTL_TEST(PermissionSuppression, Vtl0CannotModifyProtectionMask) {
    VtlMemoryCore core = makeCore(false);
    const uint64_t gpa = 0x3000;
    CHECK(core.map4K(gpa, kPermsReadWrite, kPermsReadWrite).ok());

    Status denied = core.modifyVtlProtectionMask(
        Caller::Vtl0, gpa, PageSize::Size4K, ProtectionMask::NoAccess);
    CHECK(!denied.ok());
    CHECK_EQ(denied.code(), ErrorCode::InsufficientPrivilege);

    std::optional<FrameState> frame = core.frameAt(gpa);
    CHECK(frame.has_value());
    CHECK_EQ(frame->mask, ProtectionMask::ReadWrite);
    CHECK(!core.eventsOf(EventKind::SecurityViolation).empty());
}

// 已被 VTL1 掩码保护的页：VTL0 不得修改任何属性，连自我收紧也不行。
VTL_TEST(PermissionSuppression, Vtl0CannotTouchProtectedPage) {
    VtlMemoryCore core = makeCore(false);
    const uint64_t gpa = 0x4000;
    CHECK(core.map4K(gpa, kPermsReadWrite, kPermsReadWrite).ok());
    CHECK(core.modifyVtlProtectionMask(Caller::Vtl1, gpa, PageSize::Size4K,
                                       ProtectionMask::ReadOnly)
              .ok());

    const PagePerms attemptedTightening = perms(true, false, false, false);
    Status denied = core.modifyPermissions(
        Caller::Vtl0, gpa, PageSize::Size4K, TargetVtl::Vtl0,
        attemptedTightening);
    CHECK(!denied.ok());
    CHECK_EQ(denied.code(), ErrorCode::ProtectedByVtl1);

    std::optional<FrameState> frame = core.frameAt(gpa);
    CHECK(frame.has_value());
    CHECK_EQ(frame->vtl0, kPermsReadWrite); // 状态未被改动
    CHECK_EQ(frame->mask, ProtectionMask::ReadOnly);
}

// VTL0 不得修改 VTL1 权限，尤其不得请求向 VTL1 注入可执行映射。
VTL_TEST(PermissionSuppression, Vtl0CannotInjectVtl1Exec) {
    VtlMemoryCore core = makeCore(false);
    const uint64_t gpa = 0x5000;
    CHECK(core.map4K(gpa, kPermsReadWrite, kPermsReadWrite).ok());

    Status execInjection = core.modifyPermissions(
        Caller::Vtl0, gpa, PageSize::Size4K, TargetVtl::Vtl1,
        kPermsKernelCode);
    CHECK(!execInjection.ok());
    CHECK_EQ(execInjection.code(), ErrorCode::Vtl1ExecInjectionDenied);

    Status plainModification = core.modifyPermissions(
        Caller::Vtl0, gpa, PageSize::Size4K, TargetVtl::Vtl1,
        kPermsReadOnly);
    CHECK(!plainModification.ok());
    CHECK_EQ(plainModification.code(), ErrorCode::CrossVtlModification);

    std::optional<FrameState> frame = core.frameAt(gpa);
    CHECK(frame.has_value());
    CHECK_EQ(frame->vtl1, kPermsReadWrite);
    CHECK(!frame->vtl1.kernelExecute);
}

// 掩码恢复为 ReadWrite 后，VTL0 才能重新管理自己的 SLAT 属性；
// VTL1/hypervisor 始终可以合法编程两侧权限。
VTL_TEST(PermissionSuppression, MaskLiftReopensVtl0Management) {
    VtlMemoryCore core = makeCore(true);
    const uint64_t gpa = 0x6000;
    CHECK(core.map4K(gpa, kPermsReadWrite, kPermsReadWrite).ok());

    CHECK(core.modifyVtlProtectionMask(Caller::Vtl1, gpa, PageSize::Size4K,
                                       ProtectionMask::NoExecute)
              .ok());
    CHECK_EQ(core.modifyPermissions(Caller::Vtl0, gpa, PageSize::Size4K,
                                    TargetVtl::Vtl0, kPermsReadOnly)
                 .code(),
             ErrorCode::ProtectedByVtl1);

    CHECK(core.modifyVtlProtectionMask(Caller::Vtl1, gpa, PageSize::Size4K,
                                       ProtectionMask::ReadWrite)
              .ok());
    const PagePerms legalUserCode = perms(true, false, true, false);
    CHECK(core.modifyPermissions(Caller::Vtl0, gpa, PageSize::Size4K,
                                 TargetVtl::Vtl0, legalUserCode)
              .ok());
    CHECK_EQ(core.frameAt(gpa)->vtl0, legalUserCode);

    CHECK(core.modifyPermissions(Caller::Vtl1, gpa, PageSize::Size4K,
                                 TargetVtl::Vtl1, kPermsKernelCode)
              .ok());
    CHECK_EQ(core.frameAt(gpa)->vtl1, kPermsKernelCode);
    CHECK(core.modifyPermissions(Caller::Hypervisor, gpa, PageSize::Size4K,
                                 TargetVtl::Vtl0, kPermsReadOnly)
              .ok());
    CHECK_EQ(core.frameAt(gpa)->vtl0, kPermsReadOnly);
}
