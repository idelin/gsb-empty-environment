#pragma once

#include <cstdint>
#include <string>
#include <utility>

namespace rmp_audit {

// Stable result codes for the RMP audit core. Every rejected transition or
// malformed table entry maps to one of these codes so a VMM can log, alert
// and translate the verdict into its own error path.
enum class RmpStatus : std::uint32_t {
    Ok = 0,

    // 16-byte wire parsing / structural validation.
    BufferTooShort,
    InvalidImageLength,
    ReservedBitsSet,
    InvalidPageSizeEncoding,
    InvalidVmplPermissionMask,
    GpaNotPageAligned,
    HugePagePfnNotAligned,
    InvalidAsid,
    InvalidCommand,

    // Bidirectional (ASID,GPA) <-> PFN mapping invariants.
    PfnAliasedToOtherAsid,
    GpaMappedToMultiplePfns,
    HugePageSubpageSplit,
    HugePageRegionOverlap,
    AssignmentSlotOccupied,

    // RMPUPDATE / PVALIDATE / RMPADJUST state machine.
    HvSetValidatedBit,
    ImmutableWriteDenied,
    VmplIndexOutOfRange,
    VmplAuthorityViolation,
    VmplPermissionWidening,
    ValidatedRemapWithoutRevoke,
    InvalidPvalidateTransition,
    RmpEntryNotFound,
};

const char* status_name(RmpStatus status) noexcept;

// Verdict returned by every audit gate. A failed result never mutates the
// auditor's shadow RMP state.
struct AuditResult {
    RmpStatus code = RmpStatus::Ok;
    std::string detail;

    bool ok() const noexcept { return code == RmpStatus::Ok; }

    static AuditResult success(std::string detail = {}) {
        return AuditResult{RmpStatus::Ok, std::move(detail)};
    }

    static AuditResult failure(RmpStatus code_value, std::string detail_value) {
        return AuditResult{code_value, std::move(detail_value)};
    }
};

}  // namespace rmp_audit
