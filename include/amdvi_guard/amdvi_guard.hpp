#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace amdvi_guard {

inline constexpr std::uint64_t kPageSize = 4096U;
inline constexpr std::size_t kPageTableEntries = 512U;
inline constexpr std::size_t kDteSize = 32U;
inline constexpr std::size_t kIrteSize = 16U;

using DeviceId = std::uint16_t;
using PhysicalReadCallback =
    std::function<bool(std::uint64_t physical_address, void* destination,
                       std::size_t length)>;

class PhysicalMemory {
public:
    virtual ~PhysicalMemory() = default;
    virtual bool read(std::uint64_t physical_address, void* destination,
                      std::size_t length) const = 0;
};

enum class Severity : std::uint8_t {
    Warning,
    Error,
};

enum class IssueCode : std::uint16_t {
    None = 0,

    InvalidConfig,
    DuplicateDevice,
    DeviceTableReadFailed,
    DeviceTableAddressOverflow,

    DteNotPresent,
    DteTranslationInvalid,
    DtePassthroughMode,
    DteInvalidMode,
    DteReservedBitsSet,
    DteRootMisaligned,
    DteRootOutOfRange,
    DteInterruptRemapDisabled,
    DteInterruptControlUnsupported,
    DteInterruptTableMisaligned,
    DteInterruptTableOutOfRange,
    DteInterruptTableTooLarge,
    DteReservedWordSet,

    PageTableReadFailed,
    PageTableAddressMisaligned,
    PageTableAddressOutOfRange,
    PageTableReservedBitsSet,
    PageTableInvalidNextLevel,
    PageTableHugePageMalformed,
    PageTableHugePageTooSmall,
    PageTableHugePageTooLarge,
    PageTableOutputOutOfRange,
    PageTableIovaOverflow,
    PageWalkBudgetExceeded,
    OverlappingMapping,

    ProtectedRangeOverlap,
    SensitiveMmioOverlap,

    IrteTableReadFailed,
    IrteRemapDisabled,
    IrteReservedBitsSet,
    IrtePrivilegedDeliveryMode,
    IrteInvalidDeliveryMode,
    IrteVectorOutOfRange,
    IrteApicIdNotAllowed,
    IrteLogicalDestinationUnsupported,
    IrteGuestModeUnsupported,
    SharedIrteTableCrossTenant,
    SharedIrteTableDisjointTargets,

    AliasRangeInvalid,
    AliasSharedDteCrossTenant,
    SharedDteCrossTenant,
    CrossTenantDomainConflict,

    IvmdRangeInvalid,
    IvmdOverflow,
    IvmdProtectedOverlap,
    IvmdIdentityMappingMissing,
    IvmdNoDevice,
};

const char* to_string(IssueCode code) noexcept;
const char* to_string(Severity severity) noexcept;

struct Issue {
    Severity severity{Severity::Error};
    IssueCode code{IssueCode::None};
    DeviceId device_id{0xFFFFU};
    std::uint64_t address{0U};
    std::string detail;

    bool is_error() const noexcept { return severity == Severity::Error; }
};

struct Dte {
    std::array<std::uint64_t, 4U> words{};

    static bool from_bytes(const std::uint8_t* bytes, Dte& output) noexcept;
};

struct DteFields {
    bool valid{false};
    bool translation_valid{false};
    bool had{false};
    std::uint8_t mode{0U};
    std::uint16_t domain_id{0U};
    std::uint64_t page_table_root{0U};
    bool read_allowed{false};
    bool write_allowed{false};
    bool gio_valid{false};
    bool guest_translation_valid{false};
    std::uint8_t glx{0U};
    bool interrupt_remap_enabled{false};
    std::uint8_t interrupt_control{0U};
    std::uint8_t interrupt_table_length{0U};
    std::uint64_t interrupt_table_base{0U};
};

struct Irte {
    std::array<std::uint64_t, 2U> words{};

