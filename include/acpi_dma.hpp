#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace acpi_dma {

inline constexpr std::size_t kSdtHeaderSize = 36U;
inline constexpr std::size_t kDmarHeaderSize = 48U;
inline constexpr std::size_t kIvrsHeaderSize = 48U;
inline constexpr std::uint64_t kPageSize = 4096U;

inline constexpr std::uint8_t kDmarFlagIntrRemap = 0x01U;
inline constexpr std::uint8_t kDmarFlagX2ApicOptOut = 0x02U;
inline constexpr std::uint8_t kDmarFlagDmaCtrlPlatformOptIn = 0x04U;

inline constexpr std::uint8_t kDmarDeviceScopeEndpoint = 0x01U;
inline constexpr std::uint8_t kDmarDeviceScopeBridge = 0x02U;
inline constexpr std::uint8_t kDmarDeviceScopeIoApic = 0x03U;
inline constexpr std::uint8_t kDmarDeviceScopeHpet = 0x04U;
inline constexpr std::uint8_t kDmarDeviceScopeNamespace = 0x05U;

enum class ErrorCode : std::uint8_t {
    None = 0,
    NullBuffer,
    TableTooSmall,
    InvalidSignature,
    LengthOutOfBounds,
    ChecksumMismatch,
    InvalidReservedBits,
    InvalidSubtable,
    SubtableLengthTooSmall,
    SubtableOutOfBounds,
    TrailingBytes,
    UnknownSubtable,
    InvalidDeviceScope,
    InvalidDeviceScopeType,
    InvalidDeviceScopePath,
    InvalidDrhdAlignment,
    InvalidIvhdAlignment,
    DuplicateIncludePciAll,
    MissingHardwareUnit,
    MalformedIvhdEntry,
    AddressOverflow
};

struct Error {
    ErrorCode code{ErrorCode::None};
    std::size_t offset{0U};
    std::string detail;

    explicit operator bool() const noexcept
    {
        return code != ErrorCode::None;
    }
};

template <typename T>
class Result {
public:
    Result(T value) : value_(std::move(value)) {}
    explicit Result(Error error) : error_(std::move(error)) {}

    bool has_value() const noexcept
    {
        return error_.code == ErrorCode::None;
    }

    bool ok() const noexcept
    {
        return has_value();
    }

    explicit operator bool() const noexcept
    {
        return has_value();
    }

    T& value() &
    {
        if (!has_value()) {
            std::abort();
        }
        return value_;
    }

    const T& value() const&
    {
        if (!has_value()) {
            std::abort();
        }
        return value_;
    }

    T&& value() &&
    {
        if (!has_value()) {
            std::abort();
        }
        return std::move(value_);
    }

    const Error& error() const noexcept
    {
        return error_;
    }

private:
    T value_{};
    Error error_{};
};

struct ByteSpan {
    const std::uint8_t* data{nullptr};
    std::size_t size{0U};

    ByteSpan() = default;
    ByteSpan(const std::uint8_t* bytes, std::size_t byte_count)
        : data(bytes), size(byte_count)
    {
    }

    template <std::size_t N>
    explicit ByteSpan(const std::array<std::uint8_t, N>& bytes) : data(bytes.data()), size(bytes.size())
    {
    }

    explicit ByteSpan(const std::vector<std::uint8_t>& bytes) : data(bytes.data()), size(bytes.size())
    {
    }

    bool empty() const noexcept
    {
        return data == nullptr || size == 0U;
    }
};

struct TableHeader {
    std::array<char, 4> signature{};
    std::uint32_t length{0U};
    std::uint8_t revision{0U};
    std::uint8_t checksum{0U};
    std::array<char, 6> oem_id{};
    std::array<char, 8> oem_table_id{};
    std::uint32_t oem_revision{0U};
    std::uint32_t creator_id{0U};
    std::uint32_t creator_revision{0U};

    std::string signature_string() const;
};

Result<TableHeader> parse_table_header(ByteSpan bytes, const std::array<char, 4>& expected_signature);
Result<TableHeader> parse_table_header(ByteSpan bytes, const char (&expected_signature)[5]);

struct PciPathElement {
    std::uint8_t device_function{0U};
    std::uint8_t reserved{0U};

