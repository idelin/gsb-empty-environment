#include "acpi_dma.hpp"

#include <algorithm>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <tuple>

namespace acpi_dma {
namespace {

std::uint16_t read_u16(const std::uint8_t* data, std::size_t offset) noexcept
{
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(data[offset]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[offset + 1U]) << 8U));
}

std::uint32_t read_u32(const std::uint8_t* data, std::size_t offset) noexcept
{
    std::uint32_t value = 0U;
    for (std::size_t index = 0U; index < 4U; ++index) {
        value |= static_cast<std::uint32_t>(data[offset + index])
            << static_cast<unsigned int>(index * 8U);
    }
    return value;
}

std::uint64_t read_u64(const std::uint8_t* data, std::size_t offset) noexcept
{
    std::uint64_t value = 0U;
    for (std::size_t index = 0U; index < 8U; ++index) {
        value |= static_cast<std::uint64_t>(data[offset + index])
            << static_cast<unsigned int>(index * 8U);
    }
    return value;
}

Error make_error(ErrorCode code, std::size_t offset, std::string detail)
{
    Error error;
    error.code = code;
    error.offset = offset;
    error.detail = std::move(detail);
    return error;
}

std::string signature_to_string(const std::uint8_t* data)
{
    std::string signature;
    signature.reserve(4U);
    for (std::size_t index = 0U; index < 4U; ++index) {
        signature.push_back(static_cast<char>(data[index]));
    }
    return signature;
}

template <typename T>
Result<T> fail(ErrorCode code, std::size_t offset, std::string detail)
{
    return Result<T>(make_error(code, offset, std::move(detail)));
}

Result<std::vector<DeviceScope>> parse_device_scopes(
    const std::uint8_t* data,
    std::size_t begin,
    std::size_t end,
    std::uint16_t segment)
{
    std::vector<DeviceScope> scopes;
    std::size_t cursor = begin;

    while (cursor < end) {
        const std::size_t remaining = end - cursor;
        if (remaining < 2U) {
            return fail<std::vector<DeviceScope>>(
                ErrorCode::TrailingBytes,
                cursor,
                "dangling byte at end of device-scope list");
        }

        const std::uint8_t entry_type = data[cursor];
        const std::uint8_t entry_length = data[cursor + 1U];
        if (entry_length < 6U) {
            return fail<std::vector<DeviceScope>>(
                ErrorCode::InvalidDeviceScope,
                cursor,
                "device scope is shorter than its 6-byte fixed header");
        }
        if (static_cast<std::size_t>(entry_length) > remaining) {
            return fail<std::vector<DeviceScope>>(
                ErrorCode::SubtableOutOfBounds,
                cursor,
                "device scope extends past its parent subtable");
        }
        if (((static_cast<unsigned int>(entry_length) - 6U) & 1U) != 0U) {
            return fail<std::vector<DeviceScope>>(
                ErrorCode::InvalidDeviceScopePath,
                cursor,
                "device scope path does not consist of 2-byte entries");
        }

        if (entry_type < kDmarDeviceScopeEndpoint || entry_type > kDmarDeviceScopeNamespace) {
            return fail<std::vector<DeviceScope>>(
                ErrorCode::InvalidDeviceScopeType,
                cursor,
                "unknown DMAR device-scope type");
        }

        DeviceScope scope;
        scope.type = entry_type;
        scope.segment = segment;
        scope.enumeration_id = data[cursor + 4U];
        scope.start_bus = data[cursor + 5U];

        const std::size_t path_bytes = static_cast<std::size_t>(entry_length) - 6U;
        scope.path.reserve(path_bytes / 2U);
        for (std::size_t path_offset = 0U; path_offset < path_bytes; path_offset += 2U) {
            PciPathElement element;
            element.device_function = data[cursor + 6U + path_offset];
            element.reserved = data[cursor + 7U + path_offset];
            scope.path.push_back(element);
        }

        if (entry_type == kDmarDeviceScopeEndpoint && scope.path.size() != 1U) {
            return fail<std::vector<DeviceScope>>(
                ErrorCode::InvalidDeviceScopePath,
                cursor,
                "PCI endpoint scope must contain exactly one path entry");
        }
        if (entry_type == kDmarDeviceScopeBridge && scope.path.empty()) {
            return fail<std::vector<DeviceScope>>(
                ErrorCode::InvalidDeviceScopePath,
                cursor,
                "PCI bridge scope must contain at least one path entry");
        }
        if (entry_type >= kDmarDeviceScopeIoApic && !scope.path.empty()) {
            return fail<std::vector<DeviceScope>>(
                ErrorCode::InvalidDeviceScopePath,
                cursor,
                "non-PCI device scope must not contain a PCI path");
        }

        scopes.push_back(std::move(scope));
        cursor += static_cast<std::size_t>(entry_length);
    }

    return scopes;
}

bool is_sensitive_memory(MemoryType type) noexcept
{
    switch (type) {
    case MemoryType::KernelText:
    case MemoryType::KernelData:
    case MemoryType::KernelReserved:
    case MemoryType::HypervisorText:
    case MemoryType::HypervisorData:
    case MemoryType::HypervisorReserved:
        return true;
    default:
        return false;
    }
}

bool is_firmware_reserved_memory(MemoryType type) noexcept
{
    switch (type) {
    case MemoryType::AcpiReserved:
    case MemoryType::FirmwareReserved:
    case MemoryType::Mmio:
    case MemoryType::Reserved:
        return true;
    default:
        return false;
    }
}

const char* memory_type_name(MemoryType type) noexcept
{
    switch (type) {
    case MemoryType::ConventionalRam:
        return "conventional RAM";
    case MemoryType::KernelText:
        return "kernel text";
    case MemoryType::KernelData:
        return "kernel data";
    case MemoryType::KernelReserved:
        return "kernel reserved memory";
    case MemoryType::HypervisorText:
        return "hypervisor text";
    case MemoryType::HypervisorData:
        return "hypervisor data";
    case MemoryType::HypervisorReserved:
        return "hypervisor reserved memory";
    case MemoryType::AcpiReserved:
        return "ACPI reserved memory";
    case MemoryType::FirmwareReserved:
        return "firmware reserved memory";
    case MemoryType::Mmio:
        return "MMIO";
    case MemoryType::Reserved:
        return "reserved memory";
    case MemoryType::Unknown:
        return "unknown memory";
    }
    return "unknown memory";
}