    static bool from_bytes(const std::uint8_t* bytes, Irte& output) noexcept;
    bool remap_enabled() const noexcept;
    bool no_fault() const noexcept;
    std::uint8_t delivery_mode() const noexcept;
    bool request_eoi() const noexcept;
    bool logical_destination() const noexcept;
    bool guest_mode() const noexcept;
    std::uint32_t destination_apic_id() const noexcept;
    std::uint8_t vector() const noexcept;
};

struct Mapping {
    std::uint64_t iova_begin{0U};
    std::uint64_t iova_end{0U};
    std::uint64_t spa_begin{0U};
    bool readable{false};
    bool writable{false};

    std::uint64_t length() const noexcept { return iova_end - iova_begin; }
};

struct DeviceSpec {
    DeviceId device_id{0U};
    std::uint64_t tenant_id{0U};
    std::uint32_t interrupt_queue{0U};
    std::vector<std::uint32_t> target_apic_ids;
};

struct AliasRange {
    DeviceId first_device_id{0U};
    DeviceId last_device_id{0U};
    DeviceId alias_device_id{0U};
};

enum class ProtectedRangeKind : std::uint8_t {
    HypervisorProtected,
    SensitiveMmio,
};

struct ProtectedRange {
    std::string name;
    std::uint64_t base{0U};
    std::uint64_t length{0U};
    ProtectedRangeKind kind{ProtectedRangeKind::HypervisorProtected};
};

struct IvmdRegion {
    DeviceId first_device_id{0U};
    DeviceId last_device_id{0U};
    std::uint64_t base{0U};
    std::uint64_t length{0U};
    bool require_read{true};
    bool require_write{true};
};

struct ValidationConfig {
    std::uint64_t device_table_base{0U};
    std::uint8_t host_physical_address_width{52U};
    std::uint8_t guest_physical_address_width{52U};
    std::size_t max_irte_entries{2048U};
    std::size_t max_page_table_reads{65536U};
    std::size_t max_pte_visits{1U << 20U};
    std::uint8_t minimum_vector{0x10U};
    std::uint8_t maximum_vector{0xFEU};
    bool allow_identity_mode{false};
    bool require_unique_domain_per_tenant{true};
    bool reject_shared_irte_table_disjoint_targets{true};
    std::vector<std::uint32_t> allowed_apic_ids;
    std::vector<DeviceSpec> devices;
    std::vector<AliasRange> alias_ranges;
    std::vector<ProtectedRange> protected_ranges;
    std::vector<IvmdRegion> ivmd_regions;
};

struct DeviceReport {
    DeviceId device_id{0U};
    DeviceId dte_device_id{0U};
    std::uint64_t dte_physical_address{0U};
    Dte dte;
    DteFields dte_fields;
    bool dte_valid{false};
    bool page_tables_valid{false};
    bool interrupts_valid{false};
    std::uint64_t irte_count{0U};
    std::vector<Mapping> mappings;
};

struct ValidationReport {
    std::vector<Issue> issues;
    std::vector<DeviceReport> devices;

    bool ok() const noexcept;
    std::size_t error_count() const noexcept;
    const Issue* first_error() const noexcept;
};

DteFields decode_dte_fields(const Dte& dte) noexcept;

bool decode_huge_page(std::uint64_t pte, std::uint64_t& page_size,
                      std::uint64_t& page_base) noexcept;

DeviceId resolve_dte_device_id(DeviceId device_id,
                               const std::vector<AliasRange>& aliases) noexcept;

bool ranges_overlap(std::uint64_t first_base, std::uint64_t first_length,
                    std::uint64_t second_base,
                    std::uint64_t second_length) noexcept;

bool interval_add_overflows(std::uint64_t base,
                            std::uint64_t length) noexcept;

ValidationReport validate(const ValidationConfig& config,
                          const PhysicalReadCallback& read_physical);

ValidationReport validate(const ValidationConfig& config,
                          const PhysicalMemory& memory);

}
