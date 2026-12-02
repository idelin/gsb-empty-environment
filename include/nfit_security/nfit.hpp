#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nfit_security {

inline constexpr std::size_t kAcpiHeaderSize = 36;
inline constexpr std::size_t kNfitHeaderSize = 40;
inline constexpr std::uint64_t kDefaultPageSize = 4096;

enum class StructureType : std::uint16_t {
    SpaRange = 0,
    RegionMapping = 1,
    Interleave = 2,
    SmbiosManagement = 3,
    ControlRegion = 4,
    BlockDataWindow = 5,
    FlushHint = 6,
    PlatformCapabilities = 7,
};

enum class GuidCategory {
    Unknown,
    ByteAddressablePersistentMemory,
    ControlRegion,
    BlockDataWindow,
    VolatileMemory,
    VolatileVirtualDisk,
    VolatileVirtualCd,
    PersistentVirtualDisk,
    PersistentVirtualCd,
};

enum class Severity {
    Error,
    Warning,
};

enum class IssueCode {
    None = 0,
    BufferTooSmall,
    BadSignature,
    TableLengthTooSmall,
    TableLengthExceedsBuffer,
    BadChecksum,
    NfitReservedNonZero,
    StructureHeaderTruncated,
    StructureLengthOutOfBounds,
    StructureMinimumLength,
    StructureLengthMismatch,
    ReservedFieldNonZero,
    UndefinedFlags,
    UnknownAddressGuid,
    DuplicateSpaIndex,
    ZeroSpaIndex,
    InvalidSpaLength,
    RangeNotPageAligned,
    AddressWrap,
    SpaRangesOverlap,
    HostRangeInvalid,
    HostReservedConflict,
    DuplicateStructureIndex,
    DanglingSpaReference,
    DanglingInterleaveReference,
    DanglingControlReference,
    MappingExceedsSpa,
    MappingOffsetOverflow,
    InterleaveProductOverflow,
    InterleaveArrayOutOfBounds,
    InterleaveInvalidLineSize,
    InterleaveWaysMismatch,
    UnknownStructureRejected,
    EmptyNfit,
};

struct Guid {
    std::array<std::uint8_t, 16> bytes{};

    bool operator==(const Guid& other) const { return bytes == other.bytes; }
    bool operator!=(const Guid& other) const { return bytes != other.bytes; }

    static std::optional<Guid> parse_canonical(std::string_view text);
    std::string canonical_string() const;
    bool is_zero() const;
};

GuidCategory classify_guid(const Guid& guid);
const std::vector<Guid>& known_nfit_guids();

bool checked_add_u64(std::uint64_t left, std::uint64_t right, std::uint64_t& result);
bool checked_mul_u64(std::uint64_t left, std::uint64_t right, std::uint64_t& result);

struct PhysicalRange {
    std::uint64_t base = 0;
    std::uint64_t length = 0;
    std::string label;

    bool end_checked(std::uint64_t& end) const;
    bool contains(std::uint64_t address) const;
};

bool ranges_overlap(const PhysicalRange& left, const PhysicalRange& right);

struct AcpiHeader {
    std::array<char, 4> signature{};
    std::uint32_t length = 0;
    std::uint8_t revision = 0;
    std::uint8_t checksum = 0;
    std::array<char, 6> oem_id{};
    std::array<char, 8> oem_table_id{};
    std::uint32_t oem_revision = 0;
    std::array<char, 4> creator_id{};
    std::uint32_t creator_revision = 0;
    std::uint32_t nfit_reserved = 0;

    std::string signature_text() const;
    std::string oem_id_text() const;
    std::string oem_table_id_text() const;
    std::string creator_id_text() const;
};

struct SpaRange {
    std::uint16_t structure_type = 0;
    std::uint16_t structure_length = 0;
    std::uint16_t index = 0;
    std::uint16_t flags = 0;
    std::uint32_t reserved = 0;
    std::uint32_t proximity_domain = 0;
    Guid address_guid{};
    std::uint64_t base = 0;
    std::uint64_t length = 0;
    std::uint64_t memory_mapping_attribute = 0;
    std::uint64_t location_cookie = 0;
    bool has_location_cookie = false;
    std::size_t offset = 0;

    PhysicalRange physical_range() const { return {base, length, "SPA " + std::to_string(index)}; }
};

struct RegionMapping {
    std::uint16_t structure_type = 1;
    std::uint16_t structure_length = 0;
    std::uint32_t device_handle = 0;
    std::uint16_t memory_device_physical_id = 0;
    std::uint16_t memory_device_region_id = 0;
    std::uint16_t spa_index = 0;
    std::uint16_t control_region_index = 0;
    std::uint64_t region_size = 0;
    std::uint64_t region_offset = 0;
    std::uint64_t physical_address_region_base = 0;
    std::uint16_t interleave_index = 0;
    std::uint16_t interleave_ways = 0;
    std::uint16_t state_flags = 0;
    std::uint16_t reserved = 0;
    std::size_t offset = 0;
};