bool intervals_overlap(std::uint64_t first_base, std::uint64_t first_limit,
    std::uint64_t second_base, std::uint64_t second_limit) noexcept
{
    return first_base < second_limit && second_base < first_limit;
}

bool region_fits_width(std::uint64_t base, std::uint64_t limit, std::uint8_t width) noexcept
{
    (void)base;
    if (width == 0U || width >= 64U) {
        return true;
    }
    const std::uint64_t exclusive_limit = std::uint64_t{1U} << width;
    return limit <= exclusive_limit;
}

void add_finding(
    AuditReport& report,
    AuditCode code,
    AuditSeverity severity,
    std::string message,
    std::uint64_t region_base = 0U,
    std::uint64_t region_limit = 0U,
    std::uint16_t segment = 0U,
    std::uint16_t bdf = 0U,
    std::size_t unit_index = 0U)
{
    AuditFinding finding;
    finding.code = code;
    finding.severity = severity;
    finding.message = std::move(message);
    finding.region_base = region_base;
    finding.region_limit = region_limit;
    finding.segment = segment;
    finding.bdf = bdf;
    finding.unit_index = unit_index;
    report.findings.push_back(std::move(finding));
}

bool validate_memory_map(const MemoryMap& memory_map, AuditReport& report)
{
    bool valid = true;
    for (std::size_t index = 0U; index < memory_map.size(); ++index) {
        const MemoryRegion& region = memory_map[index];
        if (region.base >= region.limit) {
            valid = false;
            add_finding(
                report,
                AuditCode::InvalidMemoryMap,
                AuditSeverity::Error,
                "memory-map region " + std::to_string(index) + " has base >= limit",
                region.base,
                region.limit);
        }
    }
    return valid;
}

std::vector<MemoryRegion> sorted_valid_memory_map(
    const MemoryMap& memory_map,
    AuditReport& report)
{
    std::vector<MemoryRegion> sorted;
    sorted.reserve(memory_map.size());
    for (const MemoryRegion& region : memory_map) {
        if (region.base < region.limit) {
            sorted.push_back(region);
        }
    }

    std::sort(sorted.begin(), sorted.end(), [](const MemoryRegion& left, const MemoryRegion& right) {
        if (left.base != right.base) {
            return left.base < right.base;
        }
        return left.limit < right.limit;
    });

    for (std::size_t index = 1U; index < sorted.size(); ++index) {
        if (sorted[index - 1U].limit > sorted[index].base) {
            add_finding(
                report,
                AuditCode::OverlappingMemoryMap,
                AuditSeverity::Error,
                "memory-map regions overlap at physical address "
                    + std::to_string(sorted[index].base),
                sorted[index].base,
                sorted[index].limit);
        }
    }
    return sorted;
}

void audit_region_against_memory(
    AuditReport& report,
    std::uint64_t base,
    std::uint64_t limit,
    std::uint8_t address_width,
    const std::vector<MemoryRegion>& memory_map,
    const AuditOptions& options,
    bool is_ivmd,
    const std::string& description)
{
    const AuditCode unaligned_code = is_ivmd ? AuditCode::IvmdUnaligned : AuditCode::RmrrUnaligned;
    const AuditCode empty_code = is_ivmd ? AuditCode::IvmdEmpty : AuditCode::RmrrEmpty;
    const AuditCode width_code = is_ivmd ? AuditCode::IvmdOutOfWidth : AuditCode::RmrrOutOfWidth;
    const AuditCode kernel_code =
        is_ivmd ? AuditCode::IvmdOverlapsKernel : AuditCode::RmrrOverlapsKernel;
    const AuditCode conventional_code = is_ivmd
        ? AuditCode::IvmdOverlapsConventionalRam
        : AuditCode::RmrrOverlapsConventionalRam;
    const AuditCode reserved_code =
        is_ivmd ? AuditCode::IvmdNotFirmwareReserved : AuditCode::RmrrNotFirmwareReserved;

    if (base >= limit) {
        add_finding(
            report,
            empty_code,
            AuditSeverity::Critical,
            description + " has base >= limit",
            base,
            limit);
        return;
    }

    if ((base % kPageSize) != 0U || (limit % kPageSize) != 0U) {
        add_finding(
            report,
            unaligned_code,
            AuditSeverity::Critical,
            description + " is not 4 KiB aligned",
            base,
            limit);
    }

    if (!region_fits_width(base, limit, address_width)) {
        add_finding(
            report,
            width_code,
            AuditSeverity::Critical,
            description + " exceeds the reported physical address width",
            base,
            limit);
    }

    if (memory_map.empty()) {
        return;
    }

    for (const MemoryRegion& region : memory_map) {
        if (!intervals_overlap(base, limit, region.base, region.limit)) {
            continue;
        }

        if (is_sensitive_memory(region.type)) {
            add_finding(
                report,
                kernel_code,
                AuditSeverity::Critical,
                description + " overlaps " + memory_type_name(region.type)
                    + (region.label.empty() ? std::string() : " (" + region.label + ")"),
                base,
                limit);
        } else if (region.type == MemoryType::ConventionalRam) {
            add_finding(
                report,
                conventional_code,
                AuditSeverity::Critical,
                description + " overlaps conventional RAM"
                    + (region.label.empty() ? std::string() : " (" + region.label + ")"),
                base,
                limit);
        }
    }

    if (!options.require_reserved_coverage) {
        return;
    }

    std::uint64_t cursor = base;
    for (const MemoryRegion& region : memory_map) {
        if (!is_firmware_reserved_memory(region.type) || region.limit <= cursor) {
            continue;
        }
        if (region.base > cursor) {
            const std::uint64_t gap_end = std::min(region.base, limit);
            add_finding(
                report,
                reserved_code,
                AuditSeverity::Critical,
                description + " is not fully covered by firmware-reserved memory",
                cursor,
                gap_end);
            return;
        }
        cursor = region.limit;
        if (cursor >= limit) {
            return;
        }
    }

    add_finding(
        report,
        reserved_code,
        AuditSeverity::Critical,
        description + " is not fully covered by firmware-reserved memory",
        cursor,
        limit);
}

