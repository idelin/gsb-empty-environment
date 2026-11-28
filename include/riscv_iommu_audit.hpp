#ifndef RISCV_IOMMU_AUDIT_HPP
#define RISCV_IOMMU_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace riscv_iommu_audit {

constexpr std::uint64_t kPageSize = 4096U;
constexpr std::uint64_t kGStageRootSize = 4U * kPageSize;

// Half-open address range [begin, begin + size). size == 0 is invalid.
struct AddressRange {
    std::uint64_t begin{0};
    std::uint64_t size{0};

    static constexpr AddressRange from_end(std::uint64_t first,
                                           std::uint64_t end) noexcept {
        return AddressRange{first, end > first ? end - first : 0U};
    }
};

enum class ErrorCode {
    None = 0,
    InvalidArgument,
    InvalidDdtpMode,
    DdtpBare,
    DdtpBusy,
    DdtpReservedBits,
    DeviceIdOutOfRange,
    DdteReadFault,
    DdteInvalid,
    DdteReservedBits,
    DeviceContextReadFault,
    DeviceContextInvalid,
    DeviceContextReservedBits,
    FirstStageModeUnsupported,
    IohgatpModeUnsupported,
    MsiptpModeUnsupported,
    MsiAddressFieldReserved,
    BarePassthroughRejected,
    MsiWithoutGStage,
    PdtpModeUnsupported,
    PdtReadFault,
    PdteInvalid,
    PdteReservedBits,
    ProcessContextReadFault,
    ProcessContextInvalid,
    ProcessContextReservedBits,
    PdtNoValidProcess,
    GStageRootMisaligned,
    GStageRootReadFault,
    PageTableReadFault,
    PageTableCycle,
    PageTableBudgetExceeded,
    PteReservedBits,
    PteReservedEncoding,
    PteMisalignedSuperpage,
    PteUserPermission,
    AddressOverflow,
    ProtectedRangeViolation,
    UnauthorizedMmio,
    MsiAddressMaskUnsupported,
    MsiTableOverflow,
    MsiTableReadFault,
    MsiPteInvalid,
    MsiPteReservedBits,
    MsiPteModeUnsupported,
    MsiInterruptFileUnauthorized,
    MsiTargetProtected,
    GscidConflict,
    DuplicateSecurityDomain,
    SecurityDomainNotFound
};

struct Diagnostic {
    ErrorCode code{ErrorCode::None};
    std::uint64_t address{0};
    std::string message;
};

struct Status {
    std::vector<Diagnostic> diagnostics;

    [[nodiscard]] bool ok() const noexcept { return diagnostics.empty(); }
    void add(ErrorCode code, std::uint64_t address, std::string message);
};

class MemoryReader {
public:
    virtual ~MemoryReader() = default;
    [[nodiscard]] virtual bool read(std::uint64_t physical_address,
                                    void *destination,
                                    std::size_t size) const = 0;
};

// Convenience reader for unit tests and simple firmware images. Address zero is
// the first byte of the buffer.
class FlatMemory final : public MemoryReader {
public:
    explicit FlatMemory(std::uint64_t size = 0);

    void resize(std::uint64_t size);
    void fill(std::uint8_t value);
    void write(std::uint64_t physical_address, const void *source,
               std::size_t size);
    void write_u64(std::uint64_t physical_address, std::uint64_t value);

    [[nodiscard]] bool read(std::uint64_t physical_address, void *destination,
                            std::size_t size) const override;
    [[nodiscard]] std::uint64_t size() const noexcept;
    [[nodiscard]] std::uint8_t *data() noexcept;
    [[nodiscard]] const std::uint8_t *data() const noexcept;

private:
    std::vector<std::uint8_t> bytes_;
};

enum class DdtpMode : std::uint8_t {
    Off = 0,
    Bare = 1,
    OneLevel = 2,
    TwoLevel = 3,
    ThreeLevel = 4
};

enum class FirstStageMode : std::uint8_t {
    Bare = 0,
    Sv39 = 8,
    Sv48 = 9
};

enum class GStageMode : std::uint8_t {
    Bare = 0,
    Sv39x4 = 8,
    Sv48x4 = 9
};

enum class PdtpMode : std::uint8_t {
    Bare = 0,
    OneLevel = 1,
    TwoLevel = 2,
    ThreeLevel = 3
};

enum class MsiptpMode : std::uint8_t {
    Off = 0,
    Flat = 1
};

enum class MsiPteMode : std::uint8_t {
    Mrif = 1,
    BasicTranslate = 3
};

struct Ddtp {
    std::uint64_t raw{0};
    DdtpMode mode{DdtpMode::Off};
    std::uint64_t root_ppn{0};
};

struct TranslationControl {
    bool valid{false};
    bool en_ats{false};
    bool en_pri{false};
    bool t2gpa{false};
    bool dtf{false};
    bool pdtv{false};
    bool prpr{false};
    bool dpe{false};
    bool sbe{false};
    bool sxl{false};
};

struct TranslationAttributes {
    bool valid{false};
    bool ens{false};
    bool sum{false};
    std::uint32_t pscid{0};
};

struct FirstStageContext {
    FirstStageMode mode{FirstStageMode::Bare};
    std::uint64_t root_ppn{0};
};

