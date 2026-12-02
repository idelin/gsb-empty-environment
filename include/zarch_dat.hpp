#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zarch {
namespace dat {

constexpr std::uint64_t kPageSize = 4ULL * 1024ULL;
constexpr std::uint64_t kSegmentFrameSize = 1024ULL * 1024ULL;
constexpr std::uint64_t kRegionFrameSize = 2ULL * 1024ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t kTranslationEntrySize = 8ULL;
constexpr std::size_t kMaximumTraceSteps = 5;

enum class DesignationType : std::uint8_t {
    Segment = 0,
    RegionThird = 1,
    RegionSecond = 2,
    RegionFirst = 3,
};

enum class TableLevel : std::uint8_t {
    Segment = 0,
    RegionThird = 1,
    RegionSecond = 2,
    RegionFirst = 3,
    Page = 4,
};

enum class AccessType : std::uint8_t {
    Read = 0,
    Write = 1,
    Fetch = 2,
};

enum class Fault : std::uint8_t {
    None = 0,
    InvalidArgument,
    AsceReservedBitsSet,
    AsceTableMisaligned,
    AsceTableOutOfRange,
    HigherIndexNonZero,
    TableBaseMisaligned,
    TableIndexOutOfRange,
    EntryOutOfRange,
    RegionEntryInvalid,
    SegmentEntryInvalid,
    PageEntryInvalid,
    TableTypeMismatch,
    FormatControlViolation,
    EdatFrameMisaligned,
    AddressOverflow,
    AccessCrossesFrame,
    PhysicalOutOfRange,
    StorageKeyUnavailable,
    StorageKeyInvalid,
    DatProtectionViolation,
    StorageKeyViolation,
    FetchProtectionViolation,
    InstructionExecutionViolation,
    LowAddressViolation,
};

const char* designation_type_name(DesignationType type) noexcept;
const char* table_level_name(TableLevel level) noexcept;
const char* access_type_name(AccessType access) noexcept;
const char* fault_name(Fault fault) noexcept;

struct Asce {
    std::uint64_t raw = 0;
    DesignationType designation = DesignationType::Segment;
    bool real_space = false;
    bool private_space = false;
    bool subspace_group = false;
    bool storage_alteration_event = false;
    bool space_switch_event = false;
    std::uint64_t table_origin = 0;
    std::uint64_t table_origin_field = 0;
    std::uint8_t table_length = 0;
    bool reserved_bits_zero = true;
};

struct RegionTableEntry {
    std::uint64_t raw = 0;
    TableLevel level = TableLevel::RegionFirst;
    std::uint64_t table_origin = 0;
    std::uint64_t table_origin_field = 0;
    std::uint8_t table_offset = 0;
    std::uint8_t table_length = 0;
    std::uint8_t table_type = 0;
    bool invalid = false;
    bool dat_protection = false;
    bool format_control = false;
    bool common_bit = false;
    bool large_frame = false;
    bool frame_aligned = true;
    std::uint64_t frame_base = 0;
    std::uint64_t frame_size = 0;
    bool accf_valid = false;
    std::uint8_t access_control = 0;
    bool fetch_protection = false;
    bool instruction_execution_protection = false;
};

struct SegmentTableEntry {
    std::uint64_t raw = 0;
    bool format_control = false;
    bool invalid = false;
    bool dat_protection = false;
    bool common_segment = false;
    std::uint8_t table_type = 0;
    std::uint64_t page_table_origin = 0;
    std::uint64_t page_table_origin_field = 0;
    bool large_frame = false;
    bool frame_aligned = true;
    std::uint64_t frame_base = 0;
    std::uint64_t frame_size = 0;
    bool accf_valid = false;
    std::uint8_t access_control = 0;
    bool fetch_protection = false;
    bool instruction_execution_protection = false;
};

struct PageTableEntry {
    std::uint64_t raw = 0;
    std::uint64_t frame_base = 0;
    std::uint64_t page_frame_real_address = 0;
    bool zero_bit = false;
    bool invalid = false;
    bool dat_protection = false;
    bool change_recording_override = false;
};

struct StorageKey {
    std::uint8_t access_key = 0;
    bool fetch_protection = false;
    bool reference = false;
    bool change = false;
};

Asce parse_asce(std::uint64_t raw) noexcept;
RegionTableEntry parse_region_table_entry(std::uint64_t raw, TableLevel level) noexcept;
SegmentTableEntry parse_segment_table_entry(std::uint64_t raw) noexcept;
PageTableEntry parse_page_table_entry(std::uint64_t raw) noexcept;
StorageKey parse_storage_key(std::uint8_t raw) noexcept;

inline RegionTableEntry parse_rfte(std::uint64_t raw) noexcept {
    return parse_region_table_entry(raw, TableLevel::RegionFirst);
}

inline RegionTableEntry parse_rste(std::uint64_t raw) noexcept {
    return parse_region_table_entry(raw, TableLevel::RegionSecond);
}

inline RegionTableEntry parse_rtte(std::uint64_t raw) noexcept {
    return parse_region_table_entry(raw, TableLevel::RegionThird);
}

inline SegmentTableEntry parse_ste(std::uint64_t raw) noexcept {
    return parse_segment_table_entry(raw);
}

inline PageTableEntry parse_pte(std::uint64_t raw) noexcept {
    return parse_page_table_entry(raw);
}

struct MemoryView {
    const std::uint8_t* data = nullptr;
    std::uint64_t size = 0;
    std::uint64_t host_physical_limit = 0;
};

struct StorageKeyView {
    const std::uint8_t* keys = nullptr;
    std::uint64_t count = 0;
};

struct TranslationContext {
    MemoryView memory{};
    StorageKeyView storage_keys{};
    std::uint8_t psw_key = 0;
};

struct Permissions {
    bool read = false;
    bool write = false;
    bool fetch = false;
};

bool operator==(const Permissions& lhs, const Permissions& rhs) noexcept;
bool operator!=(const Permissions& lhs, const Permissions& rhs) noexcept;

struct TraceStep {
    TableLevel level = TableLevel::RegionFirst;
    std::uint64_t table_base = 0;
    std::uint64_t entry_address = 0;
    std::uint64_t entry_raw = 0;
    std::uint32_t index = 0;
    std::uint8_t table_offset = 0;
    std::uint8_t table_length = 0;
    bool invalid = false;
    bool dat_protection = false;
    bool large_frame = false;
};

struct TranslationResult {
    Fault fault = Fault::None;
    std::uint64_t virtual_address = 0;
    std::uint64_t physical_address = 0;
    std::uint64_t mapping_base = 0;
    std::uint64_t mapping_size = 0;
    std::uint64_t physical_frame = 0;
    StorageKey storage_key{};
    std::uint8_t psw_key = 0;
    bool key_match = false;
    bool dat_protected = false;
    bool fetch_protected = false;
    bool instruction_execution_protection = false;
    bool low_address_protected = false;
    bool large_frame = false;
    bool real_space = false;
    Permissions permissions{};
    std::array<TraceStep, kMaximumTraceSteps> trace{};
    std::uint8_t trace_count = 0;