struct BdfClaim {
    std::uint16_t segment{0U};
    std::uint16_t first_bdf{0U};
    std::uint16_t last_bdf{0U};
    std::size_t unit_index{0U};
    std::string source;
    bool include_all{false};
};

bool claim_contains(const BdfClaim& claim, std::uint16_t segment, std::uint16_t bdf) noexcept
{
    return claim.segment == segment && claim.first_bdf <= bdf && bdf <= claim.last_bdf;
}

void check_bdf_claims(const std::vector<BdfClaim>& claims, AuditReport& report)
{
    std::set<std::tuple<std::uint16_t, std::size_t, std::size_t>> reported;
    for (std::size_t first = 0U; first < claims.size(); ++first) {
        for (std::size_t second = first + 1U; second < claims.size(); ++second) {
            const BdfClaim& lhs = claims[first];
            const BdfClaim& rhs = claims[second];
            if (lhs.include_all || rhs.include_all
                || lhs.unit_index == rhs.unit_index || lhs.segment != rhs.segment) {
                continue;
            }
            if (lhs.last_bdf < rhs.first_bdf || rhs.last_bdf < lhs.first_bdf) {
                continue;
            }

            const std::size_t low_unit = std::min(lhs.unit_index, rhs.unit_index);
            const std::size_t high_unit = std::max(lhs.unit_index, rhs.unit_index);
            const auto key = std::make_tuple(lhs.segment, low_unit, high_unit);
            if (!reported.insert(key).second) {
                continue;
            }

            const std::uint16_t overlap_bdf = std::max(lhs.first_bdf, rhs.first_bdf);
            add_finding(
                report,
                AuditCode::BdfOwnershipConflict,
                AuditSeverity::Critical,
                "IOMMU units " + std::to_string(low_unit) + " and "
                    + std::to_string(high_unit) + " both claim segment "
                    + std::to_string(lhs.segment) + " BDF "
                    + std::to_string(overlap_bdf),
                0U,
                0U,
                lhs.segment,
                overlap_bdf);
        }
    }
}

void report_orphan_segment(
    AuditReport& report,
    std::uint16_t segment,
    const std::string& source)
{
    add_finding(
        report,
        AuditCode::OrphanPcieSegment,
        AuditSeverity::Critical,
        "PCI segment " + std::to_string(segment) + " is referenced by " + source
            + " but has no DMA-remapping unit",
        0U,
        0U,
        segment);
}

void check_pci_inventory(
    const PciInventory& pci_devices,
    const std::vector<BdfClaim>& claims,
    AuditReport& report,
    const AuditOptions& options)
{
    for (const PciDevice& device : pci_devices) {
        std::set<std::size_t> explicit_owners;
        std::set<std::size_t> all_owners;
        for (const BdfClaim& claim : claims) {
            if (claim_contains(claim, device.segment, device.bdf)) {
                if (claim.include_all) {
                    all_owners.insert(claim.unit_index);
                } else {
                    explicit_owners.insert(claim.unit_index);
                }
            }
        }
        const std::set<std::size_t>& owners =
            explicit_owners.empty() ? all_owners : explicit_owners;

        const std::string label =
            device.label.empty() ? "PCI device" : ("PCI device " + device.label);
        if (owners.empty() && options.reject_unclaimed_pci_devices) {
            add_finding(
                report,
                AuditCode::UnclaimedPciDevice,
                AuditSeverity::Critical,
                label + " is not claimed by any IOMMU unit",
                0U,
                0U,
                device.segment,
                device.bdf);
        }
        if (options.reject_bdf_ownership_conflicts && owners.size() > 1U) {
            const std::size_t first_owner = *owners.begin();
            const std::size_t last_owner = *owners.rbegin();
            add_finding(
                report,
                AuditCode::BdfOwnershipConflict,
                AuditSeverity::Critical,
                label + " is claimed by multiple IOMMU units (" + std::to_string(first_owner)
                    + ", " + std::to_string(last_owner) + ")",
                0U,
                0U,
                device.segment,
                device.bdf);
        }
    }
}

std::uint8_t effective_width(
    std::uint8_t table_width,
    const AuditOptions& options) noexcept
{
    if (options.physical_address_width_override != 0U) {
        return options.physical_address_width_override;
    }
    if (table_width != 0U) {
        return table_width;
    }
    return options.fallback_physical_address_width;
}

} // namespace

std::string TableHeader::signature_string() const
{
    return std::string(signature.data(), signature.size());
}

Result<TableHeader> parse_table_header(
    ByteSpan bytes,
    const std::array<char, 4>& expected_signature)
{
    if (bytes.data == nullptr || bytes.size == 0U) {
        return fail<TableHeader>(ErrorCode::NullBuffer, 0U, "ACPI table buffer is null or empty");
    }
    if (bytes.size < kSdtHeaderSize) {
        return fail<TableHeader>(
            ErrorCode::TableTooSmall,
            bytes.size,
            "ACPI SDT header is shorter than 36 bytes");
    }

    const std::uint32_t declared_length = read_u32(bytes.data, 4U);
    if (declared_length < kSdtHeaderSize) {
        return fail<TableHeader>(
            ErrorCode::LengthOutOfBounds,
            4U,
            "declared ACPI table length is smaller than the 36-byte header");
    }
    if (static_cast<std::size_t>(declared_length) > bytes.size) {
        return fail<TableHeader>(
            ErrorCode::LengthOutOfBounds,
            4U,
            "declared ACPI table length exceeds the supplied buffer");
    }

    for (std::size_t index = 0U; index < 4U; ++index) {
        if (bytes.data[index] != static_cast<std::uint8_t>(expected_signature[index])) {
            return fail<TableHeader>(
                ErrorCode::InvalidSignature,
                0U,
                "expected ACPI signature " + std::string(expected_signature.data(), 4U)
                    + " but found " + signature_to_string(bytes.data));
        }
    }

    std::uint8_t checksum = 0U;
    const std::size_t length = static_cast<std::size_t>(declared_length);
    for (std::size_t index = 0U; index < length; ++index) {
        checksum = static_cast<std::uint8_t>(checksum + bytes.data[index]);
    }
    if (checksum != 0U) {
        return fail<TableHeader>(
            ErrorCode::ChecksumMismatch,
            9U,
            "ACPI table byte checksum does not sum to zero modulo 256");
    }

    TableHeader header;
    for (std::size_t index = 0U; index < header.signature.size(); ++index) {
        header.signature[index] = static_cast<char>(bytes.data[index]);
    }
    header.length = declared_length;
    header.revision = bytes.data[8U];
    header.checksum = bytes.data[9U];
    for (std::size_t index = 0U; index < header.oem_id.size(); ++index) {
        header.oem_id[index] = static_cast<char>(bytes.data[10U + index]);
    }
    for (std::size_t index = 0U; index < header.oem_table_id.size(); ++index) {
        header.oem_table_id[index] = static_cast<char>(bytes.data[16U + index]);
    }
    header.oem_revision = read_u32(bytes.data, 24U);
    header.creator_id = read_u32(bytes.data, 28U);
    header.creator_revision = read_u32(bytes.data, 32U);
    return header;
}

