#pragma once

#include <cstdint>
#include <vector>

#include "tzc400/model.hpp"
#include "tzc400/permission.hpp"

namespace tzc400 {

// Half-open physical address range [base, end) used by policy inputs.
struct AddressRange {
    uint64_t base = 0u;
    uint64_t end = 0u; // exclusive, 0 denotes the 2^64 boundary

    bool contains(uint64_t address) const {
        return address >= base && address < end;
    }
};

// Per-NSAID policy: read-only firmware, exclusive private buffers and
// general whitelist entries.
struct NsaidPolicy {
    uint32_t nsaid = 0u;
    // Read-only firmware ranges: this master may read but never write.
    std::vector<AddressRange> read_only_ranges;
    // Buffers exclusively owned by this master: other masters are denied
    // both reads and writes.
    std::vector<AddressRange> exclusive_buffers;
    // Whitelisted ranges the master legitimately needs read/write access to.
    std::vector<AddressRange> whitelist;
};

struct AuditPolicy {
    // Secure-world private ranges (OP-TEE/BL31/secure framebuffer).
    std::vector<AddressRange> secure_private_ranges;
    // Shared memory expected to be reachable from the Non-Secure world.
    std::vector<AddressRange> shared_ranges;
    // One entry per DMA master whose permissions must be constrained.
    std::vector<NsaidPolicy> nsaid_policies;
};

// Runs the full TEE isolation audit (requirements a..d) and records every
// violation in the report. Returns true when no error-severity issue exists.
bool run_audit(const PermissionTable &table, const AuditPolicy &policy,
               Report &report);

} // namespace tzc400
