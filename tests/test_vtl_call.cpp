#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace vtl;
using namespace vtl_test;

static const uint64_t kEntryGpa = 0x100000;
static const uint64_t kVtl1Cr3 = 0x11110000ULL;
static const uint64_t kVtl1Key = 0x2222333344445555ULL;
static const uint64_t kVtl0Cr3 = 0xAAA00000ULL;

// 合法 VTL_CALL：白名单 + 对齐 + VTL1 内核执行齐备时放行，
// 进入的 VTL1 上下文受保护寄存器与规范值隔离，VTL0 上下文被完整保存。
VTL_TEST(VtlCall, LegalCallEnforcesContextIsolation) {
    VtlMemoryCore core = makeCore(true);
    CHECK(core.map4K(kEntryGpa, kPermsReadWrite, kPermsKernelCode).ok());
    CHECK(core.setProtectedRegister(Caller::Hypervisor, Vtl::Vtl1,
                                    ProtectedRegister::Cr3, kVtl1Cr3)
              .ok());
    CHECK(core.setProtectedRegister(Caller::Hypervisor, Vtl::Vtl1,
                                    ProtectedRegister::SecureKey, kVtl1Key)
              .ok());
    CHECK(core.setProtectedRegister(Caller::Hypervisor, Vtl::Vtl0,
                                    ProtectedRegister::Cr3, kVtl0Cr3)
              .ok());
    CHECK(core.registerVtl1Entry(Caller::Vtl1, kEntryGpa).ok());
    CHECK(core.isWhitelistedEntry(kEntryGpa));

    // VTL0 不得自行注册入口点。
    CHECK_EQ(core.registerVtl1Entry(Caller::Vtl0, 0x101000).code(),
             ErrorCode::InsufficientPrivilege);

    VtlCallRequest request;
    request.targetGpa = kEntryGpa;
    request.returnRip = 0x401000;
    request.callerContext.rip = 0x400000;
    request.callerContext.gpr[GPR_RAX] = 0x01;
    request.callerContext.gpr[GPR_RDI] = 0xDEAD;
    request.callerContext.gpr[GPR_RSI] = 0xBEEF;

    Result<VtlCallOutcome> call = core.callVtl1(request);
    CHECK(call.ok());
    const VtlCallOutcome& outcome = call.value();
    CHECK_EQ(outcome.targetGpa, kEntryGpa);
    CHECK(!outcome.protectedInjectionBlocked);

    CHECK_EQ(outcome.enteredVtl1Context.rip, kEntryGpa);
    CHECK_EQ(outcome.enteredVtl1Context.protectedRegs[protectedIndex(
                 ProtectedRegister::Cr3)],
             kVtl1Cr3);
    CHECK_EQ(outcome.enteredVtl1Context.protectedRegs[protectedIndex(
                 ProtectedRegister::SecureKey)],
             kVtl1Key);
    CHECK_EQ(outcome.enteredVtl1Context.gpr[GPR_RDI], 0xDEADULL);

    CHECK_EQ(outcome.savedVtl0Context.protectedRegs[protectedIndex(
                 ProtectedRegister::Cr3)],
             kVtl0Cr3);
    CHECK_EQ(outcome.savedVtl0Context.gpr[GPR_RDI], 0xDEADULL);
    CHECK_EQ(outcome.savedVtl0Context.rip, 0x401000ULL);
    CHECK(core.activeCallId().has_value());
    CHECK_EQ(core.activeCallId().value(), outcome.callId);
    CHECK(!core.eventsOf(EventKind::CallAccepted).empty());

    // VTL0 无法读取或改写 VTL1 受保护寄存器上下文。
    CHECK_EQ(core.readProtectedRegister(Caller::Vtl0, Vtl::Vtl1,
                                        ProtectedRegister::Cr3)
                 .error(),
             ErrorCode::ProtectedRegisterDenied);
    CHECK_EQ(core.setProtectedRegister(Caller::Vtl0, Vtl::Vtl1,
                                      ProtectedRegister::Cr3, 0xDEADBEEF)
                 .code(),
             ErrorCode::ProtectedRegisterDenied);
    Result<uint64_t> keyRead = core.readProtectedRegister(
        Caller::Vtl1, Vtl::Vtl1, ProtectedRegister::SecureKey);
    CHECK(keyRead.ok());
    CHECK_EQ(keyRead.value(), kVtl1Key);

    // VTL_RETURN 仅 VTL1 可发起，且必须匹配活动会话。
    CHECK_EQ(core.vtlReturn(Caller::Vtl0, outcome.callId).error(),
             ErrorCode::InsufficientPrivilege);
    CHECK_EQ(core.vtlReturn(Caller::Vtl1, outcome.callId + 999).error(),
             ErrorCode::InvalidVtlReturn);

    Result<CpuContext> returned =
        core.vtlReturn(Caller::Vtl1, outcome.callId);
    CHECK(returned.ok());
    CHECK_EQ(returned.value().protectedRegs[protectedIndex(
                 ProtectedRegister::Cr3)],
             kVtl0Cr3);
    CHECK_EQ(returned.value().gpr[GPR_RDI], 0xDEADULL);
    CHECK_EQ(returned.value().rip, 0x401000ULL);
    CHECK(!core.activeCallId().has_value());

    // 会话结束后重复 RETURN 被拦截；之后可以再次发起合法调用。
    CHECK_EQ(core.vtlReturn(Caller::Vtl1, outcome.callId).error(),
             ErrorCode::NoActiveVtlCall);
    CHECK(core.callVtl1(request).ok());
    CHECK(core.vtlReturn(Caller::Vtl1, core.activeCallId().value()).ok());
}

