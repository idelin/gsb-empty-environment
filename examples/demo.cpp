// VTL 内存隔离库端到端演示：串联掩码压制、HVCI 生命周期、
// 大页拆分别名防护与 VTL_CALL 屏障。仅依赖 C++17 标准库。
#include "vtl/vtl.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const std::string& description) {
    std::cout << (condition ? "  [OK]   " : "  [FAIL] ") << description << '\n';
    if (!condition) {
        ++g_failures;
    }
}

void section(const std::string& title) {
    std::cout << "\n=== " << title << " ===\n";
}

std::vector<uint8_t> codeImage(uint8_t seed, std::size_t length) {
    std::vector<uint8_t> code(length);
    for (std::size_t i = 0; i < length; ++i) {
        code[i] = static_cast<uint8_t>(seed + i * 3U);
    }
    return code;
}

} // namespace

int main() {
    using namespace vtl;

    VtlMemoryCore core;
    VtlMemoryCore maskCore(CoreConfig{false});
    std::cout << "VTL memory isolation simulation demo (C++17, stdlib only)\n";

    section("1. VTL1 protection mask suppresses VTL0 visibility");
    const uint64_t dataGpa = 0x1000;
    check(maskCore.map4K(dataGpa, PagePerms{true, true, true, true},
                     PagePerms{true, true, false, true})
              .ok(),
          "map 4 KiB GPA 0x1000 with VTL0 RWUX and VTL1 RW+KX");
    check(maskCore.modifyVtlProtectionMask(Caller::Vtl1, dataGpa,
                                       PageSize::Size4K,
                                       ProtectionMask::ReadOnly)
              .ok(),
          "VTL1 applies ReadOnly mask (HvModifyVtlProtectionMask)");
    check(maskCore.checkAccess(dataGpa, Vtl::Vtl0, Access::Read).value(),
          "VTL0 read allowed under ReadOnly");
    check(!maskCore.checkAccess(dataGpa, Vtl::Vtl0, Access::Write).value(),
          "VTL0 write suppressed by ReadOnly");
    check(!maskCore.checkAccess(dataGpa, Vtl::Vtl0, Access::KernelExecute).value(),
          "VTL0 kernel-execute suppressed by ReadOnly");
    check(maskCore.checkAccess(dataGpa, Vtl::Vtl1, Access::KernelExecute).value(),
          "VTL1 own kernel-execute unaffected by its VTL0 mask");
    check(maskCore.modifyVtlProtectionMask(Caller::Vtl0, dataGpa,
                                       PageSize::Size4K,
                                       ProtectionMask::NoAccess)
              .code() == ErrorCode::InsufficientPrivilege,
          "VTL0 mask modification rejected (InsufficientPrivilege)");
    check(maskCore.modifyPermissions(Caller::Vtl0, dataGpa, PageSize::Size4K,
                                 TargetVtl::Vtl0,
                                 PagePerms{true, true, false, false})
              .code() == ErrorCode::ProtectedByVtl1,
          "VTL0 attribute change on VTL1-protected page rejected");

    section("2. HVCI strict W^X lifecycle");
    const uint64_t codeGpa = 0x3000;
    check(core.map4K(codeGpa, PagePerms{true, true, false, false},
                     PagePerms{true, true, false, true})
              .ok(),
          "map HVCI code page initially writable");
    check(core.modifyPermissions(Caller::Vtl0, codeGpa, PageSize::Size4K,
                                 TargetVtl::Vtl0,
                                 PagePerms{true, true, false, true})
              .code() == ErrorCode::HvciWxViolation,
          "W+KX combination rejected by HVCI invariant");

    const std::vector<uint8_t> image = codeImage(0x77, 128);
    const Sha256Digest digest = sha256(image);
    core.trustSignatureDigest(digest);
    check(core.authorizeKernelExec(codeGpa, image, digest).ok(),
          "signature verified and trusted: page enters VTL0 kernel-exec state");
    check(!core.checkAccess(codeGpa, Vtl::Vtl0, Access::Write).value(),
          "write bit cleared on promotion (atomic W^X)");
    check(core.restoreWritable(codeGpa).code() == ErrorCode::HvciExecLocked,
          "direct exec->writable revert blocked before revocation");
    check(core.revokeKernelExec(codeGpa).ok(), "VTL1/CI revokes exec grant");
    check(core.restoreWritable(codeGpa).code() == ErrorCode::TlbFlushRequired,
          "writable restore blocked until TLB flush");
    check(core.flushTlb(codeGpa).ok(), "TLB invalidated");
    check(core.restoreWritable(codeGpa).ok(),
          "page returns to writable state after revoke + TLB flush");
    check(core.auditHvciInvariants().empty(), "HVCI invariant audit clean");

    section("3. 2 MiB large page split consistency and alias defense");
    const uint64_t largeBase = 0x200000;
    check(core.map2M(largeBase, PagePerms{true, true, false, false},
                     PagePerms{true, true, false, true})
              .ok(),
          "map 2 MiB large page at 0x200000 (512 x 4 KiB frames)");
    check(core.modifyVtlProtectionMask(Caller::Vtl1, largeBase,
                                       PageSize::Size2M,
                                       ProtectionMask::NoAccess)
              .ok(),
          "VTL1 applies NoAccess mask to whole 2 MiB region via coarse alias");
    check(core.splitLargePage(largeBase).ok(),
          "split 2 MiB page into 512 inherited 4 KiB frames");
    bool inherited = true;
    for (uint64_t i = 0; i < kFramesPerLargePage; ++i) {
        std::optional<FrameState> frame =
            core.frameAt(largeBase + i * kPageSize4K);
        if (!frame || frame->mask != ProtectionMask::NoAccess) {
            inherited = false;
        }
    }
    check(inherited, "all 512 child frames inherit NoAccess mask");
    check(core.modifyPermissions(Caller::Vtl0, largeBase + kPageSize4K,
                                 PageSize::Size4K, TargetVtl::Vtl0,
                                 PagePerms{true, true, true, true})
              .code() == ErrorCode::ProtectedByVtl1,
          "VTL0 4 KiB alias privilege escalation blocked");
    check(core.modifyVtlProtectionMask(Caller::Vtl1, largeBase,
                                       PageSize::Size2M,
                                       ProtectionMask::ReadWrite)
              .code() == ErrorCode::CoarseAliasSplit,
          "stale 2 MiB coarse alias write rejected after split");

    section("4. VTL_CALL whitelist and protected context isolation");
    const uint64_t entry = 0x100000;
    check(core.map4K(entry, PagePerms{true, true, false, false},
                     PagePerms{true, false, false, true})
              .ok(),
          "map VTL1 entry trampoline page with VTL1 KX");
    check(core.setProtectedRegister(Caller::Hypervisor, Vtl::Vtl1,
                                    ProtectedRegister::Cr3, 0xCAFE0000ULL)
              .ok(),
          "seed canonical VTL1 protected CR3");
    check(core.registerVtl1Entry(Caller::Vtl1, entry).ok(),
          "VTL1 entry GPA 0x100000 added to whitelist");

    VtlCallRequest bad;
    bad.targetGpa = entry + 0x3;
    check(core.callVtl1(bad).error() == ErrorCode::EntryMisaligned,
          "unaligned VTL_CALL target intercepted");
    bad.targetGpa = 0x200000;
    check(core.callVtl1(bad).error() == ErrorCode::EntryNotWhitelisted,
          "non-whitelisted VTL_CALL target intercepted");

    VtlCallRequest attack;
    attack.targetGpa = entry;
    attack.returnRip = 0x401000;
    attack.callerContext.gpr[GPR_RDI] = 0x1234;
    attack.callerContext.protectedRegs[static_cast<std::size_t>(
        ProtectedRegister::SecureKey)] = 0x0BADBEEFULL;
    Result<VtlCallOutcome> call = core.callVtl1(attack);
    check(call.ok(), "whitelisted aligned call accepted");
    if (call.ok()) {
        check(call.value().protectedInjectionBlocked,
              "attacker protected-register image detected and stripped");
        check(call.value()
                      .enteredVtl1Context.protectedRegs[static_cast<std::size_t>(
                          ProtectedRegister::SecureKey)] == 0,
              "VTL1 secure key context stays canonical/isolated");
        check(core.vtlReturn(Caller::Vtl1, call.value().callId).ok(),
              "VTL_RETURN restores VTL0 context");
    }

    std::cout << "\nSecurity events audited: "
              << maskCore.events().size() + core.events().size() << '\n';
    std::cout << (g_failures == 0
                      ? "DEMO RESULT: ALL CHECKS PASSED\n"
                      : "DEMO RESULT: " + std::to_string(g_failures) +
                            " CHECK(S) FAILED\n");
    return g_failures == 0 ? 0 : 1;
}
