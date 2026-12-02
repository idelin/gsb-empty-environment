#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace radix_audit {

enum class Severity : uint8_t {
    Info,
    Warning,
    Error,
};

enum class FindingCode : uint32_t {
    None = 0,
    TruncatedEntry,
    PatbReadFailed,
    PrtbReadFailed,
    PatbFieldInvalid,
    PatbFormatUnsupported,
    RtsEncodingInvalid,
    RpdsInvalid,
    PrtsEncodingInvalid,
    PrtbTableOutOfRange,
    PrtbPointerOutOfWhitelist,
    PrtbSecondDwordReserved,
    PidOutsidePrtb,
    RootPointerMisaligned,
    RootPointerOutOfWhitelist,
    RootTableUnreadable,
    DirectoryNlsTooSmall,
    DirectoryNlsExceedsAddressBits,
    DirectoryPointerMisaligned,
    DirectoryPointerOutOfWhitelist,
    DirectoryTableUnreadable,
    DepthLimitExceeded,
    TableTooLarge,
    EntryReadFailed,
    AddressWrap,
    LeafPageSizeInvalid,
    LeafRpnMisaligned,
    LeafPhysicalOverflow,
    LeafPhysicalOutOfWhitelist,
    WriteExecuteConflict,
    ReservedSwBitsSet,
    PointerCycle,
    TlbieIntervalInvalid,
    TlbieMissingContext,
    TlbieCoverageGap,
    TlbieLocalInvalidation,
};

enum class PatbFormat : uint8_t {
    PowerIsa30Packed,
    Compact44,
};

struct Finding {
    Severity severity = Severity::Error;
    FindingCode code = FindingCode::None;
    std::string message;
    uint64_t lpid = 0;
    uint32_t pid = 0;
    uint32_t depth = 0;
    uint64_t table_base = 0;
    uint64_t entry_address = 0;
    uint64_t raw_entry = 0;
    uint64_t virtual_address = 0;
    uint64_t expected = 0;
    uint64_t actual = 0;
};

using Report = std::vector<Finding>;

struct PhysicalRange {
    uint64_t base = 0;
    uint64_t size = 0;
    std::string label;

    bool containsAddress(uint64_t address) const {
        return size != 0 && address >= base && (address - base) < size;
    }

    bool containsRange(uint64_t address, uint64_t length) const {
        if (length == 0) {
            return true;
        }
        if (address < base) {
            return false;
        }
        const uint64_t offset = address - base;
        if (offset >= size) {
            return false;
        }
        return length <= size - offset;
    }
};

class PhysicalWhitelist {
public:
    PhysicalWhitelist() = default;
    explicit PhysicalWhitelist(std::vector<PhysicalRange> ranges)
        : ranges_(std::move(ranges)) {}

    const std::vector<PhysicalRange>& ranges() const noexcept {
        return ranges_;
    }

    bool allows(uint64_t physical_address, uint64_t length = 8) const {
        for (const PhysicalRange& range : ranges_) {
            if (range.containsRange(physical_address, length)) {
                return true;
            }
        }
        return false;
    }

    void add(PhysicalRange range) {
        ranges_.push_back(std::move(range));
    }

private:
    std::vector<PhysicalRange> ranges_;
};

struct AuditConfig {
    bool enforce_wx = true;
    bool reject_reserved_sw = true;
    bool enforce_whitelist = true;
    bool require_hr = false;
    bool reject_prtb_second_dword = false;
    bool enforce_generic_geometry = true;
    PatbFormat table_format = PatbFormat::PowerIsa30Packed;
    uint32_t max_tree_depth = 4;
    uint64_t max_table_entries = 1U << 20;
    uint64_t max_visited_entries = 1'000'000;
    uint32_t max_prtb_entries_scan = 4096;
};

bool hasErrors(const Report& report);
const char* findingCodeName(FindingCode code);
const char* severityName(Severity severity);

}  // namespace radix_audit
