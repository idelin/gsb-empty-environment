#ifndef ARMV8_VMSA_AUDIT_HPP
#define ARMV8_VMSA_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace armv8 {
namespace vmsa {

enum class Granule : std::uint8_t {
    K4 = 0,
    K16 = 1,
    K64 = 2,
};

enum class Severity : std::uint8_t {
    Warning = 0,
    Error = 1,
};

enum class IssueCode : std::uint8_t {
    None = 0,
    InvalidVtcrField,
    InvalidVtcrCombination,
    InvalidVmIdEncoding,
    VttbrAlignmentViolation,
    VttbrOutOfRange,
    InvalidTcrField,
    InvalidStage1Combination,
    Ttbr1AlignmentViolation,
    Ttbr1OutOfRange,
    MemoryReadFailed,
    InvalidDescriptor,
    ReservedBitsSet,
    InvalidDescriptorLevel,
    DescriptorAlignmentViolation,
    OutputAddressOutOfRange,
    TableAddressOutOfRange,
    InvalidS2ap,
    MemoryAttributeMismatch,
    UnauthorizedMmio,
    ProtectedRegionOverlap,
    WalkLimitExceeded,
    SharedWritablePage,
    VmidConflict,
    CombinedWxViolation,
    KernelCodeEl0Writable,
    Ret2UsrRisk,
};

const char* to_string(IssueCode code) noexcept;

struct AuditIssue {
    Severity severity = Severity::Error;
    IssueCode code = IssueCode::None;
    std::uint64_t address = 0;
    std::uint64_t detail = 0;
    std::string message;
};

struct AddressRange {
    std::uint64_t base = 0;
    std::uint64_t size = 0;
};

bool ranges_intersect(const AddressRange& lhs, const AddressRange& rhs) noexcept;
bool range_contains(const AddressRange& outer, const AddressRange& inner) noexcept;

using PhysicalRead = std::function<bool(std::uint64_t, void*, std::size_t)>;

struct WalkLimits {
    std::uint64_t max_tables = 4096;
    std::uint64_t max_mappings = 65536;
};

struct Stage2Control {
    std::uint64_t vtcr_el2 = 0;
    std::uint64_t vttbr_el2 = 0;
};

struct Stage2Layout {
    bool valid = false;
    Granule granule = Granule::K4;
    std::uint8_t tg0 = 0;
    std::uint8_t sl0 = 0;
    std::uint8_t start_level = 0;
    std::uint8_t t0sz = 0;
    std::uint8_t input_bits = 0;
    std::uint8_t physical_bits = 0;
    std::uint8_t vmid_bits = 0;
    std::uint8_t table_index_bits = 0;
    std::uint64_t page_size = 0;
    std::uint64_t max_physical_address = 0;
    std::uint64_t table_base = 0;
    std::uint64_t root_table_bytes = 0;
    std::uint8_t concat_tables = 0;
    std::uint16_t vmid = 0;
    bool cnp = false;
    std::vector<AuditIssue> issues;

    bool ok() const noexcept;
    bool has_issue(IssueCode code) const noexcept;
};

Stage2Layout parse_stage2_control(const Stage2Control& control);
Stage2Layout parse_stage2_control(std::uint64_t vtcr_el2, std::uint64_t vttbr_el2);

struct Stage2Policy {
    std::vector<AddressRange> protected_ranges;
    std::vector<AddressRange> authorized_mmio_ranges;
    std::vector<AddressRange> normal_ram_ranges;
    bool enforce_normal_ram_containment = false;
    bool allow_xs = false;
    bool allow_dbm = false;
};

struct Stage2Mapping {
    AddressRange ipa;
    AddressRange pa;
    std::uint64_t descriptor_address = 0;
    std::uint64_t descriptor = 0;
    std::uint8_t level = 0;
    std::uint8_t s2ap = 0;
    std::uint8_t memattr = 0;
    bool device = false;
    bool contiguous = false;
    bool readable = false;
    bool writable = false;
    bool executable_el0 = false;
    bool executable_el1 = false;
};

struct Stage2AuditResult {
    Stage2Layout layout;
    std::vector<Stage2Mapping> mappings;
    std::vector<AuditIssue> issues;