Result<TableHeader> parse_table_header(
    ByteSpan bytes,
    const char (&expected_signature)[5])
{
    const std::array<char, 4> expected{
        expected_signature[0],
        expected_signature[1],
        expected_signature[2],
        expected_signature[3]};
    return parse_table_header(bytes, expected);
}

std::uint8_t PciPathElement::device() const noexcept
{
    return static_cast<std::uint8_t>((device_function >> 3U) & 0x1FU);
}

std::uint8_t PciPathElement::function() const noexcept
{
    return static_cast<std::uint8_t>(device_function & 0x07U);
}

std::uint16_t PciPathElement::bdf(std::uint8_t bus) const noexcept
{
    return make_bdf(bus, device(), function());
}

bool DeviceScope::is_pci() const noexcept
{
    return type == kDmarDeviceScopeEndpoint || type == kDmarDeviceScopeBridge;
}

std::optional<std::uint16_t> DeviceScope::primary_bdf() const noexcept
{
    if (!is_pci() || path.empty()) {
        return std::nullopt;
    }
    if (type == kDmarDeviceScopeEndpoint) {
        return path.back().bdf(start_bus);
    }
    return path.front().bdf(start_bus);
}

bool DmarTable::intr_remap() const noexcept
{
    return (flags & kDmarFlagIntrRemap) != 0U;
}

bool DmarTable::x2apic_opt_out() const noexcept
{
    return (flags & kDmarFlagX2ApicOptOut) != 0U;
}

bool DmarTable::dma_ctrl_platform_opt_in() const noexcept
{
    return (flags & kDmarFlagDmaCtrlPlatformOptIn) != 0U;
}

std::uint8_t DmarTable::physical_address_width() const noexcept
{
    return static_cast<std::uint8_t>((host_address_width & 0x3FU) + 1U);
}

IvhdEntryKind IvhdEntry::kind() const noexcept
{
    switch (type) {
    case 0U:
        return IvhdEntryKind::Pad4;
    case 1U:
        return IvhdEntryKind::All;
    case 2U:
        return IvhdEntryKind::Select;
    case 3U:
        return IvhdEntryKind::RangeStart;
    case 4U:
        return IvhdEntryKind::RangeEnd;
    case 64U:
        return IvhdEntryKind::Pad8;
    case 65U:
        return IvhdEntryKind::NotUsed;
    case 66U:
        return IvhdEntryKind::AliasSelect;
    case 67U:
        return IvhdEntryKind::AliasRangeStart;
    case 70U:
        return IvhdEntryKind::ExtendedSelect;
    case 71U:
        return IvhdEntryKind::ExtendedRangeStart;
    case 72U:
        return IvhdEntryKind::Special;
    default:
        return IvhdEntryKind::Unknown;
    }
}

bool IvhdEntry::is_range() const noexcept
{
    const IvhdEntryKind entry_kind = kind();
    return entry_kind == IvhdEntryKind::RangeStart
        || entry_kind == IvhdEntryKind::AliasRangeStart
        || entry_kind == IvhdEntryKind::ExtendedRangeStart;
}

bool IvrsInfo::extended_feature_support() const noexcept
{
    return (raw & 0x00000001U) != 0U;
}

bool IvrsInfo::preboot_dma_remap() const noexcept
{
    return (raw & 0x00000002U) != 0U;
}

std::uint8_t IvrsInfo::guest_virtual_address_width() const noexcept
{
    return static_cast<std::uint8_t>((raw >> 5U) & 0x07U);
}

std::uint8_t IvrsInfo::physical_address_width() const noexcept
{
    return static_cast<std::uint8_t>((raw >> 8U) & 0x7FU);
}

std::uint8_t IvrsInfo::virtual_address_width() const noexcept
{
    return static_cast<std::uint8_t>((raw >> 15U) & 0x7FU);
}

