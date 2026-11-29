#ifndef RVIOMMU_AUDIT_H
#define RVIOMMU_AUDIT_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace rviommu {

// Physical pages in this audit are always 4 KiB.  The RISC-V IOMMU
// structures themselves use the architectural PPN encodings, so callers must
// pass raw register/snapshot values (ddtp, iohgatp, fsc, msiptp, ...).
constexpr std::uint64_t kPageSize = 4096;

enum class ErrorCode : std::uint32_t {
    Ok = 0,

    InvalidConfig,
    InvalidRegion,

    DdtpUnsupportedMode,
    DdtpReservedBits,
    DdtReadFailed,
    DdteReservedBits,
    DdtPageAlias,

    DeviceNotWhitelisted,
    DcReservedBits,
    FirstStageModeUnsupported,
    IohgatpUnsupportedMode,
    IohgatpBareForbidden,
    IohgatpRootMisaligned,
    IohgatpGscidConflict,
    IohgatpGscidTableMismatch,
    AtsForbidden,

    PdtpUnsupportedMode,
    PdtReservedBits,
    PdtReadFailed,
    PdteReservedBits,
    PdtPageAlias,
    PcReservedBits,
    PcFirstStageModeInvalid,
    PcFirstStageAlias,

    GstageReadFailed,
    GstagePteReservedBits,
    GstageIllegalRw,
    GstageUserBitMissing,
    GstageLeafInvalid,
    GstageHugePageMisaligned,
    GstagePageAlias,

    DmaOutsideAuthorizedSpa,
    DmaOverlapsHostProtected,
    DmaOverlapsMetadata,
    DmaCrossGroupOverlap,

    MetadataOutsideProtected,
    MetadataAlias,

    MsiPtpUnsupportedMode,
    MsiPtpReservedBits,
    MsiAddrInvalid,
    MsiPteReservedBits,
    MsiPteBadMode,
    MsiTargetUnauthorized,
    MsiTargetOtherGroup,
    MsiTargetHostImsic,
    MsiTargetHostProtected,
    MsiTargetMetadata,

    WalkLimitExceeded
};

const char* to_string(ErrorCode code) noexcept;

// Half-open physical interval [base, base + size).
struct Region {
    std::uint64_t base = 0;
    std::uint64_t size = 0;
};

struct IsolationGroupPolicy {
    std::uint32_t id = 0;

    // Every SPA reachable through this group's second-stage tables must be
    // covered by this whitelist.
    std::vector<Region> authorized_spa;

    // 4 KiB page addresses of the IMSIC interrupt files owned by this VM or
    // isolation group.  MSI PTEs may target only these pages.
    std::vector<std::uint64_t> authorized_imsic_pages;
};

struct DevicePolicy {
    std::uint32_t device_id = 0;
    std::uint32_t isolation_group = 0;

    // Devices absent from AuditConfig::devices are treated as non-whitelisted
    // when scan_unlisted_devices is true.
    bool whitelisted = true;

    // Only trusted devices may have DC.tc.EN_ATS set.
    bool trusted = false;

    // A Bare iohgatp bypasses DMA isolation.  It is accepted only for a
    // whitelisted device whose policy explicitly permits it.
    bool allow_bare_iohgatp = false;
};

struct AuditConfig {
    // Raw device-directory-table pointer register snapshot.  iommu_mode is in
    // ddtp[3:0] and must be 2 (1LVL), 3 (2LVL), or 4 (3LVL).
    std::uint64_t ddtp = 0;

    // True selects 64-byte extended device contexts.  False selects 32-byte
    // base device contexts.
    bool extended_dc = false;

    // Host-only region containing DDT, PDT, G-stage and MSI page-table pages.
    // The audit fails closed if this list is empty.
    std::vector<Region> host_metadata_regions;

    // Additional host memory that no device may reach through DMA.
    std::vector<Region> host_protected_regions;

    // Host M-mode/S-mode IMSIC interrupt-file pages.  These are never valid
    // MSI translation targets.
    std::vector<std::uint64_t> host_imsic_pages;

    std::vector<IsolationGroupPolicy> isolation_groups;
    std::vector<DevicePolicy> devices;

    // Enumerate the complete DDT and reject any valid DC whose device_id is
    // not present (or is marked non-whitelisted).  Enabling this is the
    // fail-closed default.
    bool scan_unlisted_devices = true;

    // Bound on directory slots inspected, protecting the auditor from
    // adversarial 3-level tables.  Zero means unlimited.
    std::uint64_t max_directory_entries = 1048576;

    // Bound on reported issues.  Zero means unlimited.
    std::size_t max_issues = 256;
};

struct AuditIssue {
    ErrorCode code = ErrorCode::Ok;
    std::uint32_t device_id = 0;
    std::uint32_t isolation_group = 0;
    std::uint64_t address = 0;
    std::string detail;
};

struct AuditStats {
    std::uint32_t valid_dcs = 0;
    std::uint32_t valid_pcs = 0;
    std::uint32_t gstage_leaves = 0;
    std::uint32_t msi_ptes = 0;
    std::uint32_t metadata_pages = 0;
    std::uint64_t directory_entries = 0;
};

struct AuditReport {
    std::vector<AuditIssue> issues;
    AuditStats stats;

    bool ok() const noexcept { return issues.empty(); }
    bool has(ErrorCode code) const noexcept;
};

// The callback must copy exactly len bytes starting at physical address pa.
// Returning false, or a short read, is surfaced as a structural read fault.
using PhysReadFn = std::function<bool(std::uint64_t pa, void* dst, std::size_t len)>;

AuditReport audit(const AuditConfig& config, const PhysReadFn& read);

}  // namespace rviommu

#endif  // RVIOMMU_AUDIT_H