    bool ok() const noexcept;
    bool has_issue(IssueCode code) const noexcept;
};

Stage2AuditResult audit_stage2(const Stage2Control& control,
                               const PhysicalRead& read_physical,
                               const Stage2Policy& policy = {},
                               const WalkLimits& limits = {});

struct Stage1Control {
    std::uint64_t ttbr1_el1 = 0;
    std::uint64_t tcr_el1 = 0;
    std::uint64_t sctlr_el1 = 0;
};

struct Stage1Layout {
    bool valid = false;
    Granule granule = Granule::K4;
    std::uint8_t tg1 = 0;
    std::uint8_t t1sz = 0;
    std::uint8_t input_bits = 0;
    std::uint8_t start_level = 0;
    std::uint8_t physical_bits = 0;
    std::uint8_t table_index_bits = 0;
    std::uint8_t concat_tables = 0;
    std::uint64_t page_size = 0;
    std::uint64_t table_base = 0;
    std::uint64_t root_table_bytes = 0;
    std::uint64_t max_physical_address = 0;
    bool wxn = false;
    std::vector<AuditIssue> issues;

    bool ok() const noexcept;
    bool has_issue(IssueCode code) const noexcept;
};

Stage1Layout parse_stage1_control(const Stage1Control& control);
Stage1Layout parse_stage1_control(std::uint64_t ttbr1_el1,
                                  std::uint64_t tcr_el1,
                                  std::uint64_t sctlr_el1);

struct Stage1Mapping {
    AddressRange va;
    AddressRange ipa;
    std::uint64_t descriptor_address = 0;
    std::uint64_t descriptor = 0;
    std::uint8_t level = 0;
    std::uint8_t ap = 0;
    bool contiguous = false;
    bool pxn = false;
    bool uxn = false;
    bool readable_el0 = false;
    bool writable_el0 = false;
    bool readable_el1 = false;
    bool writable_el1 = false;
    bool executable_el0 = false;
    bool executable_el1 = false;
};

struct Stage1AuditResult {
    Stage1Layout layout;
    std::vector<Stage1Mapping> mappings;
    std::vector<AuditIssue> issues;

    bool ok() const noexcept;
    bool has_issue(IssueCode code) const noexcept;
};

Stage1AuditResult audit_stage1(const Stage1Control& control,
                               const PhysicalRead& read_physical,
                               const WalkLimits& limits = {});

struct JointPermissions {
    bool readable_el0 = false;
    bool writable_el0 = false;
    bool readable_el1 = false;
    bool writable_el1 = false;
    bool executable_el0 = false;
    bool executable_el1 = false;
};

struct EffectiveMapping {
    AddressRange va;
    AddressRange ipa;
    AddressRange pa;
    std::uint64_t stage1_descriptor_address = 0;
    std::uint64_t stage2_descriptor_address = 0;
    std::uint64_t stage1_descriptor = 0;
    std::uint64_t stage2_descriptor = 0;
    std::uint8_t stage1_level = 0;
    std::uint8_t stage2_level = 0;
    std::uint8_t stage1_ap = 0;
    std::uint8_t stage2_s2ap = 0;
    std::uint8_t stage2_memattr = 0;
    bool stage1_pxn = false;
    bool stage1_uxn = false;
    bool stage2_xn_el0 = false;
    bool stage2_xn_el1 = false;
    JointPermissions permissions;
};

struct JointAuditResult {
    std::vector<EffectiveMapping> mappings;
    std::vector<AuditIssue> issues;

    bool ok() const noexcept;
    bool has_issue(IssueCode code) const noexcept;
};

JointAuditResult audit_joint(const Stage1AuditResult& stage1,
                             const Stage2AuditResult& stage2);

struct Stage2VmView {
    std::uint64_t vm_id = 0;
    std::uint32_t security_domain = 0;
    const Stage2AuditResult* stage2 = nullptr;
};

struct IsolationAuditResult {
    std::vector<AuditIssue> issues;

    bool ok() const noexcept;
    bool has_issue(IssueCode code) const noexcept;
};

IsolationAuditResult audit_vm_isolation(const std::vector<Stage2VmView>& vms);

}  // namespace vmsa
}  // namespace armv8

#endif  // ARMV8_VMSA_AUDIT_HPP