Result<DmarTable> parse_dmar(ByteSpan bytes)
{
    const Result<TableHeader> header_result = parse_table_header(bytes, "DMAR");
    if (!header_result) {
        return Result<DmarTable>(header_result.error());
    }

    const TableHeader& header = header_result.value();
    const std::size_t table_length = static_cast<std::size_t>(header.length);
    if (table_length < kDmarHeaderSize) {
        return fail<DmarTable>(
            ErrorCode::LengthOutOfBounds,
            36U,
            "DMAR table is shorter than its 48-byte fixed header");
    }

    DmarTable table;
    table.header = header;
    table.host_address_width = bytes.data[36U];
    table.flags = bytes.data[37U];
    if ((table.host_address_width & 0xC0U) != 0U) {
        return fail<DmarTable>(
            ErrorCode::InvalidReservedBits,
            36U,
            "DMAR host-address-width reserved bits are non-zero");
    }
    if ((table.flags & 0xF8U) != 0U) {
        return fail<DmarTable>(
            ErrorCode::InvalidReservedBits,
            37U,
            "DMAR flags contain non-zero reserved bits");
    }

    std::set<std::uint16_t> include_all_segments;
    std::size_t cursor = kDmarHeaderSize;
    while (cursor < table_length) {
        const std::size_t remaining = table_length - cursor;
        if (remaining < 4U) {
            return fail<DmarTable>(
                ErrorCode::TrailingBytes,
                cursor,
                "dangling bytes after the last DMAR subtable");
        }

        const std::uint16_t subtable_type = read_u16(bytes.data, cursor);
        const std::uint16_t subtable_length = read_u16(bytes.data, cursor + 2U);
        if (subtable_length < 4U) {
            return fail<DmarTable>(
                ErrorCode::SubtableLengthTooSmall,
                cursor,
                "DMAR subtable length is smaller than its 4-byte header");
        }
        if (static_cast<std::size_t>(subtable_length) > remaining) {
            return fail<DmarTable>(
                ErrorCode::SubtableOutOfBounds,
                cursor,
                "DMAR subtable extends past the declared table length");
        }

        const std::size_t subtable_end = cursor + static_cast<std::size_t>(subtable_length);
        switch (subtable_type) {
        case static_cast<std::uint16_t>(DmarSubtableType::Drhd): {
            if (subtable_length < 16U) {
                return fail<DmarTable>(
                    ErrorCode::SubtableLengthTooSmall,
                    cursor,
                    "DRHD subtable is shorter than 16 bytes");
            }
            const std::uint8_t flags = bytes.data[cursor + 4U];
            if ((flags & 0xFEU) != 0U) {
                return fail<DmarTable>(
                    ErrorCode::InvalidReservedBits,
                    cursor + 4U,
                    "DRHD flags contain non-zero reserved bits");
            }

            Drhd drhd;
            drhd.include_pci_all = (flags & 0x01U) != 0U;
            drhd.segment = read_u16(bytes.data, cursor + 6U);
            drhd.register_base = read_u64(bytes.data, cursor + 8U);
            if ((drhd.register_base % kPageSize) != 0U) {
                return fail<DmarTable>(
                    ErrorCode::InvalidDrhdAlignment,
                    cursor + 8U,
                    "DRHD register base address is not 4 KiB aligned");
            }

            Result<std::vector<DeviceScope>> scope_result = parse_device_scopes(
                bytes.data,
                cursor + 16U,
                subtable_end,
                drhd.segment);
            if (!scope_result) {
                return Result<DmarTable>(scope_result.error());
            }
            drhd.device_scopes = std::move(scope_result).value();

            if (drhd.include_pci_all) {
                if (!include_all_segments.insert(drhd.segment).second) {
                    return fail<DmarTable>(
                        ErrorCode::DuplicateIncludePciAll,
                        cursor,
                        "more than one DRHD sets INCLUDE_PCI_ALL for the same segment");
                }
            }
            table.drhds.push_back(std::move(drhd));
            break;
        }
        case static_cast<std::uint16_t>(DmarSubtableType::Rmrr): {
            if (subtable_length < 24U) {
                return fail<DmarTable>(
                    ErrorCode::SubtableLengthTooSmall,
                    cursor,
                    "RMRR subtable is shorter than 24 bytes");
            }

            Rmrr rmrr;
            rmrr.segment = read_u16(bytes.data, cursor + 6U);
            rmrr.base = read_u64(bytes.data, cursor + 8U);
            rmrr.limit = read_u64(bytes.data, cursor + 16U);

            Result<std::vector<DeviceScope>> scope_result = parse_device_scopes(
                bytes.data,
                cursor + 24U,
                subtable_end,
                rmrr.segment);
            if (!scope_result) {
                return Result<DmarTable>(scope_result.error());
            }
            rmrr.device_scopes = std::move(scope_result).value();
            table.rmrr.push_back(std::move(rmrr));
            break;
        }
        case static_cast<std::uint16_t>(DmarSubtableType::Atsr): {
            if (subtable_length < 8U) {
                return fail<DmarTable>(
                    ErrorCode::SubtableLengthTooSmall,
                    cursor,
                    "ATSR subtable is shorter than 8 bytes");
            }
            const std::uint8_t flags = bytes.data[cursor + 4U];
            if ((flags & 0xFEU) != 0U) {
                return fail<DmarTable>(
                    ErrorCode::InvalidReservedBits,
                    cursor + 4U,
                    "ATSR flags contain non-zero reserved bits");
            }

            Atsr atsr;
            atsr.all_ports = (flags & 0x01U) != 0U;
            atsr.segment = read_u16(bytes.data, cursor + 6U);
            Result<std::vector<DeviceScope>> scope_result = parse_device_scopes(
                bytes.data,
                cursor + 8U,
                subtable_end,
                atsr.segment);
            if (!scope_result) {
                return Result<DmarTable>(scope_result.error());
            }
            atsr.device_scopes = std::move(scope_result).value();
            table.atsr.push_back(std::move(atsr));
            break;
        }
        default:
            return fail<DmarTable>(
                ErrorCode::UnknownSubtable,
                cursor,
                "unsupported DMAR subtable type " + std::to_string(subtable_type));
        }

        cursor += static_cast<std::size_t>(subtable_length);
    }

    if (table.drhds.empty()) {
        return fail<DmarTable>(
            ErrorCode::MissingHardwareUnit,
            kDmarHeaderSize,
            "DMAR table contains no DRHD hardware unit");
    }

    return table;
}

Result<DmarTable> parse_dmar(const std::vector<std::uint8_t>& bytes)
{
    return parse_dmar(ByteSpan(bytes));
}

Result<DmarTable> parse_dmar(const std::uint8_t* bytes, std::size_t size)
{
    return parse_dmar(ByteSpan(bytes, size));
}

