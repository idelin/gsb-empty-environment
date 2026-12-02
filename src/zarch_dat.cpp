#include "zarch_dat.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace zarch {
namespace dat {
namespace {

constexpr std::uint64_t kOriginMask = ~0xFFFULL;
constexpr std::uint64_t kLargeFrame1Mask = ~0xFFFFFULL;
constexpr std::uint64_t kLargeFrame2Mask = 0xFFFFFFFF80000000ULL;
constexpr std::uint64_t kEdat1ReservedAlignment = 0x000E0000ULL;
constexpr std::uint64_t kEdat2ReservedAlignment = 0x7FFE0000ULL;

constexpr std::uint64_t kBit53 = 0x400ULL;
constexpr std::uint64_t kBit54 = 0x200ULL;
constexpr std::uint64_t kBit55 = 0x100ULL;
constexpr std::uint64_t kBit58 = 0x20ULL;
constexpr std::uint64_t kBit59 = 0x10ULL;
constexpr std::uint64_t kTableOffsetMask = 0xC0ULL;
constexpr std::uint64_t kTableTypeMask = 0x0CULL;
constexpr std::uint64_t kTableLengthMask = 0x03ULL;
constexpr std::uint64_t kAccMask = 0xF000ULL;
constexpr std::uint64_t kFetchProtectionMask = 0x0800ULL;
constexpr std::uint64_t kAccfValidityMask = 0x10000ULL;
constexpr std::uint64_t kPteInvalidMask = 0x400ULL;
constexpr std::uint64_t kPteZeroMask = 0x800ULL;
constexpr std::uint64_t kPteChangeOverrideMask = 0x100ULL;

constexpr std::uint64_t kLowAddressBlock0 = 0;
constexpr std::uint64_t kLowAddressBlock1 = 4096;
constexpr std::uint64_t kLowAddressSize = 512;

std::uint64_t effective_limit(const MemoryView& memory) noexcept {
    if (memory.host_physical_limit == 0) {
        return memory.size;
    }
    return std::min(memory.size, memory.host_physical_limit);
}

bool range_in_memory(const MemoryView& memory, std::uint64_t address,
                     std::uint64_t length) noexcept {
    const std::uint64_t limit = effective_limit(memory);
    if (memory.data == nullptr || length == 0) {
        return false;
    }
    if (address > limit || limit - address < length) {
        return false;
    }
    return true;
}

bool overlaps_low_address(std::uint64_t address, std::uint64_t length) noexcept {
    if (length == 0) {
        return false;
    }
    if (address > std::numeric_limits<std::uint64_t>::max() - length) {
        return false;
    }
    const std::uint64_t end = address + length;
    const auto overlaps = [address, end](std::uint64_t start, std::uint64_t size) {
        const std::uint64_t stop = start + size;
        return address < stop && start < end;
    };
    return overlaps(kLowAddressBlock0, kLowAddressSize) ||
           overlaps(kLowAddressBlock1, kLowAddressSize);
}

std::uint32_t virtual_index(std::uint64_t virtual_address, TableLevel level) noexcept {
    switch (level) {
        case TableLevel::RegionFirst:
            return static_cast<std::uint32_t>((virtual_address >> 53) & 0x7FFULL);
        case TableLevel::RegionSecond:
            return static_cast<std::uint32_t>((virtual_address >> 42) & 0x7FFULL);
        case TableLevel::RegionThird:
            return static_cast<std::uint32_t>((virtual_address >> 31) & 0x7FFULL);
        case TableLevel::Segment:
            return static_cast<std::uint32_t>((virtual_address >> 20) & 0x7FFULL);
        case TableLevel::Page:
            return static_cast<std::uint32_t>((virtual_address >> 12) & 0xFFULL);
    }
    return 0;
}

bool skipped_indices_are_zero(DesignationType start, std::uint64_t va) noexcept {
    switch (start) {
        case DesignationType::RegionFirst:
            return true;
        case DesignationType::RegionSecond:
            return (va >> 53) == 0;
        case DesignationType::RegionThird:
            return (va >> 42) == 0;
        case DesignationType::Segment:
            return (va >> 33) == 0;
    }
    return false;
}

bool table_position_is_valid(std::uint8_t table_offset, std::uint8_t table_length,
                             std::uint32_t index) noexcept {
    if (table_offset > table_length) {
        return false;
    }
    const std::uint64_t entry_offset =
        static_cast<std::uint64_t>(index) * kTranslationEntrySize;
    const std::uint64_t first =
        static_cast<std::uint64_t>(table_offset) * kPageSize;
    const std::uint64_t last =
        (static_cast<std::uint64_t>(table_length) + 1ULL) * kPageSize;
    return entry_offset >= first && entry_offset + kTranslationEntrySize <= last;
}

bool add_without_overflow(std::uint64_t lhs, std::uint64_t rhs,
                          std::uint64_t& result) noexcept {
    if (lhs > std::numeric_limits<std::uint64_t>::max() - rhs) {
        return false;
    }
    result = lhs + rhs;
    return true;
}

std::uint64_t largest_aligned_base(std::uint64_t alignment,
                                   std::uint64_t size) noexcept {
    return (alignment & ~(size - 1ULL));
}

TableLevel next_level(TableLevel level) noexcept {
    switch (level) {
        case TableLevel::RegionFirst:
            return TableLevel::RegionSecond;
        case TableLevel::RegionSecond:
            return TableLevel::RegionThird;
        case TableLevel::RegionThird:
            return TableLevel::Segment;
        case TableLevel::Segment:
            return TableLevel::Page;
        case TableLevel::Page:
            return TableLevel::Page;
    }
    return TableLevel::Page;
}

std::uint8_t table_type_for(TableLevel level) noexcept {
    switch (level) {
        case TableLevel::RegionFirst:
            return 3;
        case TableLevel::RegionSecond:
            return 2;
        case TableLevel::RegionThird:
            return 1;
        case TableLevel::Segment:
            return 0;
        case TableLevel::Page:
            return 0;
    }
    return 0;
}

bool is_region_level(TableLevel level) noexcept {
    return level == TableLevel::RegionFirst || level == TableLevel::RegionSecond ||
           level == TableLevel::RegionThird;
}

void set_common_region_fields(RegionTableEntry& entry, std::uint64_t raw,
                              bool large) noexcept {
    entry.common_bit = (raw & kBit59) != 0;
    if (large) {
        entry.accf_valid = (raw & kAccfValidityMask) != 0;
        entry.access_control = static_cast<std::uint8_t>((raw & kAccMask) >> 12);
        entry.fetch_protection = (raw & kFetchProtectionMask) != 0;
        entry.instruction_execution_protection = (raw & kBit55) != 0;
    }
}

void set_segment_frame_fields(SegmentTableEntry& entry, std::uint64_t raw) noexcept {
    entry.accf_valid = (raw & kAccfValidityMask) != 0;
    entry.access_control = static_cast<std::uint8_t>((raw & kAccMask) >> 12);
    entry.fetch_protection = (raw & kFetchProtectionMask) != 0;
    entry.instruction_execution_protection = (raw & kBit55) != 0;
}

bool storage_key_available(const TranslationContext& context,
                           std::uint64_t frame) noexcept {
    return context.storage_keys.keys != nullptr &&
           frame < context.storage_keys.count;
}

Fault apply_access_rules(const TranslationContext& context,
                         const StorageKey& key, bool dat_protected,
                         bool iep, bool low_address_protected, AccessType access,
                         Permissions& permissions) noexcept {
    const bool master = context.psw_key == 0;
    const bool key_matches = context.psw_key == key.access_key;
    const bool read_allowed = master || key_matches || !key.fetch_protection;
    const bool write_allowed = (master || key_matches) && !dat_protected &&
                               !low_address_protected;
    const bool fetch_allowed = read_allowed && !iep;

    permissions.read = read_allowed;
    permissions.write = write_allowed;
    permissions.fetch = fetch_allowed;

    switch (access) {
        case AccessType::Read:
            if (!read_allowed) {
                return Fault::StorageKeyViolation;
            }
            return Fault::None;
        case AccessType::Write:
            if (dat_protected) {
                return Fault::DatProtectionViolation;
            }
            if (!(master || key_matches)) {
                return Fault::StorageKeyViolation;
            }
            if (low_address_protected) {
                return Fault::LowAddressViolation;
            }
            return Fault::None;
        case AccessType::Fetch:
            if (iep) {
                return Fault::InstructionExecutionViolation;
            }
            if (!read_allowed) {
                return Fault::FetchProtectionViolation;
            }
            return Fault::None;
    }
    return Fault::InvalidArgument;
}

TranslationResult finish_mapping(TranslationResult result, std::uint64_t base,
                                 std::uint64_t size, std::uint64_t virtual_address,
                                 AccessType access, std::uint64_t length,
                                 const TranslationContext& context,
                                 bool large, bool dat_protected, bool iep) {
    result.mapping_base = base;
    result.mapping_size = size;
    result.large_frame = large;
    result.dat_protected = dat_protected;

    if (largest_aligned_base(base, size) != base) {
        result.fault = Fault::EdatFrameMisaligned;
        return result;
    }
    if (base > std::numeric_limits<std::uint64_t>::max() - size) {
        result.fault = Fault::AddressOverflow;
        return result;
    }

    const std::uint64_t offset = virtual_address & (size - 1ULL);
    if (length > size - offset) {
        result.fault = Fault::AccessCrossesFrame;
        return result;
    }
    std::uint64_t target = 0;
    if (!add_without_overflow(base, offset, target)) {
        result.fault = Fault::AddressOverflow;
        return result;
    }
    result.physical_address = target;
    result.physical_frame = target / kPageSize;

    if (!range_in_memory(context.memory, target, length)) {
        result.fault = Fault::PhysicalOutOfRange;
        return result;
    }
    if (!storage_key_available(context, result.physical_frame)) {
        result.fault = Fault::StorageKeyUnavailable;
        return result;
    }
    const std::uint8_t raw_key = context.storage_keys.keys[result.physical_frame];
    if ((raw_key & 0x01U) != 0) {
        result.fault = Fault::StorageKeyInvalid;
        return result;
    }
    result.storage_key = parse_storage_key(raw_key);
    result.psw_key = context.psw_key;
    result.key_match = context.psw_key == result.storage_key.access_key;
    result.fetch_protected = result.storage_key.fetch_protection;
    result.instruction_execution_protection = iep;
    result.low_address_protected = overlaps_low_address(target, length);
    result.fault = apply_access_rules(context, result.storage_key, dat_protected,
                                      iep, result.low_address_protected, access,
                                      result.permissions);
    return result;
}

TraceStep make_trace_step(TableLevel level, std::uint64_t table_base,
                          std::uint64_t entry_address, std::uint32_t index,
                          std::uint8_t table_offset, std::uint8_t table_length,
                          std::uint64_t raw, bool invalid, bool dat_protection,
                          bool large) noexcept {
    TraceStep step;
    step.level = level;
    step.table_base = table_base;
    step.entry_address = entry_address;
    step.entry_raw = raw;
    step.index = index;
    step.table_offset = table_offset;
    step.table_length = table_length;
    step.invalid = invalid;
    step.dat_protection = dat_protection;
    step.large_frame = large;
    return step;
}

bool has_mapping_for_audit(const TranslationResult& result) noexcept {
    switch (result.fault) {
        case Fault::None:
        case Fault::DatProtectionViolation:
        case Fault::StorageKeyViolation:
        case Fault::FetchProtectionViolation:
        case Fault::InstructionExecutionViolation:
        case Fault::LowAddressViolation:
            return true;
        default:
            return false;
    }
}

}  // namespace

const char* designation_type_name(DesignationType type) noexcept {
    switch (type) {
        case DesignationType::Segment:
            return "segment";
        case DesignationType::RegionThird:
            return "region-third";
        case DesignationType::RegionSecond:
            return "region-second";
        case DesignationType::RegionFirst:
            return "region-first";
    }
    return "unknown";
}

const char* table_level_name(TableLevel level) noexcept {
    switch (level) {
        case TableLevel::Segment:
            return "STE";
        case TableLevel::RegionThird:
            return "RTTE";
        case TableLevel::RegionSecond:
            return "RSTE";
        case TableLevel::RegionFirst:
            return "RFTE";
        case TableLevel::Page:
            return "PTE";
    }
    return "unknown";
}

const char* access_type_name(AccessType access) noexcept {
    switch (access) {
        case AccessType::Read:
            return "read";
        case AccessType::Write:
            return "write";
        case AccessType::Fetch:
            return "fetch";
    }
    return "unknown";
}

const char* fault_name(Fault fault) noexcept {
    switch (fault) {
        case Fault::None:
            return "none";
        case Fault::InvalidArgument:
            return "invalid-argument";
        case Fault::AsceReservedBitsSet:
            return "asce-reserved-bits-set";
        case Fault::AsceTableMisaligned:
            return "asce-table-misaligned";
        case Fault::AsceTableOutOfRange:
            return "asce-table-out-of-range";
        case Fault::HigherIndexNonZero:
            return "higher-index-nonzero";
        case Fault::TableBaseMisaligned:
            return "table-base-misaligned";
        case Fault::TableIndexOutOfRange:
            return "table-index-out-of-range";
        case Fault::EntryOutOfRange:
            return "entry-out-of-range";
        case Fault::RegionEntryInvalid:
            return "region-entry-invalid";
        case Fault::SegmentEntryInvalid:
            return "segment-entry-invalid";
        case Fault::PageEntryInvalid:
            return "page-entry-invalid";
        case Fault::TableTypeMismatch:
            return "table-type-mismatch";
        case Fault::FormatControlViolation:
            return "format-control-violation";
        case Fault::EdatFrameMisaligned:
            return "edat-frame-misaligned";
        case Fault::AddressOverflow:
            return "address-overflow";
        case Fault::AccessCrossesFrame:
            return "access-crosses-frame";
        case Fault::PhysicalOutOfRange:
            return "physical-out-of-range";
        case Fault::StorageKeyUnavailable:
            return "storage-key-unavailable";
        case Fault::StorageKeyInvalid:
            return "storage-key-invalid";
        case Fault::DatProtectionViolation:
            return "dat-protection-violation";
        case Fault::StorageKeyViolation:
            return "storage-key-violation";
        case Fault::FetchProtectionViolation:
            return "fetch-protection-violation";
        case Fault::InstructionExecutionViolation:
            return "instruction-execution-violation";
        case Fault::LowAddressViolation:
            return "low-address-violation";
    }
    return "unknown";
}

Asce parse_asce(std::uint64_t raw) noexcept {
    Asce asce;
    asce.raw = raw;
    asce.designation =
        static_cast<DesignationType>((raw & kTableTypeMask) >> 2);
    asce.real_space = (raw & kBit58) != 0;
    asce.private_space = (raw & kBit55) != 0;
    asce.subspace_group = (raw & kBit54) != 0;
    asce.storage_alteration_event = (raw & 0x80ULL) != 0;
    asce.space_switch_event = (raw & 0x40ULL) != 0;
    asce.table_origin = raw & kOriginMask;
    asce.table_origin_field = raw >> 12;
    asce.table_length = static_cast<std::uint8_t>(raw & kTableLengthMask);
    asce.reserved_bits_zero =
        (raw & (0xC00ULL | kBit59)) == 0;
    return asce;
}

RegionTableEntry parse_region_table_entry(std::uint64_t raw,
                                          TableLevel level) noexcept {
    RegionTableEntry entry;
    entry.raw = raw;
    entry.level = level;
    entry.table_origin = raw & kOriginMask;
    entry.table_origin_field = raw >> 12;
    entry.table_offset =
        static_cast<std::uint8_t>((raw & kTableOffsetMask) >> 6);
    entry.table_length = static_cast<std::uint8_t>(raw & kTableLengthMask);
    entry.table_type = static_cast<std::uint8_t>((raw & kTableTypeMask) >> 2);
    entry.invalid = (raw & kBit58) != 0;
    entry.dat_protection = (raw & kBit54) != 0;
    entry.format_control = (raw & kBit53) != 0;
    entry.large_frame = entry.format_control && level == TableLevel::RegionThird;
    if (entry.large_frame) {
        entry.frame_base = raw & kLargeFrame2Mask;
        entry.frame_size = kRegionFrameSize;
        entry.frame_aligned = (raw & kEdat2ReservedAlignment) == 0;
    }
    set_common_region_fields(entry, raw, entry.large_frame);
    return entry;
}

SegmentTableEntry parse_segment_table_entry(std::uint64_t raw) noexcept {
    SegmentTableEntry entry;
    entry.raw = raw;
    entry.format_control = (raw & kBit53) != 0;
    entry.invalid = (raw & kBit58) != 0;
    entry.dat_protection = (raw & kBit54) != 0;
    entry.common_segment = (raw & kBit59) != 0;
    entry.table_type = static_cast<std::uint8_t>((raw & kTableTypeMask) >> 2);
    entry.large_frame = entry.format_control;
    if (entry.large_frame) {
        entry.frame_base = raw & kLargeFrame1Mask;
        entry.frame_size = kSegmentFrameSize;
        entry.frame_aligned = (raw & kEdat1ReservedAlignment) == 0;
        set_segment_frame_fields(entry, raw);
    } else {
        entry.page_table_origin = raw & kOriginMask;
        entry.page_table_origin_field = raw >> 12;
    }
    return entry;
}

PageTableEntry parse_page_table_entry(std::uint64_t raw) noexcept {
    PageTableEntry entry;
    entry.raw = raw;
    entry.frame_base = raw & kOriginMask;
    entry.page_frame_real_address = raw >> 12;
    entry.zero_bit = (raw & kPteZeroMask) != 0;
    entry.invalid = (raw & kPteInvalidMask) != 0;
    entry.dat_protection = (raw & kBit54) != 0;
    entry.change_recording_override = (raw & kPteChangeOverrideMask) != 0;
    return entry;
}

StorageKey parse_storage_key(std::uint8_t raw) noexcept {
    StorageKey key;
    key.access_key = static_cast<std::uint8_t>((raw >> 4) & 0x0FU);
    key.fetch_protection = (raw & 0x08U) != 0;
    key.reference = (raw & 0x04U) != 0;
    key.change = (raw & 0x02U) != 0;
    return key;
}

bool operator==(const Permissions& lhs, const Permissions& rhs) noexcept {
    return lhs.read == rhs.read && lhs.write == rhs.write &&
           lhs.fetch == rhs.fetch;
}

bool operator!=(const Permissions& lhs, const Permissions& rhs) noexcept {
    return !(lhs == rhs);
}

bool read_be64(const MemoryView& memory, std::uint64_t physical_address,
               std::uint64_t& value) noexcept {
    value = 0;
    if (!range_in_memory(memory, physical_address, kTranslationEntrySize)) {
        return false;
    }
    for (std::uint64_t i = 0; i < kTranslationEntrySize; ++i) {
        value = (value << 8U) |
                static_cast<std::uint64_t>(memory.data[physical_address + i]);
    }
    return true;
}

TranslationResult translate(std::uint64_t raw_asce,
                            std::uint64_t virtual_address, AccessType access,
                            const TranslationContext& context,
                            std::uint64_t length) noexcept {
    TranslationResult result;
    result.virtual_address = virtual_address;
    result.psw_key = context.psw_key;

    if (length == 0 || context.psw_key > 15 ||
        static_cast<std::uint8_t>(access) > 2) {
        result.fault = Fault::InvalidArgument;
        return result;
    }
    if (context.memory.data == nullptr || context.memory.size == 0) {
        result.fault = Fault::InvalidArgument;
        return result;
    }

    const Asce asce = parse_asce(raw_asce);
    result.real_space = asce.real_space;

    if (!asce.reserved_bits_zero) {
        result.fault = Fault::AsceReservedBitsSet;
        return result;
    }

    if (asce.real_space) {
        result.dat_protected = false;
        return finish_mapping(std::move(result), virtual_address & kOriginMask,
                              kPageSize, virtual_address, access, length,
                              context, false, false, false);
    }

    if ((asce.table_origin & 0xFFFULL) != 0) {
        result.fault = Fault::AsceTableMisaligned;
        return result;
    }
    if (asce.table_origin > effective_limit(context.memory)) {
        result.fault = Fault::AsceTableOutOfRange;
        return result;
    }
    if (!skipped_indices_are_zero(asce.designation, virtual_address)) {
        result.fault = Fault::HigherIndexNonZero;
        return result;
    }

    TableLevel level = static_cast<TableLevel>(
        static_cast<std::uint8_t>(asce.designation));
    std::uint64_t table_base = asce.table_origin;
    std::uint8_t table_offset = 0;
    std::uint8_t table_length = asce.table_length;
    bool dat_protected = false;
    bool iep = false;

    while (true) {
        if ((table_base & 0xFFFULL) != 0) {
            result.fault = Fault::TableBaseMisaligned;
            return result;
        }
        if (table_base > effective_limit(context.memory)) {
            result.fault = Fault::EntryOutOfRange;
            return result;
        }

        const std::uint32_t index = virtual_index(virtual_address, level);
        if (!table_position_is_valid(table_offset, table_length, index)) {
            result.fault = Fault::TableIndexOutOfRange;
            return result;
        }

        std::uint64_t entry_address = 0;
        const std::uint64_t entry_delta =
            static_cast<std::uint64_t>(index) * kTranslationEntrySize;
        if (!add_without_overflow(table_base, entry_delta, entry_address)) {
            result.fault = Fault::AddressOverflow;
            return result;
        }

        std::uint64_t entry_raw = 0;
        if (!read_be64(context.memory, entry_address, entry_raw)) {
            result.fault = Fault::EntryOutOfRange;
            return result;
        }

        if (is_region_level(level)) {
            const RegionTableEntry entry =
                parse_region_table_entry(entry_raw, level);
            if (result.trace_count < kMaximumTraceSteps) {
                result.trace[result.trace_count++] =
                    make_trace_step(level, table_base, entry_address,
                                    index, table_offset, table_length,
                                    entry_raw, entry.invalid,
                                    entry.dat_protection, entry.large_frame);
            }
            dat_protected = dat_protected || entry.dat_protection;
            iep = iep || entry.instruction_execution_protection;
            if (entry.invalid) {
                result.fault = Fault::RegionEntryInvalid;
                return result;
            }
            if (entry.format_control && level != TableLevel::RegionThird) {
                result.fault = Fault::FormatControlViolation;
                return result;
            }
            if (entry.table_type != table_type_for(level)) {
                result.fault = Fault::TableTypeMismatch;
                return result;
            }
            if (entry.large_frame) {
                if (!entry.frame_aligned) {
                    result.fault = Fault::EdatFrameMisaligned;
                    return result;
                }
                return finish_mapping(
                    std::move(result), entry.frame_base, kRegionFrameSize,
                    virtual_address, access, length, context, true,
                    dat_protected, iep);
            }
            table_base = entry.table_origin;
            table_offset = entry.table_offset;
            table_length = entry.table_length;
            level = next_level(level);
            continue;
        }

        if (level == TableLevel::Segment) {
            const SegmentTableEntry entry =
                parse_segment_table_entry(entry_raw);
            if (result.trace_count < kMaximumTraceSteps) {
                result.trace[result.trace_count++] =
                    make_trace_step(level, table_base, entry_address, index,
                                    0, 0, entry_raw, entry.invalid,
                                    entry.dat_protection, entry.large_frame);
            }
            dat_protected = dat_protected || entry.dat_protection;
            iep = iep || entry.instruction_execution_protection;
            if (entry.invalid) {
                result.fault = Fault::SegmentEntryInvalid;
                return result;
            }
            if (entry.table_type != 0) {
                result.fault = Fault::TableTypeMismatch;
                return result;
            }
            if (entry.large_frame) {
                if (!entry.frame_aligned) {
                    result.fault = Fault::EdatFrameMisaligned;
                    return result;
                }
                return finish_mapping(
                    std::move(result), entry.frame_base, kSegmentFrameSize,
                    virtual_address, access, length, context, true,
                    dat_protected, iep);
            }
            table_base = entry.page_table_origin;
            table_offset = 0;
            table_length = 0;
            level = TableLevel::Page;
            continue;
        }

        const PageTableEntry entry = parse_page_table_entry(entry_raw);
        if (result.trace_count < kMaximumTraceSteps) {
            result.trace[result.trace_count++] =
                make_trace_step(level, table_base, entry_address, index, 0, 0,
                                entry_raw, entry.invalid, entry.dat_protection,
                                false);
        }
        dat_protected = dat_protected || entry.dat_protection;
        if (entry.invalid) {
            result.fault = Fault::PageEntryInvalid;
            return result;
        }
        return finish_mapping(std::move(result), entry.frame_base, kPageSize,
                              virtual_address, access, length, context, false,
                              dat_protected, iep);
    }
}

std::vector<AliasConflict> detect_conflicting_aliases(
    const std::vector<AddressSpace>& address_spaces,
    const std::vector<AccessProbe>& probes,
    const TranslationContext& context) {
    struct Observation {
        std::uint64_t address_space_id = 0;
        std::uint64_t asce = 0;
        std::uint64_t virtual_address = 0;
        TranslationResult translation;
    };

    std::vector<Observation> observations;
    observations.reserve(probes.size());

    for (const AccessProbe& probe : probes) {
        const auto found = std::find_if(
            address_spaces.begin(), address_spaces.end(),
            [&probe](const AddressSpace& space) {
                return space.id == probe.address_space_id;
            });
        if (found == address_spaces.end()) {
            continue;
        }
        TranslationResult translated =
            translate(found->asce, probe.virtual_address, probe.access, context,
                      probe.length);
        if (!has_mapping_for_audit(translated)) {
            continue;
        }
        Observation observation;
        observation.address_space_id = found->id;
        observation.asce = found->asce;
        observation.virtual_address = probe.virtual_address;
        observation.translation = translated;
        observations.push_back(observation);
    }

    std::vector<AliasConflict> conflicts;
    for (std::size_t i = 0; i < observations.size(); ++i) {
        for (std::size_t j = i + 1; j < observations.size(); ++j) {
            const Observation& a = observations[i];
            const Observation& b = observations[j];
            if (a.translation.physical_frame != b.translation.physical_frame) {
                continue;
            }
            if (a.address_space_id == b.address_space_id || a.asce == b.asce) {
                continue;
            }
            if (a.translation.permissions == b.translation.permissions) {
                continue;
            }
            AliasConflict conflict;
            conflict.physical_frame = a.translation.physical_frame;
            conflict.asce_a = a.asce;
            conflict.asce_b = b.asce;
            conflict.address_space_a = a.address_space_id;
            conflict.address_space_b = b.address_space_id;
            conflict.virtual_address_a = a.virtual_address;
            conflict.virtual_address_b = b.virtual_address;
            conflict.permissions_a = a.translation.permissions;
            conflict.permissions_b = b.translation.permissions;
            conflicts.push_back(conflict);
        }
    }
    return conflicts;
}

}  // namespace dat
}  // namespace zarch
