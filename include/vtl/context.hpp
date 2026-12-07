#pragma once

#include "vtl/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace vtl {

// 跨域切换时必须隔离的受保护寄存器（VTL1 私有上下文）。
enum class ProtectedRegister : uint8_t {
    Cr3 = 0,
    Cr4 = 1,
    MsrStar = 2,
    SecureKey = 3,
    Count = 4,
};

inline const char* protectedRegisterName(ProtectedRegister reg) {
    switch (reg) {
    case ProtectedRegister::Cr3: return "CR3";
    case ProtectedRegister::Cr4: return "CR4";
    case ProtectedRegister::MsrStar: return "MSR_STAR";
    case ProtectedRegister::SecureKey: return "SECURE_KEY";
    case ProtectedRegister::Count: break;
    }
    return "UNKNOWN";
}

// 通用寄存器 ABI（VTL_CALL 调用参数可经 GPR 传递）。
enum GprIndex {
    GPR_RAX = 0,
    GPR_RCX,
    GPR_RDX,
    GPR_RBX,
    GPR_RSP,
    GPR_RBP,
    GPR_RSI,
    GPR_RDI,
    GPR_R8,
    GPR_R9,
    GPR_R10,
    GPR_R11,
    GPR_R12,
    GPR_R13,
    GPR_R14,
    GPR_R15,
    GPR_COUNT = 16,
};

struct CpuContext {
    std::array<uint64_t, GPR_COUNT> gpr{};
    uint64_t rip = 0;
    uint64_t rflags = 0x2ULL;
    std::array<uint64_t, static_cast<std::size_t>(ProtectedRegister::Count)>
        protectedRegs{};

    bool operator==(const CpuContext& other) const {
        return gpr == other.gpr && rip == other.rip && rflags == other.rflags &&
               protectedRegs == other.protectedRegs;
    }

    bool operator!=(const CpuContext& other) const { return !(*this == other); }
};

// VTL0 -> VTL1 跨域调用请求。callerContext.protectedRegs 若被填写，
// 视为恶意的受保护上下文注入尝试，核心会剥离并记录审计事件。
struct VtlCallRequest {
    uint64_t targetGpa = 0;
    uint64_t returnRip = 0;
    CpuContext callerContext;
};

struct VtlCallOutcome {
    uint64_t callId = 0;
    uint64_t targetGpa = 0;
    bool protectedInjectionBlocked = false;
    CpuContext enteredVtl1Context; // 实际进入 VTL1 时使用的隔离上下文
    CpuContext savedVtl0Context;   // 为 VTL_RETURN 保存的 VTL0 上下文
};

enum class EventKind : uint8_t {
    PageMapped,
    LargePageSplit,
    ProtectionMaskModified,
    PermissionsModified,
    TlbFlushed,
    KernelExecAuthorized,
    KernelExecRevoked,
    WritableRestored,
    EntryRegistered,
    CallAccepted,
    CallRejected,
    VtlReturned,
    ProtectedRegisterInjectionBlocked,
    ProtectedRegisterDenied,
    SecurityViolation,
};

inline const char* eventKindName(EventKind kind) {
    switch (kind) {
    case EventKind::PageMapped: return "PageMapped";
    case EventKind::LargePageSplit: return "LargePageSplit";
    case EventKind::ProtectionMaskModified: return "ProtectionMaskModified";
    case EventKind::PermissionsModified: return "PermissionsModified";
    case EventKind::TlbFlushed: return "TlbFlushed";
    case EventKind::KernelExecAuthorized: return "KernelExecAuthorized";
    case EventKind::KernelExecRevoked: return "KernelExecRevoked";
    case EventKind::WritableRestored: return "WritableRestored";
    case EventKind::EntryRegistered: return "EntryRegistered";
    case EventKind::CallAccepted: return "CallAccepted";
    case EventKind::CallRejected: return "CallRejected";
    case EventKind::VtlReturned: return "VtlReturned";
    case EventKind::ProtectedRegisterInjectionBlocked:
        return "ProtectedRegisterInjectionBlocked";
    case EventKind::ProtectedRegisterDenied: return "ProtectedRegisterDenied";
    case EventKind::SecurityViolation: return "SecurityViolation";
    }
    return "Unknown";
}

struct SecurityEvent {
    uint64_t sequence = 0;
    EventKind kind = EventKind::SecurityViolation;
    Caller actor = Caller::Hypervisor;
    Vtl vtl = Vtl::Vtl0;
    uint64_t gpa = 0;
    std::string detail;
};

} // namespace vtl