Result<IvrsTable> parse_ivrs(ByteSpan bytes)
{
    const Result<TableHeader> header_result = parse_table_header(bytes, "IVRS");
    if (!header_result) {
        return Result<IvrsTable>(header_result.error());
    }

    const TableHeader& header = header_result.value();
    const std::size_t table_length = static_cast<std::size_t>(header.length);
    if (table_length < kIvrsHeaderSize) {
        return fail<IvrsTable>(
            ErrorCode::LengthOutOfBounds,
            36U,
            "IVRS table is shorter than its 48-byte fixed header");
    }
    if ((read_u64(bytes.data, 40U)) != 0U) {
        return fail<IvrsTable>(
            ErrorCode::InvalidReservedBits,
            40U,
            "IVRS reserved field is non-zero");
    }

    IvrsTable table;
    table.header = header;
    table.info.raw = read_u32(bytes.data, 36U);

    std::size_t cursor = kIvrsHeaderSize;
    while (cursor < table_length) {
        const std::size_t remaining = table_length - cursor;
        if (remaining < 4U) {
            return fail<IvrsTable>(
                ErrorCode::TrailingBytes,
                cursor,
                "dangling bytes after the last IVRS subtable");
        }

        const std::uint8_t subtable_type = bytes.data[cursor];
        const std::uint16_t subtable_length = read_u16(bytes.data, cursor + 2U);
        if (subtable_length < 4U) {
            return fail<IvrsTable>(
                ErrorCode::SubtableLengthTooSmall,
                cursor,
                "IVRS subtable length is smaller than its 4-byte header");
        }
        if (static_cast<std::size_t>(subtable_length) > remaining) {
            return fail<IvrsTable>(
                ErrorCode::SubtableOutOfBounds,
                cursor,
                "IVRS subtable extends past the declared table length");
        }
        const std::size_t subtable_end = cursor + static_cast<std::size_t>(subtable_length);

        if (subtable_type == 0x10U || subtable_type == 0x11U || subtable_type == 0x40U) {
            const std::size_t fixed_header =
                subtable_type == 0x10U ? 24U : 40U;
            if (subtable_length < fixed_header) {
                return fail<IvrsTable>(
                    ErrorCode::SubtableLengthTooSmall,
                    cursor,
                    "IVHD subtable is shorter than its fixed header");
            }

            Ivhd ivhd;
            ivhd.type = subtable_type;
            ivhd.flags = bytes.data[cursor + 1U];
            ivhd.device_id = read_u16(bytes.data, cursor + 4U);
            ivhd.capability_offset = read_u16(bytes.data, cursor + 6U);
            ivhd.base_address = read_u64(bytes.data, cursor + 8U);
            ivhd.segment = read_u16(bytes.data, cursor + 16U);
            ivhd.iommu_info = read_u16(bytes.data, cursor + 18U);
            ivhd.feature_reporting = read_u32(bytes.data, cursor + 20U);
            if ((ivhd.base_address % kPageSize) != 0U) {
                return fail<IvrsTable>(
                    ErrorCode::InvalidIvhdAlignment,
                    cursor + 8U,
                    "IVHD IOMMU base address is not 4 KiB aligned");
            }
            if (subtable_type != 0x10U) {
                ivhd.has_extended_feature_reporting = true;
                ivhd.extended_feature_reporting = read_u64(bytes.data, cursor + 24U);
                if (read_u64(bytes.data, cursor + 32U) != 0U) {
                    return fail<IvrsTable>(
                        ErrorCode::InvalidReservedBits,
                        cursor + 32U,
                        "IVHD 0x11/0x40 reserved field is non-zero");
                }
            }

            std::size_t entry_cursor = cursor + fixed_header;
            while (entry_cursor < subtable_end) {
                const std::size_t entry_remaining = subtable_end - entry_cursor;
                if (entry_remaining < 4U) {
                    return fail<IvrsTable>(
                        ErrorCode::MalformedIvhdEntry,
                        entry_cursor,
                        "dangling bytes at the end of an IVHD entry list");
                }

                const std::uint8_t entry_type = bytes.data[entry_cursor];
                IvhdEntry entry;
                entry.type = entry_type;
                entry.device_id = read_u16(bytes.data, entry_cursor + 1U);
                entry.data_setting = bytes.data[entry_cursor + 3U];
                entry.offset = entry_cursor;

                switch (entry_type) {
                case 0U:
                case 1U:
                case 2U:
                    entry.physical_length = 4U;
                    entry_cursor += 4U;
                    break;
                case 3U: {
                    if (entry_remaining < 8U || bytes.data[entry_cursor + 4U] != 4U) {
                        return fail<IvrsTable>(
                            ErrorCode::MalformedIvhdEntry,
                            entry_cursor,
                            "IVHD range start is not followed by a range end");
                    }
                    entry.range_end_device_id = read_u16(bytes.data, entry_cursor + 5U);
                    entry.physical_length = 8U;
                    entry_cursor += 8U;
                    break;
                }
                case 4U:
                    return fail<IvrsTable>(
                        ErrorCode::MalformedIvhdEntry,
                        entry_cursor,
                        "IVHD range end has no preceding range start");
                case 64U:
                case 65U:
                    entry.physical_length = 8U;
                    entry_cursor += 8U;
                    break;
                case 66U:
                    if (entry_remaining < 8U) {
                        return fail<IvrsTable>(
                            ErrorCode::MalformedIvhdEntry,
                            entry_cursor,
                            "truncated IVHD alias-select entry");
                    }
                    entry.alias_device_id = read_u16(bytes.data, entry_cursor + 5U);
                    entry.alias_data_setting = bytes.data[entry_cursor + 7U];
                    entry.physical_length = 8U;
                    entry_cursor += 8U;
                    break;
                case 67U:
                    if (entry_remaining < 12U || bytes.data[entry_cursor + 8U] != 4U) {
                        return fail<IvrsTable>(
                            ErrorCode::MalformedIvhdEntry,
                            entry_cursor,
                            "IVHD alias range is truncated or lacks a range end");
                    }
                    entry.alias_device_id = read_u16(bytes.data, entry_cursor + 5U);
                    entry.alias_data_setting = bytes.data[entry_cursor + 7U];
                    entry.range_end_device_id = read_u16(bytes.data, entry_cursor + 9U);
                    entry.physical_length = 12U;
                    entry_cursor += 12U;
                    break;
                case 70U:
                    if (entry_remaining < 8U) {
                        return fail<IvrsTable>(
                            ErrorCode::MalformedIvhdEntry,
                            entry_cursor,
                            "truncated IVHD extended-select entry");
                    }
                    entry.extended_data = read_u32(bytes.data, entry_cursor + 4U);
                    entry.physical_length = 8U;
                    entry_cursor += 8U;
                    break;
                case 71U:
                    if (entry_remaining < 12U || bytes.data[entry_cursor + 8U] != 4U) {
                        return fail<IvrsTable>(
                            ErrorCode::MalformedIvhdEntry,
                            entry_cursor,
                            "IVHD extended range is truncated or lacks a range end");
                    }
                    entry.extended_data = read_u32(bytes.data, entry_cursor + 4U);
                    entry.range_end_device_id = read_u16(bytes.data, entry_cursor + 9U);
                    entry.physical_length = 12U;
                    entry_cursor += 12U;
                    break;
                case 72U:
                    if (entry_remaining < 8U) {
                        return fail<IvrsTable>(
                            ErrorCode::MalformedIvhdEntry,
                            entry_cursor,
                            "truncated IVHD special-device entry");
                    }
                    entry.extended_data = read_u32(bytes.data, entry_cursor + 4U);
                    entry.physical_length = 8U;
                    entry_cursor += 8U;
                    break;
                default:
                    return fail<IvrsTable>(
                        ErrorCode::MalformedIvhdEntry,
                        entry_cursor,
                        "unsupported IVHD device-entry type "
                            + std::to_string(entry_type));
                }
                ivhd.entries.push_back(std::move(entry));
            }

            table.ivhds.push_back(std::move(ivhd));
        } else if (subtable_type >= 0x20U && subtable_type <= 0x22U) {
            if (subtable_length < 32U) {
                return fail<IvrsTable>(
                    ErrorCode::SubtableLengthTooSmall,
                    cursor,
                    "IVMD subtable is shorter than 32 bytes");
            }

            Ivmd ivmd;
            ivmd.type = subtable_type;
            ivmd.flags = bytes.data[cursor + 1U];
            ivmd.device_id = read_u16(bytes.data, cursor + 4U);
            ivmd.auxiliary_data = read_u16(bytes.data, cursor + 6U);
            ivmd.base = read_u64(bytes.data, cursor + 16U);
            ivmd.memory_length = read_u64(bytes.data, cursor + 24U);
            if (ivmd.memory_length > std::numeric_limits<std::uint64_t>::max() - ivmd.base) {
                ivmd.address_overflow = true;
            } else {
                ivmd.limit = ivmd.base + ivmd.memory_length;
            }
            table.ivmds.push_back(std::move(ivmd));
        } else {
            return fail<IvrsTable>(
                ErrorCode::UnknownSubtable,
                cursor,
                "unsupported IVRS subtable type " + std::to_string(subtable_type));
        }

        cursor += static_cast<std::size_t>(subtable_length);
    }

    if (table.ivhds.empty()) {
        return fail<IvrsTable>(
            ErrorCode::MissingHardwareUnit,
            kIvrsHeaderSize,
            "IVRS table contains no IVHD hardware unit");
    }

    return table;
}