struct ProcessDirectoryPointer {
    PdtpMode mode{PdtpMode::Bare};
    std::uint64_t root_ppn{0};
};

struct DeviceContext {
    std::uint64_t raw[8]{};
    TranslationControl tc;
    std::uint64_t iohgatp_raw{0};
    GStageMode iohgatp_mode{GStageMode::Bare};
    std::uint16_t gscid{0};
    std::uint64_t iohgatp_ppn{0};
    TranslationAttributes ta;
    FirstStageContext fsc;
    ProcessDirectoryPointer pdtp;
    MsiptpMode msiptp_mode{MsiptpMode::Off};
    std::uint64_t msiptp_ppn{0};
    std::uint64_t msi_addr_mask{0};
    std::uint64_t msi_addr_pattern{0};

    [[nodiscard]] bool gstage_enabled() const noexcept {
        return iohgatp_mode != GStageMode::Bare;
    }
    [[nodiscard]] bool msi_enabled() const noexcept {
        return msiptp_mode != MsiptpMode::Off;
    }
};

struct ProcessContext {
    std::uint64_t raw[8]{};
    TranslationAttributes ta;
    FirstStageContext fsc;
    std::uint32_t process_id{0};
};

struct Permissions {
    bool read{false};
    bool write{false};
    bool execute{false};
    bool user{false};
};

struct WalkLeaf {
    std::uint64_t input_begin{0};
    std::uint64_t output_begin{0};
    std::uint64_t size{0};
    unsigned level{0};
    Permissions permissions;
};

struct MsiMatch {
    bool matched{false};
    std::uint64_t index{0};
};

struct MsiTranslation {
    bool matched{false};
    std::uint64_t index{0};
    MsiPteMode mode{MsiPteMode::BasicTranslate};
    std::uint64_t interrupt_file_address{0};
    std::uint64_t next_ppn{0};
    std::uint16_t next_id{0};
};

struct SecurityDomain {
    std::string name;
    std::vector<AddressRange> authorized_imsic_ranges;
    std::vector<AddressRange> authorized_mrif_ranges;
};

struct DeviceSpec {
    std::uint32_t device_id{0};
    std::string security_domain;
    std::uint64_t ddtp{0};
};

struct AuditPolicy {
    std::vector<AddressRange> hypervisor_protected_ranges;
    std::vector<AddressRange> mmio_ranges;
    std::vector<AddressRange> authorized_mmio_ranges;
    std::size_t max_page_table_entries{1U << 20U};
    std::size_t max_msi_table_entries{1U << 16U};
};

struct AuditRequest {
    std::vector<DeviceSpec> devices;
    std::vector<SecurityDomain> security_domains;
    AuditPolicy policy;
};

struct PhysicalMapping {
    std::uint32_t device_id{0};
    std::string security_domain;
    std::uint64_t input_begin{0};
    std::uint64_t output_begin{0};
    std::uint64_t size{0};
    bool msi{false};
    std::uint64_t msi_index{0};
};

struct DeviceAuditResult {
    std::uint32_t device_id{0};
    std::string security_domain;
    bool context_valid{false};
    bool mapping_complete{false};
    DeviceContext context;
    std::vector<ProcessContext> processes;
    std::vector<PhysicalMapping> mappings;
    std::vector<AddressRange> reachable_physical_ranges;
};

struct AuditReport {
    Status status;
    std::vector<DeviceAuditResult> devices;
    std::vector<AddressRange> reachable_physical_ranges;
};

[[nodiscard]] bool range_is_valid(const AddressRange &range) noexcept;
[[nodiscard]] bool ranges_overlap(const AddressRange &left,
                                  const AddressRange &right) noexcept;

Status parse_ddtp(std::uint64_t raw, Ddtp &out);
Status parse_device_context(const std::uint64_t raw[8], DeviceContext &out);
Status parse_process_context(const std::uint64_t raw[8],
                             std::uint32_t process_id,
                             const DeviceContext &device,
                             ProcessContext &out);

Status walk_device_context(const MemoryReader &memory, std::uint64_t ddtp_raw,
                           std::uint32_t device_id, DeviceContext &out);
Status walk_process_directory(const MemoryReader &memory,
                              const DeviceContext &device,
                              std::vector<ProcessContext> &out);

// Enumerates all valid first-stage leaves below a context root.
Status walk_first_stage(const MemoryReader &memory,
                        FirstStageContext context,
                        const std::function<bool(const WalkLeaf &)> &visitor,
                        std::size_t &entry_budget);

// Enumerates all valid G-stage leaves below an iohgatp root.
Status walk_g_stage(const MemoryReader &memory,
                    GStageMode mode,
                    std::uint64_t root_ppn,
                    const std::function<bool(const WalkLeaf &)> &visitor,
                    std::size_t &entry_budget);

Status match_msi_address(const DeviceContext &device, std::uint64_t gpa,
                         MsiMatch &out);
Status translate_msi(const MemoryReader &memory, const DeviceContext &device,
                     const SecurityDomain &domain, std::uint64_t gpa,
                     MsiTranslation &out);

AuditReport audit(const MemoryReader &memory, const AuditRequest &request);

[[nodiscard]] const char *error_code_name(ErrorCode code) noexcept;

} // namespace riscv_iommu_audit

#endif