    bool ok() const noexcept { return fault == Fault::None; }
};

bool read_be64(const MemoryView& memory, std::uint64_t physical_address,
               std::uint64_t& value) noexcept;

TranslationResult translate(std::uint64_t raw_asce, std::uint64_t virtual_address,
                            AccessType access, const TranslationContext& context,
                            std::uint64_t length = 1) noexcept;

struct AddressSpace {
    std::uint64_t id = 0;
    std::uint64_t asce = 0;
};

struct AccessProbe {
    std::uint64_t address_space_id = 0;
    std::uint64_t virtual_address = 0;
    AccessType access = AccessType::Read;
    std::uint64_t length = 1;
};

struct AliasConflict {
    std::uint64_t physical_frame = 0;
    std::uint64_t asce_a = 0;
    std::uint64_t asce_b = 0;
    std::uint64_t address_space_a = 0;
    std::uint64_t address_space_b = 0;
    std::uint64_t virtual_address_a = 0;
    std::uint64_t virtual_address_b = 0;
    Permissions permissions_a{};
    Permissions permissions_b{};
};

std::vector<AliasConflict> detect_conflicting_aliases(
    const std::vector<AddressSpace>& address_spaces,
    const std::vector<AccessProbe>& probes,
    const TranslationContext& context);

}  // namespace dat
}  // namespace zarch