Result<IvrsTable> parse_ivrs(const std::vector<std::uint8_t>& bytes)
{
    return parse_ivrs(ByteSpan(bytes));
}

Result<IvrsTable> parse_ivrs(const std::uint8_t* bytes, std::size_t size)
{
    return parse_ivrs(ByteSpan(bytes, size));
}

MemoryRegion MemoryRegion::from_length(
    std::uint64_t base_address,
    std::uint64_t length,
    MemoryType memory_type,
    std::string name)
{
    MemoryRegion region;
    region.base = base_address;
    region.type = memory_type;
    region.label = std::move(name);
    if (length > std::numeric_limits<std::uint64_t>::max() - base_address) {
        region.limit = 0U;
    } else {
        region.limit = base_address + length;
    }
    return region;
}

bool AuditReport::ok() const noexcept
{
    for (const AuditFinding& finding : findings) {
        if (finding.severity >= AuditSeverity::Error) {
            return false;
        }
    }
    return true;
}

bool AuditReport::blocked() const noexcept
{
    return !ok();
}

std::size_t AuditReport::error_count() const noexcept
{
    std::size_t count = 0U;
    for (const AuditFinding& finding : findings) {
        if (finding.severity >= AuditSeverity::Error) {
            ++count;
        }
    }
    return count;
}

AuditReport audit_dmar(
    const DmarTable& table,
    const MemoryMap& memory_map,
    const PciInventory& pci_devices,
    const AuditOptions& options)
{
    AuditReport report;
    validate_memory_map(memory_map, report);
    const std::vector<MemoryRegion> sorted_map = sorted_valid_memory_map(memory_map, report);
    const std::uint8_t address_width =
        effective_width(table.physical_address_width(), options);

    std::set<std::uint16_t> unit_segments;
    std::map<std::uint16_t, std::size_t> include_all_owner;
    std::vector<BdfClaim> claims;

    for (std::size_t index = 0U; index < table.drhds.size(); ++index) {
        const Drhd& drhd = table.drhds[index];
        unit_segments.insert(drhd.segment);

        if (drhd.include_pci_all) {
            const auto owner = include_all_owner.find(drhd.segment);
            if (owner != include_all_owner.end()) {
                add_finding(
                    report,
                    AuditCode::DuplicateIncludePciAll,
                    AuditSeverity::Critical,
                    "DRHD units " + std::to_string(owner->second) + " and "
                        + std::to_string(index) + " both set INCLUDE_PCI_ALL",
                    0U,
                    0U,
                    drhd.segment,
                    0U,
                    index);
            } else {
                include_all_owner.emplace(drhd.segment, index);
            }

            BdfClaim claim;
            claim.segment = drhd.segment;
            claim.first_bdf = 0U;
            claim.last_bdf = std::numeric_limits<std::uint16_t>::max();
            claim.unit_index = index;
            claim.source = "DRHD INCLUDE_PCI_ALL";
            claim.include_all = true;
            claims.push_back(std::move(claim));
            continue;
        }

        for (const DeviceScope& scope : drhd.device_scopes) {
            const std::optional<std::uint16_t> bdf = scope.primary_bdf();
            if (!bdf.has_value()) {
                continue;
            }
            BdfClaim claim;
            claim.segment = drhd.segment;
            claim.first_bdf = *bdf;
            claim.last_bdf = *bdf;
            claim.unit_index = index;
            claim.source = "DRHD device scope";
            claims.push_back(std::move(claim));
        }
    }

    if (options.reject_bdf_ownership_conflicts) {
        check_bdf_claims(claims, report);
    }

    if (options.reject_orphan_pcie_segments) {
        std::set<std::uint16_t> referenced_segments;
        for (const Rmrr& rmrr : table.rmrr) {
            referenced_segments.insert(rmrr.segment);
        }
        for (const Atsr& atsr : table.atsr) {
            referenced_segments.insert(atsr.segment);
        }
        for (const PciDevice& device : pci_devices) {
            referenced_segments.insert(device.segment);
        }
        for (const std::uint16_t segment : referenced_segments) {
            if (unit_segments.find(segment) == unit_segments.end()) {
                report_orphan_segment(report, segment, "DMAR memory or ATS data");
            }
        }
    }

    for (std::size_t index = 0U; index < table.rmrr.size(); ++index) {
        const Rmrr& rmrr = table.rmrr[index];
        audit_region_against_memory(
            report,
            rmrr.base,
            rmrr.limit,
            address_width,
            sorted_map,
            options,
            false,
            "RMRR[" + std::to_string(index) + "]");
    }

    if (options.reject_unclaimed_pci_devices
        || options.reject_bdf_ownership_conflicts) {
        check_pci_inventory(pci_devices, claims, report, options);
    }

    return report;
}