// 非法 VTL_CALL：未对齐、不在白名单、白名单页缺 VTL1 内核执行权限，
// 全部被拦截并留下审计事件。
VTL_TEST(VtlCall, IllegalCallTargetsAreBlocked) {
    VtlMemoryCore core = makeCore(true);
    CHECK(core.map4K(kEntryGpa, kPermsReadWrite, kPermsKernelCode).ok());
    CHECK(core.registerVtl1Entry(Caller::Vtl1, kEntryGpa).ok());

    VtlCallRequest request;
    request.targetGpa = kEntryGpa + 0x7; // 未对齐入口
    CHECK_EQ(core.callVtl1(request).error(), ErrorCode::EntryMisaligned);

    request.targetGpa = 0x200000; // 已对齐但未登记白名单
    CHECK_EQ(core.callVtl1(request).error(), ErrorCode::EntryNotWhitelisted);

    CHECK_EQ(core.registerVtl1Entry(Caller::Vtl1, 0x100001).code(),
             ErrorCode::EntryMisaligned);

    const uint64_t nonExecEntry = 0x300000;
    CHECK(core.map4K(nonExecEntry, kPermsReadWrite, kPermsReadWrite).ok());
    CHECK(core.registerVtl1Entry(Caller::Vtl1, nonExecEntry).ok());
    request.targetGpa = nonExecEntry;
    CHECK_EQ(core.callVtl1(request).error(), ErrorCode::EntryNotExecutable);

    // 无活动会话时 VTL_RETURN 也必须失败。
    CHECK_EQ(core.vtlReturn(Caller::Vtl1, 1).error(),
             ErrorCode::NoActiveVtlCall);

    const std::vector<SecurityEvent> rejected =
        core.eventsOf(EventKind::CallRejected);
    CHECK(rejected.size() >= 3U);
}

