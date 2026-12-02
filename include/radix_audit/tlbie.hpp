#pragma once

#include <cstdint>
#include <vector>

#include "radix_audit/types.hpp"

namespace radix_audit::tlbie {

struct AddressInterval {
    uint64_t first = 0;
    uint64_t last = UINT64_MAX;

    bool valid() const noexcept { return first <= last; }
    bool contains(uint64_t address) const noexcept {
        return address >= first && address <= last;
    }
};

struct AffectedRange {
    uint64_t lpid = 0;
    uint32_t pid = 0;
    bool all_pids = false;
    AddressInterval virtual_range{0, UINT64_MAX};
    bool all_virtual_addresses = false;
};

struct TlbieOperation {
    uint64_t lpid = 0;
    uint32_t pid = 0;
    bool all_lpids = false;
    bool all_pids = false;
    bool broadcast = true;
    AddressInterval virtual_range{0, UINT64_MAX};
    bool all_virtual_addresses = false;
    uint32_t page_shift = 12;
};

struct InvalidationTransaction {
    std::string reason;
    bool partition_revocation = false;
    bool require_broadcast_for_revocation = true;
    bool require_page_alignment = false;
    std::vector<AffectedRange> affected;
    std::vector<TlbieOperation> operations;
};

struct CoverageGap {
    AffectedRange target;
    AddressInterval missing;
};

struct CoverageReport {
    bool covered = false;
    Report findings;
    std::vector<CoverageGap> gaps;
};

bool operationMatchesTarget(const TlbieOperation& operation,
                            const AffectedRange& target);

CoverageReport verifyCoverage(const InvalidationTransaction& transaction);

}  // namespace radix_audit::tlbie