AuditReport audit_ivrs(
    const IvrsTable& table,
    const MemoryMap& memory_map,
    const PciInventory& pci_devices,
    const AuditOptions& options)
{
    AuditReport report;
    validate_memory_map(memory_map, report);
    const std::vector<MemoryRegion> sorted_map = sorted_valid_memory_map(memory_map, report);
    const std::uint8_t address_width =
        effective_width(table.info.physical_address_width(), options);

    std::set<std::uint16_t> unit_segments;
    std::set<std::uint16_t> segment_with_all;
    std::vector<BdfClaim> claims;

    for (std::size_t index = 0U; index < table.ivhds.size(); ++index) {
        const Ivhd& ivhd = table.ivhds[index];
        unit_segments.insert(ivhd.segment);

        bool has_all = false;
        for (const IvhdEntry& entry : ivhd.entries) {
            if (entry.kind() == IvhdEntryKind::All) {
                has_all = true;
                break;
            }
        }

        if (has_all) {
            if (!segment_with_all.insert(ivhd.segment).second) {
                add_finding(
                    report,
                    AuditCode::DuplicateIvhdAll,
                    AuditSeverity::Critical,
                    "multiple IVHD units claim all devices in segment "
                        + std::to_string(ivhd.segment),
                    0U,
                    0U,
                    ivhd.segment,
                    0U,
                    index);
            }

            BdfClaim claim;
            claim.segment = ivhd.segment;
            claim.first_bdf = 0U;
            claim.last_bdf = std::numeric_limits<std::uint16_t>::max();
            claim.unit_index = index;
            claim.source = "IVHD all-devices entry";
            claim.include_all = true;
            claims.push_back(std::move(claim));
            continue;
        }

        for (const IvhdEntry& entry : ivhd.entries) {
            switch (entry.kind()) {
            case IvhdEntryKind::Select:
            case IvhdEntryKind::ExtendedSelect: {
                BdfClaim claim;
                claim.segment = ivhd.segment;
                claim.first_bdf = entry.device_id;
                claim.last_bdf = entry.device_id;
                claim.unit_index = index;
                claim.source = "IVHD select entry";
                claims.push_back(std::move(claim));
                break;
            }
            case IvhdEntryKind::AliasSelect: {
                BdfClaim claim;
                claim.segment = ivhd.segment;
                claim.first_bdf = entry.device_id;
                claim.last_bdf = entry.device_id;
                claim.unit_index = index;
                claim.source = "IVHD alias-select entry";
                claims.push_back(std::move(claim));

                claim.first_bdf = entry.alias_device_id;
                claim.last_bdf = entry.alias_device_id;
                claims.push_back(std::move(claim));
                break;
            }
            case IvhdEntryKind::RangeStart:
            case IvhdEntryKind::AliasRangeStart:
            case IvhdEntryKind::ExtendedRangeStart: {
                BdfClaim claim;
                claim.segment = ivhd.segment;
                claim.first_bdf = std::min(entry.device_id, entry.range_end_device_id);
                claim.last_bdf = std::max(entry.device_id, entry.range_end_device_id);
                claim.unit_index = index;
                claim.source = "IVHD range entry";
                claims.push_back(std::move(claim));
                break;
            }
            default:
                break;
            }
        }
    }

    if (options.reject_bdf_ownership_conflicts) {
        check_bdf_claims(claims, report);
    }

    if (options.reject_orphan_pcie_segments) {
        std::set<std::uint16_t> referenced_segments;
        for (const PciDevice& device : pci_devices) {
            referenced_segments.insert(device.segment);
        }
        for (const std::uint16_t segment : referenced_segments) {
            if (unit_segments.find(segment) == unit_segments.end()) {
                report_orphan_segment(report, segment, "PCI inventory");
            }
        }
    }

    for (std::size_t index = 0U; index < table.ivmds.size(); ++index) {
        const Ivmd& ivmd = table.ivmds[index];
        if (ivmd.address_overflow) {
            add_finding(
                report,
                AuditCode::IvmdAddressOverflow,
                AuditSeverity::Critical,
                "IVMD[" + std::to_string(index)
                    + "] memory range wraps around the 64-bit address space",
                ivmd.base,
                0U);
            continue;
        }
        audit_region_against_memory(
            report,
            ivmd.base,
            ivmd.limit,
            address_width,
            sorted_map,
            options,
            true,
            "IVMD[" + std::to_string(index) + "]");
    }

    if (options.reject_unclaimed_pci_devices
        || options.reject_bdf_ownership_conflicts) {
        check_pci_inventory(pci_devices, claims, report, options);
    }

    return report;
}

AuditReport audit_platform(
    const PlatformTables& tables,
    const MemoryMap& memory_map,
    const PciInventory& pci_devices,
    const AuditOptions& options)
{
    AuditReport report;
    if (tables.dmar.has_value()) {
        AuditReport dmar_report = audit_dmar(*tables.dmar, memory_map, pci_devices, options);
        report.findings.insert(
            report.findings.end(),
            std::make_move_iterator(dmar_report.findings.begin()),
            std::make_move_iterator(dmar_report.findings.end()));
    }
    if (tables.ivrs.has_value()) {
        AuditReport ivrs_report = audit_ivrs(*tables.ivrs, memory_map, pci_devices, options);
        report.findings.insert(
            report.findings.end(),
            std::make_move_iterator(ivrs_report.findings.begin()),
            std::make_move_iterator(ivrs_report.findings.end()));
    }
    return report;
}

} // namespace acpi_dma
