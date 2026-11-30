#pragma once

#include "capsule_audit/physical_memory.hpp"
#include "capsule_audit/types.hpp"

namespace capsule_audit {

struct FenceAuditResult {
    AuditStatus status = AuditStatus::Ok;
    PhysRange offending_range{};
    const char* offending_region = "";
};

// Audits every descriptor node, every data block and the declared reassembly
// staging target against the platform physical memory contract.
//
// Every audited interval must be backed and fully contained inside ordinary
// DRAM. A single-byte intersection with SMRAM/TSEG, ACPI NVS, MMIO or a
// reserved region is rejected with the corresponding violation status.
FenceAuditResult audit_fences(const PlatformLayout& layout,
                              const IPhysicalMemory& memory,
                              const SgWalkResult& walk,
                              PhysRange staging_target);

bool range_fully_in_dram(const PlatformLayout& layout,
                         PhysAddr base,
                         std::uint64_t length);

}  // namespace capsule_audit