// 恶意 VTL0 在调用帧中夹带受保护寄存器镜像：核心剥离注入值，
// VTL1 实际上下文仍为规范隔离值，并记录注入拦截事件。
VTL_TEST(VtlCall, ProtectedRegisterInjectionIsStripped) {
    VtlMemoryCore core = makeCore(true);
    CHECK(core.map4K(kEntryGpa, kPermsReadWrite, kPermsKernelCode).ok());
    CHECK(core.setProtectedRegister(Caller::Hypervisor, Vtl::Vtl1,
                                    ProtectedRegister::Cr3, kVtl1Cr3)
              .ok());
    CHECK(core.setProtectedRegister(Caller::Hypervisor, Vtl::Vtl1,
                                    ProtectedRegister::SecureKey, kVtl1Key)
              .ok());
    CHECK(core.registerVtl1Entry(Caller::Vtl1, kEntryGpa).ok());

    VtlCallRequest attack;
    attack.targetGpa = kEntryGpa;
    attack.callerContext.protectedRegs[protectedIndex(
        ProtectedRegister::Cr3)] = 0xDEADBEEFCAFEBABEULL;
    attack.callerContext.protectedRegs[protectedIndex(
        ProtectedRegister::SecureKey)] = 0x123456789ABCDEF0ULL;

    Result<VtlCallOutcome> call = core.callVtl1(attack);
    CHECK(call.ok()); // 调用本身进入，但隔离边界保持有效
    CHECK(call.value().protectedInjectionBlocked);
    CHECK_EQ(call.value().enteredVtl1Context.protectedRegs[protectedIndex(
                 ProtectedRegister::Cr3)],
             kVtl1Cr3);
    CHECK_EQ(call.value().enteredVtl1Context.protectedRegs[protectedIndex(
                 ProtectedRegister::SecureKey)],
             kVtl1Key);

    Result<uint64_t> canonicalCr3 = core.readProtectedRegister(
        Caller::Hypervisor, Vtl::Vtl1, ProtectedRegister::Cr3);
    CHECK_EQ(canonicalCr3.value(), kVtl1Cr3);
    CHECK_EQ(core.eventsOf(EventKind::ProtectedRegisterInjectionBlocked).size(),
             1U);

    CHECK(core.vtlReturn(Caller::Vtl1, call.value().callId).ok());
}

// 大页拆分别名不能绕过入口屏障：白名单登记的 2 MiB 基址在拆分前后
// 都经规范 4 KiB 帧校验；子页别名与未对齐地址一律无法通过。
VTL_TEST(VtlCall, LargePageSplitAliasCannotBypassEntryGate) {
    VtlMemoryCore core = makeCore(true);
    const uint64_t largeBase = 0x400000; // 4 MiB，2 MiB 对齐
    CHECK(core.map2M(largeBase, kPermsReadWrite, kPermsKernelCode).ok());
    CHECK(core.registerVtl1Entry(Caller::Vtl1, largeBase).ok());

    VtlCallRequest request;
    request.targetGpa = largeBase;
    Result<VtlCallOutcome> beforeSplit = core.callVtl1(request);
    CHECK(beforeSplit.ok());
    CHECK_EQ(beforeSplit.value().enteredVtl1Context.rip, largeBase);
    CHECK(core.vtlReturn(Caller::Vtl1, beforeSplit.value().callId).ok());

    CHECK(core.splitLargePage(largeBase).ok());
    CHECK_EQ(core.frameAt(largeBase)->vtl1.kernelExecute, true);

    // 拆分后同一规范 GPA 的入口身份保持（状态继承）。
    Result<VtlCallOutcome> afterSplit = core.callVtl1(request);
    CHECK(afterSplit.ok());
    CHECK(core.vtlReturn(Caller::Vtl1, afterSplit.value().callId).ok());

    // 拆分产生的相邻 4 KiB 别名不是白名单入口。
    request.targetGpa = largeBase + kPageSize4K;
    CHECK_EQ(core.callVtl1(request).error(), ErrorCode::EntryNotWhitelisted);

    // 大页内部的未对齐偏移入口同样被拦截。
    request.targetGpa = largeBase + 0x1003;
    CHECK_EQ(core.callVtl1(request).error(), ErrorCode::EntryMisaligned);

    // 活动会话拦截：上一次失败的调用没有建立会话，这里补一个成功调用
    // 并在未 RETURN 时再次 CALL，验证嵌套拦截。
    request.targetGpa = largeBase;
    Result<VtlCallOutcome> active = core.callVtl1(request);
    CHECK(active.ok());
    CHECK_EQ(core.callVtl1(request).error(),
             ErrorCode::VtlCallAlreadyActive);
    CHECK(core.vtlReturn(Caller::Vtl1, active.value().callId).ok());
}
