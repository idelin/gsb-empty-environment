#ifndef SEV_SNP_AUDIT_SEV_SNP_AUDIT_HPP
#define SEV_SNP_AUDIT_SEV_SNP_AUDIT_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sev_snp_audit {

constexpr std::size_t kRmpEntrySize = 16U;
constexpr std::uint64_t kPageSize4K = 4096ULL;
constexpr std::uint64_t kPageSize2M = 2ULL * 1024ULL * 1024ULL;
constexpr std::uint32_t kEntriesPer2MPage = 512U;
constexpr unsigned int kVmplCount = 4U;
constexpr std::uint8_t kPermissionRead = 0x01U;
constexpr std::uint8_t kPermissionWrite = 0x02U;
constexpr std::uint8_t kPermissionUserExecute = 0x04U;
constexpr std::uint8_t kPermissionSupervisorExecute = 0x08U;
constexpr std::uint8_t kPermissionShadowStack = 0x10U;
constexpr std::uint8_t kPermissionValidMask = 0x1FU;

enum class PageSize { FourK, TwoM };

enum class AuditCode {
    InvalidArgument,
    MalformedRmpRecord,
    ReservedBitSet,
    UnassignedPageHasState,
    InvalidAssignedState,
    LargePageNotAligned,
    LargePageGroupTruncated,
    LargePageChildOccupied,
    LargePageChildStaleValidated,
    LargePageChildSplit,
    VmsaNotValidated,
    VmsaWritable,
    ImmutableVmsa,
    LowVmplCanWriteHighPrivilegeCode,
    NptRangeNotAligned,
    NptUnassignedRmpPage,
    NptAsidMismatch,
    NptGpaMismatch,
    NptUnvalidatedPage,
    NptImmutableWritable,
    NptImmutableVmsa,
    NptVmsaMismatch,
    NptUnsplitLargePage,
    SharedAliasOfPrivatePage,
    DuplicateGuestMapping,
    DuplicatePhysicalMapping,
    GuestMappingOverlap,
    PhysicalMappingOverlap,
    TransitionInvalidArgument,
    TransitionPageNotAssigned,
    TransitionAsidMismatch,
    TransitionGpaMismatch,
    TransitionPageSizeMismatch,
    ReassignmentWithoutInvalidation,
    NonVmpl0PermissionEscalation,
    TransitionVmsaWritable,
    TransitionLowVmplCodeWrite,
    FinalRmpStateMismatch
};

struct AuditIssue {
    AuditCode code;
    std::string message;
    std::uint64_t spa = 0U;
    std::uint64_t gpa = 0U;
    std::uint32_t asid = 0U;
    std::uint32_t vmpl = 0U;
    std::size_t index = 0U;
};

class AuditReport {
public:
    void add(AuditCode code, std::string message, std::uint64_t spa = 0U,
             std::uint64_t gpa = 0U, std::uint32_t asid = 0U,
             std::uint32_t vmpl = 0U, std::size_t index = 0U);
    void append(const AuditReport& other);

    [[nodiscard]] bool ok() const noexcept;
    [[nodiscard]] const std::vector<AuditIssue>& issues() const noexcept;

private:
    std::vector<AuditIssue> issues_;
};

struct VmplPermissions {
    std::uint8_t raw = 0U;

    [[nodiscard]] bool read() const noexcept;
    [[nodiscard]] bool write() const noexcept;
    [[nodiscard]] bool user_execute() const noexcept;
    [[nodiscard]] bool supervisor_execute() const noexcept;
    [[nodiscard]] bool shadow_stack() const noexcept;
};

struct RmpEntry {
    bool assigned = false;
    PageSize page_size = PageSize::FourK;
    bool immutable = false;
    bool validated = false;
    bool vmsa = false;
    std::uint32_t asid = 0U;
    std::uint64_t gpa = 0U;
    std::array<VmplPermissions, kVmplCount> vmpl{};
};

struct RmpRecord {
    std::uint64_t spa = 0U;
    RmpEntry entry;
};

struct RmpTable {
    std::uint64_t base_spa = 0U;
    std::vector<RmpRecord> records;

    [[nodiscard]] const RmpRecord* find(std::uint64_t spa) const;
};

struct NptMapping {
    std::uint32_t asid = 0U;
    std::uint64_t gpa = 0U;
    std::uint64_t spa = 0U;
    PageSize page_size = PageSize::FourK;
    bool confidential = true;
    bool writable = false;
    bool vmsa_mapping = false;
};

enum class TransitionEventType { RmpUpdate, Pvalidate, RmpAdjust };

struct TransitionEvent {
    TransitionEventType type = TransitionEventType::RmpUpdate;
    std::uint32_t asid = 0U;
    std::uint64_t spa = 0U;
    std::uint64_t gpa = 0U;
    PageSize page_size = PageSize::FourK;
    bool validate = true;
    bool immutable = false;
    bool vmsa = false;
    std::uint8_t initiating_vmpl = 0U;
    std::uint8_t target_vmpl = 0U;
    std::uint8_t permission_mask = 0U;
};

AuditReport parse_rmp_entry(const std::uint8_t* raw, std::size_t raw_size,
                            RmpEntry& entry);
AuditReport parse_rmp_table(const std::uint8_t* raw, std::size_t raw_size,
                            std::uint64_t base_spa, RmpTable& table);

AuditReport audit_rmp_table(const RmpTable& table);
AuditReport audit_npt_mappings(const RmpTable& table,
                               const std::vector<NptMapping>& mappings);
AuditReport audit_vmpl_permissions(const RmpTable& table);
AuditReport audit_transition_log(
    const std::vector<TransitionEvent>& events,
    const RmpTable* expected_final_table = nullptr);

AuditReport audit_snapshot(const RmpTable& table,
                           const std::vector<NptMapping>& mappings,
                           const std::vector<TransitionEvent>& events);

[[nodiscard]] std::uint64_t page_bytes(PageSize page_size) noexcept;
[[nodiscard]] bool is_aligned(std::uint64_t value,
                              std::uint64_t alignment) noexcept;
[[nodiscard]] const char* audit_code_name(AuditCode code) noexcept;

}  // namespace sev_snp_audit

#endif
