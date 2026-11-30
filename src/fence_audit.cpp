#include "capsule_audit/fence_audit.hpp"

namespace capsule_audit {

namespace {

AuditStatus violation_for_region(RegionType type) {
    switch (type) {
        case RegionType::Smram:
            return AuditStatus::SmramOverlapViolation;
        case RegionType::Mmio:
            return AuditStatus::MmioOverlapViolation;
        case RegionType::AcpiNvs:
            return AuditStatus::AcpiNvsOverlapViolation;
        case RegionType::Reserved:
            return AuditStatus::ReservedOverlapViolation;
        case RegionType::Dram:
            return AuditStatus::Ok;
    }
    return AuditStatus::ReservedOverlapViolation;
}

}  // namespace

bool range_fully_in_dram(const PlatformLayout& layout,
                         PhysAddr base,
                         std::uint64_t length) {
    if (length == 0) {
        return true;
    }

    PhysAddr end = 0;
    if (!add_checked(base, length, end)) {
        return false;
    }

    PhysAddr cursor = base;
    while (cursor < end) {
        PhysAddr advanced_to = cursor;
        for (const MemoryRegion& region : layout.regions) {
            if (region.type != RegionType::Dram ||
                region.range.length == 0) {
                continue;
            }
            PhysAddr region_end = region.range.base + region.range.length;
            if (cursor >= region.range.base && cursor < region_end) {
                advanced_to = region_end > advanced_to ? region_end
                                                       : advanced_to;
            }
        }
        if (advanced_to == cursor) {
            return false;
        }
        cursor = advanced_to;
    }
    return true;
}

FenceAuditResult audit_fences(const PlatformLayout& layout,
                              const IPhysicalMemory& memory,
                              const SgWalkResult& walk,
                              PhysRange staging_target) {
    auto check_range = [&](const PhysRange& range) -> FenceAuditResult {
        FenceAuditResult result;
        if (range.length == 0) {
            return result;
        }

        PhysAddr range_end = 0;
        if (!add_checked(range.base, range.length, range_end)) {
            result.status = AuditStatus::SgAddressWrap;
            result.offending_range = range;
            return result;
        }

        // Evaluate the platform layout contract first so that confidential or
        // MMIO regions are rejected even when the snapshot view cannot expose
        // their contents.
        for (const MemoryRegion& region : layout.regions) {
            if (ranges_overlap(range, region.range)) {
                if (region.type == RegionType::Dram) {
                    continue;
                }
                result.status = violation_for_region(region.type);
                result.offending_range = range;
                result.offending_region = region.name;
                return result;
            }
        }

        if (!memory.is_backed(range.base,
                              static_cast<std::size_t>(range.length))) {
            result.status = AuditStatus::MemoryNotBacked;
            result.offending_range = range;
            return result;
        }

        if (!range_fully_in_dram(layout, range.base, range.length)) {
            result.status = AuditStatus::OutsideDram;
            result.offending_range = range;
            return result;
        }

        return result;
    };

    for (const SgNode& node : walk.nodes) {
        FenceAuditResult result = check_range(node.node_range);
        if (result.status != AuditStatus::Ok) {
            return result;
        }
    }

    for (const SgBlock& block : walk.data_blocks) {
        FenceAuditResult result = check_range(block.range);
        if (result.status != AuditStatus::Ok) {
            return result;
        }
    }

    return check_range(staging_target);
}

}  // namespace capsule_audit
