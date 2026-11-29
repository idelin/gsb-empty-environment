// acpivfy/ranges.hpp - shared physical range rules for reserved regions.
#pragma once

#include <cstdint>

#include "report.hpp"
#include "types.hpp"

namespace acpivfy {

inline constexpr std::uint64_t kPageSize = 0x1000ULL;

struct RangeCheckPolicy {
    Code bad_range = Code::kRangeBad;
    Code bad_alignment = Code::kRangeUnaligned;
    Code ram_overlap = Code::kRangeRamOverlap;
    Code kernel_overlap = Code::kRangeKernelOverlap;
    Code out_of_bounds = Code::kRangeOutOfBounds;
};

inline bool IsPageAligned(std::uint64_t value) {
    return (value & (kPageSize - 1U)) == 0U;
}

// Validates a Base/Limit inclusive region as required for DMAR RMRR and
// AMD IVMD blocks. A null memory map disables only the map-based overlap
// checks; arithmetic and alignment checks always run.
inline bool ValidateReservedRange(const char* owner, std::uint64_t base,
                                  std::uint64_t limit,
                                  std::uint64_t max_physical_address,
                                  const MemoryMap* map, Report& report,
                                  const RangeCheckPolicy& policy,
                                  std::size_t offset) {
    bool valid = true;
    if (base > limit) {
        report.Error(policy.bad_range,
                     std::string(owner) + " region Base is greater than Limit",
                     offset);
        valid = false;
    }
    if (!IsPageAligned(base) || !IsPageAligned(limit + 1U)) {
        report.Error(policy.bad_alignment,
                     std::string(owner) +
                         " region is not 4 KiB page aligned (Base and Limit+1)",
                     offset);
        valid = false;
    }
    if (limit >= max_physical_address) {
        report.Error(policy.out_of_bounds,
                     std::string(owner) +
                         " region exceeds the supported physical address width",
                     offset);
        valid = false;
    }
    if (!valid || map == nullptr || base > limit) {
        return valid;
    }

    // limit + 1 cannot overflow once limit is below the address space cap.
    const std::uint64_t end_exclusive = limit + 1U;
    if (map->OverlapsType(base, end_exclusive, MemType::kUsableRam)) {
        report.Error(policy.ram_overlap,
                     std::string(owner) +
                         " region overlaps Usable RAM: possible DMA injection",
                     offset);
        valid = false;
    }
    if (map->OverlapsType(base, end_exclusive, MemType::kKernelImage) ||
        map->OverlapsType(base, end_exclusive, MemType::kHypervisor)) {
        report.Error(policy.kernel_overlap,
                     std::string(owner) +
                         " region overlaps kernel/hypervisor memory",
                     offset);
        valid = false;
    }
    return valid;
}

// Length-based variant used by IVMD, with overflow-safe end calculation.
inline bool ValidateReservedLengthRange(
    const char* owner, std::uint64_t base, std::uint64_t length,
    std::uint64_t max_physical_address, const MemoryMap* map, Report& report,
    const RangeCheckPolicy& policy, std::size_t offset) {
    if (length == 0) {
        report.Error(policy.bad_range,
                     std::string(owner) + " region has zero length", offset);
        return false;
    }
    if (length > static_cast<std::uint64_t>(-1) - base) {
        report.Error(policy.bad_range,
                     std::string(owner) + " region length overflows 64 bits",
                     offset);
        return false;
    }
    const std::uint64_t end_exclusive = base + length;
    return ValidateReservedRange(owner, base, end_exclusive - 1U,
                                 max_physical_address, map, report, policy,
                                 offset);
}

}  // namespace acpivfy