    std::uint8_t device() const noexcept;
    std::uint8_t function() const noexcept;
    std::uint16_t bdf(std::uint8_t bus) const noexcept;
};

struct DeviceScope {
    std::uint8_t type{0U};
    std::uint8_t enumeration_id{0U};
    std::uint8_t start_bus{0U};
    std::vector<PciPathElement> path;
    std::uint16_t segment{0U};

    bool is_pci() const noexcept;
    std::optional<std::uint16_t> primary_bdf() const noexcept;
};

enum class DmarSubtableType : std::uint16_t {
    Drhd = 0U,
    Rmrr = 1U,
    Atsr = 2U
};

struct Drhd {
    bool include_pci_all{false};
    std::uint16_t segment{0U};
    std::uint64_t register_base{0U};
    std::vector<DeviceScope> device_scopes;
};

struct Rmrr {
    std::uint16_t segment{0U};
    std::uint64_t base{0U};
    std::uint64_t limit{0U};
    std::vector<DeviceScope> device_scopes;
};

struct Atsr {
    bool all_ports{false};
    std::uint16_t segment{0U};
    std::vector<DeviceScope> device_scopes;
};

struct DmarTable {
    TableHeader header;
    std::uint8_t host_address_width{0U};
    std::uint8_t flags{0U};
    std::vector<Drhd> drhds;
    std::vector<Rmrr> rmrr;
    std::vector<Atsr> atsr;

    bool intr_remap() const noexcept;
    bool x2apic_opt_out() const noexcept;
    bool dma_ctrl_platform_opt_in() const noexcept;
    std::uint8_t physical_address_width() const noexcept;
};

enum class IvhdEntryKind : std::uint8_t {
    Pad4 = 0U,
    All = 1U,
    Select = 2U,
    RangeStart = 3U,
    RangeEnd = 4U,
    Pad8 = 64U,
    NotUsed = 65U,
    AliasSelect = 66U,
    AliasRangeStart = 67U,
    ExtendedSelect = 70U,
    ExtendedRangeStart = 71U,
    Special = 72U,
    Unknown = 0xFFU
};

struct IvhdEntry {
    std::uint8_t type{0U};
    std::uint16_t device_id{0U};
    std::uint8_t data_setting{0U};
    std::uint32_t extended_data{0U};
    std::uint16_t alias_device_id{0U};
    std::uint8_t alias_data_setting{0U};
    std::uint16_t range_end_device_id{0U};
    std::uint8_t physical_length{4U};
    std::size_t offset{0U};

    IvhdEntryKind kind() const noexcept;
    bool is_range() const noexcept;
};

struct Ivhd {
    std::uint8_t type{0U};
    std::uint8_t flags{0U};
    std::uint16_t device_id{0U};
    std::uint16_t capability_offset{0U};
    std::uint64_t base_address{0U};
    std::uint16_t segment{0U};
    std::uint16_t iommu_info{0U};
    std::uint32_t feature_reporting{0U};
    bool has_extended_feature_reporting{false};
    std::uint64_t extended_feature_reporting{0U};
    std::vector<IvhdEntry> entries;
};

struct Ivmd {
    std::uint8_t type{0U};
    std::uint8_t flags{0U};
    std::uint16_t device_id{0U};
    std::uint16_t auxiliary_data{0U};
    std::uint64_t base{0U};
    std::uint64_t memory_length{0U};
    std::uint64_t limit{0U};
    bool address_overflow{false};
};

struct IvrsInfo {
    std::uint32_t raw{0U};

    bool extended_feature_support() const noexcept;
    bool preboot_dma_remap() const noexcept;
    std::uint8_t guest_virtual_address_width() const noexcept;
    std::uint8_t physical_address_width() const noexcept;
    std::uint8_t virtual_address_width() const noexcept;
};

struct IvrsTable {
    TableHeader header;
    IvrsInfo info;
    std::vector<Ivhd> ivhds;
    std::vector<Ivmd> ivmds;
};

Result<DmarTable> parse_dmar(ByteSpan bytes);
Result<DmarTable> parse_dmar(const std::vector<std::uint8_t>& bytes);
Result<DmarTable> parse_dmar(const std::uint8_t* bytes, std::size_t size);
Result<IvrsTable> parse_ivrs(ByteSpan bytes);
Result<IvrsTable> parse_ivrs(const std::vector<std::uint8_t>& bytes);
Result<IvrsTable> parse_ivrs(const std::uint8_t* bytes, std::size_t size);