struct Interleave {
    std::uint16_t structure_type = 2;
    std::uint16_t structure_length = 0;
    std::uint16_t index = 0;
    std::uint16_t line_count = 0;
    std::uint32_t line_size = 0;
    std::uint64_t line_span = 0;
    bool line_span_overflow = false;
    std::vector<std::uint32_t> offsets;
    std::size_t offset = 0;
};

struct ControlRegion {
    std::uint16_t structure_type = 4;
    std::uint16_t structure_length = 0;
    std::uint16_t index = 0;
    std::uint16_t vendor_id = 0;
    std::uint16_t device_id = 0;
    std::uint16_t revision_id = 0;
    std::uint16_t subsystem_vendor_id = 0;
    std::uint16_t subsystem_device_id = 0;
    std::uint16_t subsystem_revision_id = 0;
    std::uint8_t valid_fields = 0;
    std::uint8_t manufacturing_location = 0;
    std::uint16_t manufacturing_date = 0;
    std::uint16_t manufacturing_reserved = 0;
    std::uint32_t serial_number = 0;
    std::uint16_t region_format_code = 0;
    std::uint16_t block_control_windows = 0;
    std::uint64_t block_control_window_size = 0;
    std::uint64_t command_register_offset = 0;
    std::uint64_t command_register_size = 0;
    std::uint64_t status_register_offset = 0;
    std::uint64_t status_register_size = 0;
    std::uint16_t flags = 0;
    std::array<std::uint8_t, 6> tail_reserved{};
    std::size_t offset = 0;
};

struct FlushHint {
    std::uint16_t structure_type = 6;
    std::uint16_t structure_length = 0;
    std::uint32_t device_handle = 0;
    std::uint16_t hint_count = 0;
    std::array<std::uint8_t, 6> reserved{};
    std::vector<std::uint64_t> addresses;
    std::size_t offset = 0;
};

struct OtherStructure {
    std::uint16_t type = 0;
    std::uint16_t length = 0;
    std::size_t offset = 0;
    std::vector<std::uint8_t> raw;
};

struct Issue {
    Severity severity = Severity::Error;
    IssueCode code = IssueCode::None;
    std::string message;
    std::size_t offset = 0;
    std::uint16_t structure_type = 0xFFFF;
    std::uint32_t structure_index = 0xFFFFFFFFu;
};

struct ValidationReport {
    std::vector<Issue> issues;

    bool ok() const;
    bool has_code(IssueCode code) const;
    std::vector<const Issue*> errors() const;
    void add_error(IssueCode code, std::string message, std::size_t offset = 0,
                   std::uint16_t structure_type = 0xFFFF, std::uint32_t structure_index = 0xFFFFFFFFu);
    void add_warning(IssueCode code, std::string message, std::size_t offset = 0,
                     std::uint16_t structure_type = 0xFFFF, std::uint32_t structure_index = 0xFFFFFFFFu);
    std::string to_string() const;
};

struct GuidAllowlist {
    std::vector<Guid> guids;
    bool include_known_nfit_guids = true;

    bool contains(const Guid& guid) const;
    static GuidAllowlist default_allowlist();
};

struct ValidationOptions {
    std::vector<PhysicalRange> host_reserved_ranges;
    GuidAllowlist guid_allowlist = GuidAllowlist::default_allowlist();
    std::uint64_t page_size = kDefaultPageSize;
    bool enforce_page_alignment = true;
    bool enforce_mapping_interleave_ways = true;
    bool reject_unknown_structures = false;
};

struct NfitTable {
    AcpiHeader header{};
    std::vector<SpaRange> spa_ranges;
    std::vector<RegionMapping> region_mappings;
    std::vector<Interleave> interleaves;
    std::vector<ControlRegion> control_regions;
    std::vector<FlushHint> flush_hints;
    std::vector<OtherStructure> other_structures;

    const SpaRange* find_spa(std::uint16_t index) const;
    const Interleave* find_interleave(std::uint16_t index) const;
    const ControlRegion* find_control_region(std::uint16_t index) const;
    std::vector<const SpaRange*> ranges_containing(std::uint64_t address) const;
    std::vector<const RegionMapping*> mappings_for_spa(std::uint16_t spa_index) const;
    std::vector<const FlushHint*> flush_hints_for_device(std::uint32_t device_handle) const;
};

struct NfitParseResult {
    bool ok = false;
    NfitTable table;
    ValidationReport report;
};

NfitTable decode_nfit(const std::uint8_t* data, std::size_t size, ValidationReport& report);
NfitTable decode_nfit(const std::vector<std::uint8_t>& buffer, ValidationReport& report);
void validate_nfit(const NfitTable& table, const ValidationOptions& options, ValidationReport& report);
NfitParseResult parse_nfit(const std::uint8_t* data, std::size_t size, const ValidationOptions& options = {});
NfitParseResult parse_nfit(const std::vector<std::uint8_t>& buffer, const ValidationOptions& options = {});

std::string issue_code_name(IssueCode code);

} // namespace nfit_security
