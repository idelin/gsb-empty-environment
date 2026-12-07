#include "vtl/memory_core.hpp"

#include <sstream>

namespace vtl {

namespace {

std::string formatGpa(uint64_t gpa) {
    std::ostringstream stream;
    stream << "0x" << std::hex << gpa;
    return stream.str();
}

std::string formatId(uint64_t id) {
    std::ostringstream stream;
    stream << id;
    return stream.str();
}

} // namespace

VtlMemoryCore::VtlMemoryCore(CoreConfig config) : config_(std::move(config)) {}

void VtlMemoryCore::recordEvent(EventKind kind, Caller actor, Vtl vtl,
                                uint64_t gpa, std::string detail) {
    events_.push_back(SecurityEvent{
        ++eventSequence_, kind, actor, vtl, gpa, std::move(detail)});
}

const FrameState* VtlMemoryCore::findFrame(uint64_t gpa) const {
    const auto it = frames_.find(alignDown(gpa, kPageSize4K));
    return it == frames_.end() ? nullptr : &it->second;
}

FrameState* VtlMemoryCore::findFrameMutable(uint64_t gpa) {
    auto it = frames_.find(alignDown(gpa, kPageSize4K));
    return it == frames_.end() ? nullptr : &it->second;
}

std::optional<FrameState> VtlMemoryCore::frameAt(uint64_t gpa) const {
    const FrameState* frame = findFrame(gpa);
    if (frame == nullptr) {
        return std::nullopt;
    }
    return *frame;
}

std::size_t VtlMemoryCore::frameCount() const { return frames_.size(); }

std::size_t VtlMemoryCore::largeRegionCount() const { return regions_.size(); }

// 将一次修改操作解析为规范 4 KiB 帧集合，并返回覆盖该范围的 2 MiB 区域。
Status VtlMemoryCore::resolveRange(uint64_t gpa, PageSize pageSize,
                                   std::vector<uint64_t>& frameBases,
                                   const LargeRegion*& region) const {
    frameBases.clear();
    region = nullptr;

    if (pageSize == PageSize::Size4K) {
        if (!isAligned(gpa, kPageSize4K)) {
            return Status::fail(ErrorCode::InvalidGpaAlignment,
                                "4 KiB operation requires a 4 KiB-aligned GPA, got " +
                                    formatGpa(gpa));
        }
        if (frames_.find(gpa) == frames_.end()) {
            return Status::fail(ErrorCode::PageNotTracked,
                                "GPA " + formatGpa(gpa) + " is not mapped");
        }
        const uint64_t regionBase = alignDown(gpa, kPageSize2M);
        const auto regionIt = regions_.find(regionBase);
        if (regionIt != regions_.end()) {
            region = &regionIt->second;
        }
        frameBases.push_back(gpa);
        return Status::success();
    }

    if (!isAligned(gpa, kPageSize2M)) {
        return Status::fail(ErrorCode::InvalidGpaAlignment,
                             "2 MiB operation requires a 2 MiB-aligned GPA, got " +
                                 formatGpa(gpa));
    }
    const auto regionIt = regions_.find(gpa);
    if (regionIt == regions_.end()) {
        return Status::fail(ErrorCode::NotLargePage,
                            "GPA " + formatGpa(gpa) +
                                " is not a mapped 2 MiB large page");
    }
    region = &regionIt->second;
    for (uint64_t index = 0; index < kFramesPerLargePage; ++index) {
        frameBases.push_back(gpa + index * kPageSize4K);
    }
    return Status::success();
}

// 单一粒度一致性闸门：未拆分大页只允许粗粒度修改；已拆分区域的 2 MiB
// 句柄是失效别名，禁止再通过它修改，防止别名状态分叉绕过屏障。
Status VtlMemoryCore::enforceGranularity(PageSize pageSize, uint64_t gpa,
                                        const LargeRegion* region) const {
    if (pageSize == PageSize::Size2M) {
        if (region != nullptr && region->split) {
            return Status::fail(
                ErrorCode::CoarseAliasSplit,
                "2 MiB alias at " + formatGpa(gpa) +
                    " has been split into 4 KiB frames; use per-frame operations");
        }
        return Status::success();
    }
    if (region != nullptr && !region->split) {
        return Status::fail(
            ErrorCode::FineGrainedOnCoarsePage,
            "GPA " + formatGpa(gpa) +
                " belongs to an unsplit 2 MiB page; split the large page before "
                "issuing a 4 KiB modification");
    }
    return Status::success();
}

Status VtlMemoryCore::map4K(uint64_t gpa, const PagePerms& vtl0Perms,
                           const PagePerms& vtl1Perms) {
    if (!isAligned(gpa, kPageSize4K)) {
        return Status::fail(ErrorCode::InvalidGpaAlignment,
                            "map4K requires a 4 KiB-aligned GPA, got " +
                                formatGpa(gpa));
    }
    if (frames_.find(gpa) != frames_.end()) {
        return Status::fail(ErrorCode::AlreadyMapped,
                            "GPA " + formatGpa(gpa) + " is already mapped");
    }

    FrameState frame;
    frame.gpa = gpa;
    frame.vtl0 = vtl0Perms;
    frame.vtl1 = vtl1Perms;
    frames_.emplace(gpa, frame);
    recordEvent(EventKind::PageMapped, Caller::Hypervisor, Vtl::Vtl0, gpa,
                "mapped 4 KiB frame");
    return Status::success();
}

Status VtlMemoryCore::map2M(uint64_t baseGpa, const PagePerms& vtl0Perms,
                           const PagePerms& vtl1Perms) {
    if (!isAligned(baseGpa, kPageSize2M)) {
        return Status::fail(ErrorCode::InvalidGpaAlignment,
                            "map2M requires a 2 MiB-aligned GPA, got " +
                                formatGpa(baseGpa));
    }
    if (regions_.find(baseGpa) != regions_.end()) {
        return Status::fail(ErrorCode::AlreadyMapped,
                            "2 MiB region at " + formatGpa(baseGpa) +
                                " is already mapped");
    }
    for (uint64_t index = 0; index < kFramesPerLargePage; ++index) {
        const uint64_t frameGpa = baseGpa + index * kPageSize4K;
        if (frames_.find(frameGpa) != frames_.end()) {
            return Status::fail(ErrorCode::AlreadyMapped,
                                "2 MiB region overlaps already mapped GPA " +
                                    formatGpa(frameGpa));
        }
    }

    LargeRegion region;
    region.base = baseGpa;
    region.split = false;
    regions_.emplace(baseGpa, region);

    for (uint64_t index = 0; index < kFramesPerLargePage; ++index) {
        FrameState frame;
        frame.gpa = baseGpa + index * kPageSize4K;
        frame.vtl0 = vtl0Perms;
        frame.vtl1 = vtl1Perms;
        frames_.emplace(frame.gpa, frame);
    }
    recordEvent(EventKind::PageMapped, Caller::Hypervisor, Vtl::Vtl0, baseGpa,
                "mapped 2 MiB large page with " +
                    std::to_string(kFramesPerLargePage) + " canonical 4 KiB frames");
    return Status::success();
}

Status VtlMemoryCore::splitLargePage(uint64_t baseGpa) {
    if (!isAligned(baseGpa, kPageSize2M)) {
        return Status::fail(ErrorCode::InvalidGpaAlignment,
                            "splitLargePage requires a 2 MiB-aligned GPA, got " +
                                formatGpa(baseGpa));
    }
    const auto regionIt = regions_.find(baseGpa);
    if (regionIt == regions_.end()) {
        return Status::fail(ErrorCode::NotLargePage,
                            "GPA " + formatGpa(baseGpa) +
                                " is not a mapped 2 MiB large page");
    }
    if (regionIt->second.split) {
        return Status::fail(ErrorCode::AlreadySplit,
                            "2 MiB page at " + formatGpa(baseGpa) +
                                " is already split");
    }

    regionIt->second.split = true;
    ++tlbGeneration_;
    regionIt->second.splitGeneration = tlbGeneration_;
    recordEvent(
        EventKind::LargePageSplit, Caller::Hypervisor, Vtl::Vtl0, baseGpa,
        "split into " + std::to_string(kFramesPerLargePage) +
            " 4 KiB frames; inherited permissions/mask and invalidated coarse "
            "TLB alias (generation " +
            std::to_string(tlbGeneration_) + ")");
    return Status::success();
}

bool VtlMemoryCore::isLargePageSplit(uint64_t baseGpa) const {
    const auto it = regions_.find(baseGpa);
    return it != regions_.end() && it->second.split;
}

Status VtlMemoryCore::modifyVtlProtectionMask(Caller caller, uint64_t gpa,
                                              PageSize pageSize,
                                              ProtectionMask mask) {
    if (caller != Caller::Vtl1) {
        recordEvent(EventKind::SecurityViolation, caller, Vtl::Vtl1, gpa,
                    "VTL0/non-VTL1 caller attempted HvModifyVtlProtectionMask");
        return Status::fail(
            ErrorCode::InsufficientPrivilege,
            "HvModifyVtlProtectionMask is restricted to the high-trust VTL1; "
            "VTL0 must not tighten or alter VTL1 protection policy");
    }

    std::vector<uint64_t> frameBases;
    const LargeRegion* region = nullptr;
    Status resolved = resolveRange(gpa, pageSize, frameBases, region);
    if (!resolved.ok()) {
        return resolved;
    }
    Status granularity = enforceGranularity(pageSize, gpa, region);
    if (!granularity.ok()) {
        recordEvent(EventKind::SecurityViolation, caller, Vtl::Vtl0, gpa,
                    std::string("protection mask rejected: ") +
                        errorCodeName(granularity.code()));
        return granularity;
    }

    for (uint64_t frameGpa : frameBases) {
        frames_.at(frameGpa).mask = mask;
    }
    recordEvent(
        EventKind::ProtectionMaskModified, Caller::Vtl1, Vtl::Vtl0, gpa,
        std::string("VTL1 set protection mask ") + protectionMaskName(mask) +
            " on " + std::to_string(frameBases.size()) + " frame(s)");
    return Status::success();
}

Status VtlMemoryCore::modifyPermissions(Caller caller, uint64_t gpa,
                                       PageSize pageSize, TargetVtl target,
                                       const PagePerms& perms) {
    std::vector<uint64_t> frameBases;
    const LargeRegion* region = nullptr;
    Status resolved = resolveRange(gpa, pageSize, frameBases, region);
    if (!resolved.ok()) {
        return resolved;
    }
    Status granularity = enforceGranularity(pageSize, gpa, region);
    if (!granularity.ok()) {
        return granularity;
    }

    // 边界 1：VTL0 不得修改 VTL1 的二级转换权限，更不得向 VTL1 注入
    // 任何可执行映射。
    if (target == TargetVtl::Vtl1 && caller == Caller::Vtl0) {
        const bool requestsExecutable =
            perms.kernelExecute || perms.userExecute;
        const ErrorCode code = requestsExecutable
                                   ? ErrorCode::Vtl1ExecInjectionDenied
                                   : ErrorCode::CrossVtlModification;
        recordEvent(EventKind::SecurityViolation, Caller::Vtl0, Vtl::Vtl1, gpa,
                    std::string("VTL0 attempted to modify VTL1 permissions ") +
                        perms.toString() +
                        (requestsExecutable ? " (executable injection)" : ""));
        return Status::fail(
            code,
            requestsExecutable
                ? "VTL0 must not request executable mappings inside VTL1"
                : "VTL0 must not modify VTL1 second-level translation permissions");
    }

    if (target == TargetVtl::Vtl0) {
        // 边界 2：已被 VTL1 掩码保护（收紧于默认 ReadWrite）的页，
        // VTL0 无权修改其任何属性，即使修改方向是自我收紧也一律拒绝。
        if (caller == Caller::Vtl0) {
            for (uint64_t frameGpa : frameBases) {
                const FrameState& frame = frames_.at(frameGpa);
                if (frame.mask != ProtectionMask::ReadWrite) {
                    recordEvent(
                        EventKind::SecurityViolation, Caller::Vtl0, Vtl::Vtl0,
                        frameGpa,
                        std::string("VTL0 attempted to modify attributes of a "
                                    "VTL1-protected page (mask=") +
                            protectionMaskName(frame.mask) + ")");
                    return Status::fail(
                        ErrorCode::ProtectedByVtl1,
                        "GPA " + formatGpa(frameGpa) +
                            " is protected by VTL1 mask " +
                            protectionMaskName(frame.mask) +
                            "; VTL0 cannot modify its page attributes");
                }
            }
        }

        // HVCI 生命周期锁：内核可执行态的回退只能走
        // revokeKernelExec -> flushTlb -> restoreWritable 协议。
        if (config_.hvciEnabled) {
            for (uint64_t frameGpa : frameBases) {
                const FrameState& frame = frames_.at(frameGpa);
                if (frame.hvci == HvciState::ExecAuthorized) {
                    return Status::fail(
                        ErrorCode::HvciExecLocked,
                        "GPA " + formatGpa(frameGpa) +
                            " is in signature-authorized VTL0 kernel-exec state; "
                            "revoke the grant and flush the TLB before restoring "
                            "writable state");
                }
                if (frame.hvci == HvciState::Revoked) {
                    if (frame.flushPending) {
                        return Status::fail(
                            ErrorCode::TlbFlushRequired,
                            "GPA " + formatGpa(frameGpa) +
                                " was revoked but its TLB has not been flushed");
                    }
                    return Status::fail(
                        ErrorCode::HvciExecLocked,
                        "GPA " + formatGpa(frameGpa) +
                            " is revoked; use restoreWritable to return it to "
                            "the writable state");
                }
            }

            // 不变量 I：任何 GPA 不得同时具备 VTL0 可写与 VTL0 内核执行。
            if (perms.write && perms.kernelExecute) {
                recordEvent(EventKind::SecurityViolation, caller, Vtl::Vtl0,
                            gpa,
                            "HVCI W^X violation: requested VTL0 perms " +
                                perms.toString() +
                                " combine write and kernel-execute");
                return Status::fail(
                    ErrorCode::HvciWxViolation,
                    "HVCI forbids a GPA from simultaneously having VTL0 write "
                    "and VTL0 kernel-execute permissions");
            }
        }
    }

    for (uint64_t frameGpa : frameBases) {
        if (target == TargetVtl::Vtl0) {
            frames_.at(frameGpa).vtl0 = perms;
        } else {
            frames_.at(frameGpa).vtl1 = perms;
        }
    }

    recordEvent(EventKind::PermissionsModified, caller,
                target == TargetVtl::Vtl0 ? Vtl::Vtl0 : Vtl::Vtl1, gpa,
                std::string("target=") +
                    (target == TargetVtl::Vtl0 ? "VTL0" : "VTL1") +
                    " perms=" + perms.toString() +
                    " frames=" + std::to_string(frameBases.size()));
    return Status::success();
}

Result<bool> VtlMemoryCore::checkAccess(uint64_t gpa, Vtl vtl,
                                        Access access) const {
    const FrameState* frame = findFrame(gpa);
    if (frame == nullptr) {
        return Result<bool>::fail(Status::fail(
            ErrorCode::PageNotTracked,
            "GPA " + formatGpa(gpa) + " is not mapped"));
    }
    if (vtl == Vtl::Vtl1) {
        return Result<bool>::ok(frame->vtl1.allows(access));
    }
    const PagePerms effective =
        frame->vtl0.intersect(maskPerms(frame->mask));
    return Result<bool>::ok(effective.allows(access));
}

Result<PagePerms> VtlMemoryCore::effectiveVtl0Permissions(uint64_t gpa) const {
    const FrameState* frame = findFrame(gpa);
    if (frame == nullptr) {
        return Result<PagePerms>::fail(Status::fail(
            ErrorCode::PageNotTracked,
            "GPA " + formatGpa(gpa) + " is not mapped"));
    }
    return Result<PagePerms>::ok(frame->vtl0.intersect(maskPerms(frame->mask)));
}

void VtlMemoryCore::setHvciEnabled(bool enabled) { config_.hvciEnabled = enabled; }

bool VtlMemoryCore::hvciEnabled() const { return config_.hvciEnabled; }

void VtlMemoryCore::trustSignatureDigest(const Sha256Digest& digest) {
    signatureAuthority_.trustDigest(digest);
}

Status VtlMemoryCore::authorizeKernelExec(uint64_t gpa,
                                          const std::vector<uint8_t>& code,
                                          const Sha256Digest& signedDigest) {
    if (!config_.hvciEnabled) {
        return Status::fail(ErrorCode::InvalidArgument,
                            "kernel-exec authorization is only enforced in HVCI "
                            "mode");
    }

    std::vector<uint64_t> frameBases;
    const LargeRegion* region = nullptr;
    Status resolved = resolveRange(gpa, PageSize::Size4K, frameBases, region);
    if (!resolved.ok()) {
        return resolved;
    }
    Status granularity = enforceGranularity(PageSize::Size4K, gpa, region);
    if (!granularity.ok()) {
        return granularity;
    }

    const uint64_t frameGpa = frameBases.front();
    FrameState& frame = frames_.at(frameGpa);
    if (frame.hvci == HvciState::ExecAuthorized) {
        return Status::fail(ErrorCode::HvciExecLocked,
                            "GPA " + formatGpa(frameGpa) +
                                " is already in the kernel-exec authorized state");
    }
    if (frame.hvci == HvciState::Revoked) {
        return Status::fail(ErrorCode::HvciExecLocked,
                            "GPA " + formatGpa(frameGpa) +
                                " was revoked; restore writable state before "
                                "re-authorization");
    }

    Status verified = signatureAuthority_.verify(code, signedDigest);
    if (!verified.ok()) {
        recordEvent(EventKind::SecurityViolation, Caller::Hypervisor, Vtl::Vtl0,
                    frameGpa, "HVCI signature check failed: " +
                                  verified.message());
        return verified;
    }

    // 原子地进入 W^X 的 X 态：置内核执行、清写位。
    frame.vtl0.kernelExecute = true;
    frame.vtl0.write = false;
    frame.hvci = HvciState::ExecAuthorized;
    frame.flushPending = true; // 旧的可写翻译缓存需要失效
    recordEvent(EventKind::KernelExecAuthorized, Caller::Hypervisor, Vtl::Vtl0,
                frameGpa,
                "signature " + toHex(signedDigest).substr(0, 16) +
                    "... trusted; VTL0 kernel-exec granted and write cleared");
    return Status::success();
}

Status VtlMemoryCore::revokeKernelExec(uint64_t gpa) {
    std::vector<uint64_t> frameBases;
    const LargeRegion* region = nullptr;
    Status resolved = resolveRange(gpa, PageSize::Size4K, frameBases, region);
    if (!resolved.ok()) {
        return resolved;
    }
    Status granularity = enforceGranularity(PageSize::Size4K, gpa, region);
    if (!granularity.ok()) {
        return granularity;
    }

    const uint64_t frameGpa = frameBases.front();
    FrameState& frame = frames_.at(frameGpa);
    if (frame.hvci != HvciState::ExecAuthorized) {
        return Status::fail(ErrorCode::InvalidArgument,
                            "GPA " + formatGpa(frameGpa) +
                                " is not in ExecAuthorized state");
    }

    frame.vtl0.kernelExecute = false;
    frame.hvci = HvciState::Revoked;
    frame.flushPending = true;
    recordEvent(EventKind::KernelExecRevoked, Caller::Hypervisor, Vtl::Vtl0,
                frameGpa,
                "kernel-exec grant revoked; TLB invalidation required before "
                "writable restore");
    return Status::success();
}

Status VtlMemoryCore::flushTlb(uint64_t gpa) {
    const FrameState* existing = findFrame(gpa);
    if (existing == nullptr) {
        return Status::fail(ErrorCode::PageNotTracked,
                            "cannot flush TLB for unmapped GPA " + formatGpa(gpa));
    }
    const uint64_t frameGpa = alignDown(gpa, kPageSize4K);
    ++tlbGeneration_;
    FrameState& frame = frames_.at(frameGpa);
    frame.flushPending = false;
    frame.lastFlushGeneration = tlbGeneration_;
    recordEvent(EventKind::TlbFlushed, Caller::Hypervisor, Vtl::Vtl0, frameGpa,
                "TLB entries invalidated for frame; generation " +
                    std::to_string(tlbGeneration_));
    return Status::success();
}

Status VtlMemoryCore::flushTlbAll() {
    ++tlbGeneration_;
    for (auto& entry : frames_) {
        entry.second.flushPending = false;
        entry.second.lastFlushGeneration = tlbGeneration_;
    }
    recordEvent(EventKind::TlbFlushed, Caller::Hypervisor, Vtl::Vtl0, 0,
                "global TLB invalidation; generation " +
                    std::to_string(tlbGeneration_) + " covering " +
                    std::to_string(frames_.size()) + " frames");
    return Status::success();
}

bool VtlMemoryCore::tlbFlushPending(uint64_t gpa) const {
    const FrameState* frame = findFrame(gpa);
    return frame != nullptr && frame->flushPending;
}

Status VtlMemoryCore::restoreWritable(uint64_t gpa) {
    std::vector<uint64_t> frameBases;
    const LargeRegion* region = nullptr;
    Status resolved = resolveRange(gpa, PageSize::Size4K, frameBases, region);
    if (!resolved.ok()) {
        return resolved;
    }
    Status granularity = enforceGranularity(PageSize::Size4K, gpa, region);
    if (!granularity.ok()) {
        return granularity;
    }

    const uint64_t frameGpa = frameBases.front();
    FrameState& frame = frames_.at(frameGpa);
    if (frame.hvci == HvciState::ExecAuthorized) {
        return Status::fail(ErrorCode::HvciExecLocked,
                            "GPA " + formatGpa(frameGpa) +
                                " still holds an authorized kernel-exec grant; "
                                "call revokeKernelExec first");
    }
    if (frame.hvci == HvciState::Writable) {
        return Status::fail(ErrorCode::InvalidArgument,
                            "GPA " + formatGpa(frameGpa) +
                                " is already in writable state");
    }
    if (frame.flushPending) {
        return Status::fail(ErrorCode::TlbFlushRequired,
                            "GPA " + formatGpa(frameGpa) +
                                " requires an explicit TLB flush after revocation");
    }

    frame.vtl0.write = true;
    frame.vtl0.kernelExecute = false;
    frame.hvci = HvciState::Writable;
    recordEvent(EventKind::WritableRestored, Caller::Hypervisor, Vtl::Vtl0,
                frameGpa,
                "writable state restored after revocation and TLB flush");
    return Status::success();
}

std::vector<InvariantViolation> VtlMemoryCore::auditHvciInvariants() const {
    std::vector<InvariantViolation> violations;
    for (const auto& entry : frames_) {
        const FrameState& frame = entry.second;
        if (config_.hvciEnabled && frame.vtl0.write &&
            frame.vtl0.kernelExecute) {
            violations.push_back(InvariantViolation{
                frame.gpa, "HVCI-W^X",
                "GPA simultaneously carries VTL0 write and kernel-execute"});
        }
        if (frame.hvci == HvciState::ExecAuthorized &&
            !(frame.vtl0.kernelExecute && !frame.vtl0.write)) {
            violations.push_back(InvariantViolation{
                frame.gpa, "HVCI-Lifecycle",
                "ExecAuthorized state is inconsistent with the W^X permission bits"});
        }
        if (frame.hvci == HvciState::Revoked && frame.vtl0.kernelExecute) {
            violations.push_back(InvariantViolation{
                frame.gpa, "HVCI-Lifecycle",
                "Revoked page still carries the VTL0 kernel-execute bit"});
        }
    }
    return violations;
}

Status VtlMemoryCore::registerVtl1Entry(Caller caller, uint64_t entryGpa) {
    if (caller == Caller::Vtl0) {
        recordEvent(EventKind::SecurityViolation, Caller::Vtl0, Vtl::Vtl1,
                    entryGpa, "VTL0 attempted to register a VTL1 entry point");
        return Status::fail(ErrorCode::InsufficientPrivilege,
                            "only VTL1/hypervisor may register VTL1 entry points");
    }
    if (!isAligned(entryGpa, config_.entryAlignment)) {
        recordEvent(EventKind::CallRejected, caller, Vtl::Vtl1, entryGpa,
                    "VTL1 entry point is not aligned to " +
                        std::to_string(config_.entryAlignment));
        return Status::fail(ErrorCode::EntryMisaligned,
                            "VTL1 entry GPA " + formatGpa(entryGpa) +
                                " is not aligned to " +
                                std::to_string(config_.entryAlignment));
    }
    if (frames_.find(entryGpa) == frames_.end()) {
        return Status::fail(ErrorCode::PageNotTracked,
                            "VTL1 entry GPA " + formatGpa(entryGpa) +
                                " is not mapped");
    }

    entryWhitelist_.insert(entryGpa);
    recordEvent(EventKind::EntryRegistered, caller, Vtl::Vtl1, entryGpa,
                "VTL1 entry point whitelisted");
    return Status::success();
}

bool VtlMemoryCore::isWhitelistedEntry(uint64_t entryGpa) const {
    return entryWhitelist_.find(entryGpa) != entryWhitelist_.end();
}

Status VtlMemoryCore::setProtectedRegister(Caller caller, Vtl vtl,
                                           ProtectedRegister reg,
                                           uint64_t value) {
    const bool allowed =
        caller == Caller::Hypervisor ||
        (caller == Caller::Vtl1 && vtl == Vtl::Vtl1);
    if (!allowed) {
        recordEvent(EventKind::ProtectedRegisterDenied, caller, vtl, 0,
                    std::string("caller attempted to configure protected register ") +
                        protectedRegisterName(reg));
        return Status::fail(ErrorCode::ProtectedRegisterDenied,
                            "protected register context is owned by VTL1/hypervisor "
                            "and cannot be configured by VTL0");
    }
    CpuContext& context = (vtl == Vtl::Vtl0) ? vtl0Context_ : vtl1Context_;
    context.protectedRegs[static_cast<std::size_t>(reg)] = value;
    return Status::success();
}

Result<uint64_t> VtlMemoryCore::readProtectedRegister(Caller caller, Vtl vtl,
                                                      ProtectedRegister reg) const {
    if (caller == Caller::Vtl0 && vtl == Vtl::Vtl1) {
        return Result<uint64_t>::fail(Status::fail(
            ErrorCode::ProtectedRegisterDenied,
            "VTL0 must not read VTL1 protected register " +
                std::string(protectedRegisterName(reg))));
    }
    const CpuContext& context = (vtl == Vtl::Vtl0) ? vtl0Context_ : vtl1Context_;
    return Result<uint64_t>::ok(
        context.protectedRegs[static_cast<std::size_t>(reg)]);
}

Result<VtlCallOutcome> VtlMemoryCore::callVtl1(const VtlCallRequest& request) {
    if (activeSession_.has_value()) {
        recordEvent(EventKind::CallRejected, Caller::Vtl0, Vtl::Vtl1,
                    request.targetGpa,
                    "VTL_CALL rejected: a VTL_CALL session is already active");
        return Result<VtlCallOutcome>::fail(Status::fail(
            ErrorCode::VtlCallAlreadyActive,
            "nested VTL_CALL is not supported; complete VTL_RETURN first"));
    }

    if (!isAligned(request.targetGpa, config_.entryAlignment)) {
        recordEvent(EventKind::CallRejected, Caller::Vtl0, Vtl::Vtl1,
                    request.targetGpa, "unaligned VTL1 entry target");
        return Result<VtlCallOutcome>::fail(Status::fail(
            ErrorCode::EntryMisaligned,
            "VTL_CALL target " + formatGpa(request.targetGpa) +
                " is not aligned to the VTL1 entry boundary"));
    }

    if (entryWhitelist_.find(request.targetGpa) == entryWhitelist_.end()) {
        recordEvent(EventKind::CallRejected, Caller::Vtl0, Vtl::Vtl1,
                    request.targetGpa,
                    "VTL_CALL target is not in the VTL1 entry whitelist");
        return Result<VtlCallOutcome>::fail(Status::fail(
            ErrorCode::EntryNotWhitelisted,
            "VTL_CALL target " + formatGpa(request.targetGpa) +
                " is not a whitelisted VTL1 entry point"));
    }

    const FrameState* targetFrame = findFrame(request.targetGpa);
    if (targetFrame == nullptr) {
        return Result<VtlCallOutcome>::fail(Status::fail(
            ErrorCode::PageNotTracked,
            "whitelisted entry GPA " + formatGpa(request.targetGpa) +
                " has no backing frame"));
    }
    if (!targetFrame->vtl1.kernelExecute) {
        recordEvent(EventKind::CallRejected, Caller::Vtl0, Vtl::Vtl1,
                    request.targetGpa,
                    "whitelisted entry page lacks VTL1 kernel-execute permission");
        return Result<VtlCallOutcome>::fail(Status::fail(
            ErrorCode::EntryNotExecutable,
            "VTL1 entry page " + formatGpa(request.targetGpa) +
                " does not carry VTL1 kernel-execute permission"));
    }

    bool protectedInjection = false;
    for (uint64_t value : request.callerContext.protectedRegs) {
        if (value != 0) {
            protectedInjection = true;
            break;
        }
    }

    VtlCallOutcome outcome;
    outcome.callId = nextCallId_++;
    outcome.targetGpa = request.targetGpa;
    outcome.protectedInjectionBlocked = protectedInjection;

    // 保存 VTL0 上下文：GPR/返回地址来自调用帧，但受保护寄存器一律使用
    //  hypervisor 持有的规范 VTL0 上下文，绝不采纳请求中的镜像。
    CpuContext savedVtl0 = vtl0Context_;
    savedVtl0.gpr = request.callerContext.gpr;
    savedVtl0.rip = request.returnRip != 0 ? request.returnRip
                                           : request.callerContext.rip;

    // 进入 VTL1：以规范 VTL1 受保护上下文为基础，仅把调用 ABI 的 GPR
    // 参数传递进去；CR3/CR4/MSR/安全密钥等受保护寄存器保持隔离。
    CpuContext enteredVtl1 = vtl1Context_;
    enteredVtl1.rip = request.targetGpa;
    enteredVtl1.gpr = request.callerContext.gpr;

    outcome.savedVtl0Context = savedVtl0;
    outcome.enteredVtl1Context = enteredVtl1;
    activeSession_ = CallSession{outcome.callId, request.targetGpa, savedVtl0};

    recordEvent(EventKind::CallAccepted, Caller::Vtl0, Vtl::Vtl1,
                request.targetGpa,
                "VTL_CALL accepted session=" + formatId(outcome.callId));
    if (protectedInjection) {
        recordEvent(EventKind::ProtectedRegisterInjectionBlocked, Caller::Vtl0,
                    Vtl::Vtl1, request.targetGpa,
                    "caller-supplied protected register image was stripped; "
                    "canonical VTL1 protected context retained");
    }
    return Result<VtlCallOutcome>::ok(outcome);
}

Result<CpuContext> VtlMemoryCore::vtlReturn(Caller caller, uint64_t sessionId) {
    if (caller != Caller::Vtl1) {
        recordEvent(EventKind::SecurityViolation, caller, Vtl::Vtl0, 0,
                    "non-VTL1 caller attempted VTL_RETURN");
        return Result<CpuContext>::fail(Status::fail(
            ErrorCode::InsufficientPrivilege,
            "VTL_RETURN is executed by the VTL1 secure kernel"));
    }
    if (!activeSession_.has_value()) {
        recordEvent(EventKind::CallRejected, Caller::Vtl1, Vtl::Vtl0, 0,
                    "VTL_RETURN without an active VTL_CALL session");
        return Result<CpuContext>::fail(Status::fail(
            ErrorCode::NoActiveVtlCall,
            "there is no active VTL_CALL session to return from"));
    }
    if (activeSession_->id != sessionId) {
        return Result<CpuContext>::fail(Status::fail(
            ErrorCode::InvalidVtlReturn,
            "VTL_RETURN session id " + formatId(sessionId) +
                " does not match active session " +
                formatId(activeSession_->id)));
    }

    CpuContext restoredVtl0 = activeSession_->savedVtl0;
    recordEvent(EventKind::VtlReturned, Caller::Vtl1, Vtl::Vtl0,
                activeSession_->targetGpa,
                "VTL_RETURN completed session=" + formatId(sessionId) +
                    "; VTL0 context restored");
    activeSession_.reset();
    return Result<CpuContext>::ok(restoredVtl0);
}

std::optional<uint64_t> VtlMemoryCore::activeCallId() const {
    if (!activeSession_.has_value()) {
        return std::nullopt;
    }
    return activeSession_->id;
}

std::vector<SecurityEvent> VtlMemoryCore::eventsOf(EventKind kind) const {
    std::vector<SecurityEvent> matched;
    for (const SecurityEvent& event : events_) {
        if (event.kind == kind) {
            matched.push_back(event);
        }
    }
    return matched;
}

} // namespace vtl