enum class MemoryType : std::uint8_t {
    ConventionalRam = 0,
    KernelText,
    KernelData,
    KernelReserved,
    HypervisorText,
    HypervisorData,
    HypervisorReserved,
    AcpiReserved,
    FirmwareReserved,
    Mmio,
    Reserved,
    Unknown
};

struct MemoryRegion {
    std::uint64_t base{0U};
    std::uint64_t limit{0U};
    MemoryType type{MemoryType::Unknown};
    std::string label;

    static MemoryRegion from_length(
        std::uint64_t base_address,
        std::uint64_t length,
        MemoryType memory_type,
        std::string name = {});
};

using MemoryMap = std::vector<MemoryRegion>;

struct PciDevice {
    std::uint16_t segment{0U};
    std::uint16_t bdf{0U};
    std::string label;
};

using PciInventory = std::vector<PciDevice>;

inline std::uint16_t make_bdf(std::uint8_t bus, std::uint8_t device, std::uint8_t function) noexcept
{
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(bus) << 8U) |
        (static_cast<std::uint16_t>(device & 0x1FU) << 3U) |
        static_cast<std::uint16_t>(function & 0x07U));
}

inline std::uint8_t bdf_bus(std::uint16_t bdf) noexcept
{
    return static_cast<std::uint8_t>(bdf >> 8U);
}

inline std::uint8_t bdf_device(std::uint16_t bdf) noexcept
{
    return static_cast<std::uint8_t>((bdf >> 3U) & 0x1FU);
}

inline std::uint8_t bdf_function(std::uint16_t bdf) noexcept
{
    return static_cast<std::uint8_t>(bdf & 0x07U);
}

enum class AuditSeverity : std::uint8_t {
    Warning = 0,
    Error,
    Critical
};

enum class AuditCode : std::uint8_t {
    InvalidMemoryMap = 0,
    OverlappingMemoryMap,
    RmrrUnaligned,
    RmrrEmpty,
    RmrrAddressOverflow,
    RmrrOutOfWidth,
    RmrrOverlapsKernel,
    RmrrOverlapsConventionalRam,
    RmrrNotFirmwareReserved,
    IvmdUnaligned,
    IvmdEmpty,
    IvmdAddressOverflow,
    IvmdOutOfWidth,
    IvmdOverlapsKernel,
    IvmdOverlapsConventionalRam,
    IvmdNotFirmwareReserved,
    DuplicateIncludePciAll,
    DuplicateIvhdAll,
    BdfOwnershipConflict,
    OrphanPcieSegment,
    UnclaimedPciDevice,
    InvalidPciDevice
};

struct AuditFinding {
    AuditCode code{AuditCode::InvalidMemoryMap};
    AuditSeverity severity{AuditSeverity::Error};
    std::string message;
    std::uint64_t region_base{0U};
    std::uint64_t region_limit{0U};
    std::uint16_t segment{0U};
    std::uint16_t bdf{0U};
    std::size_t unit_index{0U};
};

struct AuditReport {
    std::vector<AuditFinding> findings;

    bool ok() const noexcept;
    bool blocked() const noexcept;
    std::size_t error_count() const noexcept;
};

struct AuditOptions {
    bool require_reserved_coverage{true};
    bool reject_bdf_ownership_conflicts{true};
    bool reject_orphan_pcie_segments{true};
    bool reject_unclaimed_pci_devices{true};
    std::uint8_t physical_address_width_override{0U};
    std::uint8_t fallback_physical_address_width{52U};
};

AuditReport audit_dmar(
    const DmarTable& table,
    const MemoryMap& memory_map,
    const PciInventory& pci_devices = {},
    const AuditOptions& options = {});

AuditReport audit_ivrs(
    const IvrsTable& table,
    const MemoryMap& memory_map,
    const PciInventory& pci_devices = {},
    const AuditOptions& options = {});

struct PlatformTables {
    std::optional<DmarTable> dmar;
    std::optional<IvrsTable> ivrs;
};

AuditReport audit_platform(
    const PlatformTables& tables,
    const MemoryMap& memory_map,
    const PciInventory& pci_devices = {},
    const AuditOptions& options = {});

} // namespace acpi_dma
