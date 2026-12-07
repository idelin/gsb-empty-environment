#pragma once

#include "vtl/context.hpp"
#include "vtl/error.hpp"
#include "vtl/permissions.hpp"
#include "vtl/sha256.hpp"
#include "vtl/types.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace vtl {

struct CoreConfig {
    bool hvciEnabled = true;
    uint64_t entryAlignment = kPageSize4K;
};

// 单个 4 KiB 规范帧的完整状态。2 MiB 大页由 512 个连续规范帧组成，
// 未拆分时所有粗粒度操作原子地作用于整组帧；拆分后仅允许 4 KiB 操作。
struct FrameState {
    uint64_t gpa = 0;
    PagePerms vtl0;
    PagePerms vtl1;
    ProtectionMask mask = ProtectionMask::ReadWrite;
    HvciState hvci = HvciState::Writable;
    bool flushPending = false;
    uint64_t lastFlushGeneration = 0;
};

struct LargeRegion {
    uint64_t base = 0; // 2 MiB 对齐的 GPA
    bool split = false;
    uint64_t splitGeneration = 0;
};

struct InvariantViolation {
    uint64_t gpa = 0;
    std::string rule;
    std::string detail;
};

// VTL 内存隔离仿真核心：维护 GPA 页表权限、VTL1 保护掩码、
// HVCI W^X 生命周期、TLB 刷新协议以及 VTL_CALL/VTL_RETURN 屏障。
class VtlMemoryCore {
public:
    explicit VtlMemoryCore(CoreConfig config = CoreConfig{});

    // ---- 拓扑与页映射（仿真平台 / hypervisor 装载状态）----
    Status map4K(uint64_t gpa, const PagePerms& vtl0Perms,
                 const PagePerms& vtl1Perms);
    Status map2M(uint64_t baseGpa, const PagePerms& vtl0Perms,
                 const PagePerms& vtl1Perms);
    Status splitLargePage(uint64_t baseGpa);

    bool isLargePageSplit(uint64_t baseGpa) const;
    std::optional<FrameState> frameAt(uint64_t gpa) const;
    std::size_t frameCount() const;
    std::size_t largeRegionCount() const;
    const std::map<uint64_t, FrameState>& frames() const { return frames_; }

    // ---- HvModifyVtlProtectionMask 等价操作：仅 VTL1 ----
    Status modifyVtlProtectionMask(Caller caller, uint64_t gpa,
                                  PageSize pageSize, ProtectionMask mask);

    // ---- VTL0/VTL1 二级地址转换权限修改（含跨域边界与 HVCI 闸门）----
    Status modifyPermissions(Caller caller, uint64_t gpa, PageSize pageSize,
                            TargetVtl target, const PagePerms& perms);

    // ---- 权限查询与访问判定（掩码与 SLAT 按位压制）----
    Result<bool> checkAccess(uint64_t gpa, Vtl vtl, Access access) const;
    Result<PagePerms> effectiveVtl0Permissions(uint64_t gpa) const;

    // ---- HVCI 严格 W^X 生命周期 ----
    void setHvciEnabled(bool enabled);
    bool hvciEnabled() const;
    void trustSignatureDigest(const Sha256Digest& digest);
    Status authorizeKernelExec(uint64_t gpa, const std::vector<uint8_t>& code,
                              const Sha256Digest& signedDigest);
    Status revokeKernelExec(uint64_t gpa);
    Status flushTlb(uint64_t gpa);
    Status flushTlbAll();
    bool tlbFlushPending(uint64_t gpa) const;
    uint64_t tlbGeneration() const { return tlbGeneration_; }
    Status restoreWritable(uint64_t gpa);
    std::vector<InvariantViolation> auditHvciInvariants() const;

    // ---- VTL_CALL / VTL_RETURN 跨域屏障 ----
    Status registerVtl1Entry(Caller caller, uint64_t entryGpa);
    bool isWhitelistedEntry(uint64_t entryGpa) const;
    Status setProtectedRegister(Caller caller, Vtl vtl,
                                ProtectedRegister reg, uint64_t value);
    Result<uint64_t> readProtectedRegister(Caller caller, Vtl vtl,
                                           ProtectedRegister reg) const;
    Result<VtlCallOutcome> callVtl1(const VtlCallRequest& request);
    Result<CpuContext> vtlReturn(Caller caller, uint64_t sessionId);
    std::optional<uint64_t> activeCallId() const;

    // ---- 安全审计事件流 ----
    const std::vector<SecurityEvent>& events() const { return events_; }
    std::vector<SecurityEvent> eventsOf(EventKind kind) const;
    void clearEvents() { events_.clear(); }

private:
    struct CallSession {
        uint64_t id = 0;
        uint64_t targetGpa = 0;
        CpuContext savedVtl0;
    };

    const FrameState* findFrame(uint64_t gpa) const;
    FrameState* findFrameMutable(uint64_t gpa);
    Status resolveRange(uint64_t gpa, PageSize pageSize,
                        std::vector<uint64_t>& frameBases,
                        const LargeRegion*& region) const;
    Status enforceGranularity(PageSize pageSize, uint64_t gpa,
                              const LargeRegion* region) const;
    void recordEvent(EventKind kind, Caller actor, Vtl vtl, uint64_t gpa,
                     std::string detail);

    CoreConfig config_;
    std::map<uint64_t, FrameState> frames_;
    std::map<uint64_t, LargeRegion> regions_;
    std::set<uint64_t> entryWhitelist_;
    CpuContext vtl0Context_;
    CpuContext vtl1Context_;
    SignatureAuthority signatureAuthority_;
    std::vector<SecurityEvent> events_;
    uint64_t eventSequence_ = 0;
    uint64_t tlbGeneration_ = 0;
    uint64_t nextCallId_ = 1;
    std::optional<CallSession> activeSession_;
};

} // namespace vtl
