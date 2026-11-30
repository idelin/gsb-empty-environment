#pragma once

#include <vector>

#include "capsule_audit/capsule_audit.hpp"
#include "capsule_audit/fence_audit.hpp"
#include "capsule_audit/physical_memory.hpp"
#include "capsule_audit/sg_walker.hpp"
#include "capsule_audit/types.hpp"

namespace capsule_audit {

struct CapsuleAuditRequest {
    const IPhysicalMemory* memory = nullptr;
    const PlatformLayout* layout = nullptr;
    PhysAddr root_sg_address = 0;
    PhysRange staging_target{};
    std::vector<Guid> allowed_guids;
    AuditPolicy policy{};
};

struct CapsuleAuditResult {
    AuditStatus status = AuditStatus::InvalidArgument;
    SgWalkResult walk;
    FenceAuditResult fence;
    CapsuleAuditReport capsule;
    std::vector<std::uint8_t> reassembled_capsule;
};

// Runs the full static audit pipeline:
//   1. physical SG-chain traversal (cycles, wrap-around, overlap, limits)
//   2. SMRAM/TSEG/MMIO/DRAM isolation fences
//   3. capsule/FMP header and payload conservation validation
// On success, reassembled_capsule contains the logically contiguous bytes.
CapsuleAuditResult audit_update_capsule(const CapsuleAuditRequest& request);

}  // namespace capsule_audit
