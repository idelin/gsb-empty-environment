#include "sev_snp_audit/sev_snp_audit.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <tuple>

namespace sev_snp_audit {
namespace {

constexpr std::uint16_t kWord0AssignedMask = 0x0001U;
constexpr std::uint16_t kWord0PageSizeMask = 0x0002U;
constexpr std::uint16_t kWord0ImmutableMask = 0x0004U;
constexpr std::uint16_t kWord0ValidatedMask = 0x0008U;
constexpr std::uint16_t kWord0VmsaMask = 0x0010U;
constexpr std::uint16_t kWord0ReservedMask =
    static_cast<std::uint16_t>(~(kWord0AssignedMask | kWord0PageSizeMask |
                                 kWord0ImmutableMask | kWord0ValidatedMask |
                                 kWord0VmsaMask));
constexpr std::uint32_t kAsidMask = 0x000FFFFFU;
constexpr std::uint32_t kAsidHighMask = 0x0FU;
constexpr std::uint8_t kAsidHighReservedMask = 0xF0U;
constexpr std::uint64_t kGpaMask = 0x0007FFFFFFFFFFFFULL;
constexpr std::uint64_t kGpaFrameMask = 0x0000007FFFFFFFFFULL;
constexpr std::uint64_t kMaxGpa =
    (kGpaMask << 12U) | (kPageSize4K - 1ULL);

struct MutablePageState {
    bool assigned = false;
    bool immutable = false;
    bool validated = false;
    bool vmsa = false;
    std::uint32_t asid = 0U;
    std::uint64_t gpa = 0U;
    PageSize page_size = PageSize::FourK;
    std::array<std::uint8_t, kVmplCount> permissions{};
};

std::uint16_t load_le16(const std::uint8_t* raw) {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(raw[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(raw[1]) << 8));
}

std::uint64_t load_le64(const std::uint8_t* raw) {
    std::uint64_t value = 0U;
    for (std::size_t byte_index = 0U; byte_index < sizeof(std::uint64_t);
         ++byte_index) {
        value |= static_cast<std::uint64_t>(raw[byte_index])
                 << static_cast<unsigned int>(byte_index * 8U);
    }
    return value;
}

bool add_aligned(std::uint64_t left, std::uint64_t right,
                 std::uint64_t& result) {
    if (left > std::numeric_limits<std::uint64_t>::max() - right) {
        return false;
    }
    result = left + right;
    return true;
}

std::size_t containing_index(std::size_t index, std::uint32_t group_size) {
    return index - (index % group_size);
}

std::uint64_t containing_spa(std::uint64_t spa, std::uint64_t size) {
    return spa - (spa % size);
}

const RmpRecord* find_containing_4k(const RmpTable& table,
                                    std::uint64_t spa,
                                    std::size_t& record_index) {
    if (!is_aligned(spa, kPageSize4K) || spa < table.base_spa) {
        return nullptr;
    }
    const std::uint64_t offset = spa - table.base_spa;
    record_index = static_cast<std::size_t>(offset / kPageSize4K);
    if (record_index >= table.records.size()) {
        return nullptr;
    }
    return &table.records[record_index];
}

const RmpRecord* find_containing_rmp(const RmpTable& table,
                                     std::uint64_t spa,
                                     PageSize page_size,
                                     std::size_t& record_index) {
    const std::uint64_t size = page_bytes(page_size);
    if (!is_aligned(spa, size)) {
        return nullptr;
    }

    if (page_size == PageSize::FourK) {
        const RmpRecord* record =
            find_containing_4k(table, spa, record_index);
        return record;
    }

    const std::uint64_t base_spa = containing_spa(spa, kPageSize2M);
    return find_containing_4k(table, base_spa, record_index);
}

void audit_single_rmp_entry(const RmpRecord& record, AuditReport& report) {
    const RmpEntry& entry = record.entry;
    if (!is_aligned(record.spa, kPageSize4K)) {
        report.add(AuditCode::InvalidArgument, "RMP SPA is not 4 KiB aligned",
                   record.spa, entry.gpa, entry.asid);
    }

    if (!entry.assigned) {
        if (entry.asid != 0U || entry.gpa != 0U || entry.immutable ||
            entry.validated || entry.vmsa ||
            entry.page_size != PageSize::FourK) {
            report.add(AuditCode::UnassignedPageHasState,
                       "unassigned RMP entry retains guest state",
                       record.spa, entry.gpa, entry.asid);
        }
        for (std::uint32_t vmpl = 0U; vmpl < kVmplCount; ++vmpl) {
            if (entry.vmpl[vmpl].raw != 0U) {
                report.add(AuditCode::UnassignedPageHasState,
                           "unassigned RMP entry retains VMPL permissions",
                           record.spa, entry.gpa, entry.asid, vmpl);
            }
        }
        return;
    }

    if (entry.asid == 0U) {
        report.add(AuditCode::InvalidAssignedState,
                   "assigned RMP entry has ASID zero", record.spa, entry.gpa,
                   entry.asid);
    }
    if (!is_aligned(entry.gpa, kPageSize4K) || entry.gpa > kMaxGpa) {
        report.add(AuditCode::InvalidAssignedState,
                   "assigned RMP entry has invalid GPA", record.spa,
                   entry.gpa, entry.asid);
    }
    if (entry.vmsa && !entry.validated) {
        report.add(AuditCode::VmsaNotValidated,
                   "VMSA page must be validated before use", record.spa,
                   entry.gpa, entry.asid);
    }
    if (entry.vmsa && entry.immutable) {
        report.add(AuditCode::ImmutableVmsa,
                   "VMSA and immutable firmware metadata states are exclusive",
                   record.spa, entry.gpa, entry.asid);
    }
}

void audit_large_rmp_groups(const RmpTable& table, AuditReport& report) {
    for (std::size_t index = 0U; index < table.records.size();) {
        const RmpRecord& record = table.records[index];
        if (!record.entry.assigned ||
            record.entry.page_size != PageSize::TwoM) {
            ++index;
            continue;
        }

        const std::size_t base_index =
            containing_index(index, kEntriesPer2MPage);
        const std::size_t end_index =
            base_index + static_cast<std::size_t>(kEntriesPer2MPage);
        if (base_index != index || !is_aligned(record.spa, kPageSize2M)) {
            report.add(AuditCode::LargePageNotAligned,
                       "2 MiB RMP marker is not 2 MiB aligned", record.spa,
                       record.entry.gpa, record.entry.asid);
            ++index;
            continue;
        }
        if (!is_aligned(record.entry.gpa, kPageSize2M)) {
            report.add(AuditCode::LargePageNotAligned,
                       "2 MiB RMP marker GPA is not 2 MiB aligned",
                       record.spa, record.entry.gpa, record.entry.asid, 0U,
                       index);
        }
        if (end_index > table.records.size()) {
            report.add(AuditCode::LargePageGroupTruncated,
                       "RMP table does not contain all 512 entries of a 2 MiB group",
                       record.spa, record.entry.gpa, record.entry.asid, 0U,
                       index);
            ++index;
            continue;
        }

        for (std::size_t child_index = base_index + 1U;
             child_index < end_index; ++child_index) {
            const RmpRecord& child = table.records[child_index];
            if (child.entry.assigned) {
                if (child.entry.asid != record.entry.asid) {
                    report.add(AuditCode::LargePageChildOccupied,
                               "2 MiB child entry was preempted by another ASID",
                               child.spa, child.entry.gpa, child.entry.asid,
                               0U, child_index);
                } else {
                    report.add(AuditCode::LargePageChildSplit,
                               "2 MiB group contains an assigned split child",
                               child.spa, child.entry.gpa, child.entry.asid,
                               0U, child_index);
                }
            } else if (child.entry.validated || child.entry.immutable ||
                       child.entry.vmsa || child.entry.asid != 0U ||
                       child.entry.gpa != 0U ||
                       child.entry.page_size != PageSize::FourK) {
                report.add(AuditCode::LargePageChildStaleValidated,
                           "2 MiB split child retains stale validated or guest state",
                           child.spa, child.entry.gpa, child.entry.asid, 0U,
                           child_index);
            }
        }
        index = end_index;
    }
}

void audit_one_confidential_mapping(const RmpTable& table,
                                    const NptMapping& mapping,
                                    AuditReport& report) {
    const std::uint64_t size = page_bytes(mapping.page_size);
    if (!is_aligned(mapping.gpa, size) || !is_aligned(mapping.spa, size)) {
        report.add(AuditCode::NptRangeNotAligned,
                   "NPT mapping address is not aligned to its page size",
                   mapping.spa, mapping.gpa, mapping.asid);
        return;
    }

    std::size_t first_index = 0U;
    const RmpRecord* first = find_containing_rmp(
        table, mapping.spa, mapping.page_size, first_index);
    if (first == nullptr) {
        report.add(AuditCode::NptUnassignedRmpPage,
                   "confidential NPT mapping has no corresponding RMP entry",
                   mapping.spa, mapping.gpa, mapping.asid);
        return;
    }

    if (mapping.page_size == PageSize::TwoM &&
        first->entry.page_size != PageSize::TwoM) {
        report.add(AuditCode::NptUnsplitLargePage,
                   "2 MiB NPT mapping does not target a 2 MiB RMP main entry",
                   mapping.spa, mapping.gpa, mapping.asid, 0U, first_index);
        return;
    }
    if (mapping.page_size == PageSize::TwoM &&
        (first_index + static_cast<std::size_t>(kEntriesPer2MPage) >
             table.records.size() ||
         first->entry.gpa != mapping.gpa)) {
        report.add(AuditCode::NptGpaMismatch,
                   "2 MiB NPT mapping does not cover a complete RMP group",
                   mapping.spa, mapping.gpa, mapping.asid, 0U, first_index);
        return;
    }
    if (mapping.page_size == PageSize::FourK &&
        first->entry.page_size == PageSize::TwoM) {
        report.add(AuditCode::NptUnsplitLargePage,
                   "4 KiB NPT mapping targets an unsplit 2 MiB RMP group",
                   mapping.spa, mapping.gpa, mapping.asid, 0U, first_index);
        return;
    }

    const std::uint32_t entry_count = 1U;
    for (std::uint32_t offset = 0U; offset < entry_count; ++offset) {
        const std::size_t record_index = first_index + offset;
        if (record_index >= table.records.size()) {
            report.add(AuditCode::NptUnassignedRmpPage,
                       "confidential NPT mapping extends beyond RMP table",
                       mapping.spa, mapping.gpa, mapping.asid, 0U,
                       record_index);
            return;
        }

        const RmpRecord& record = table.records[record_index];
        const RmpEntry& entry = record.entry;
        if (!entry.assigned) {
            report.add(AuditCode::NptUnassignedRmpPage,
                       "confidential NPT mapping targets an unassigned RMP page",
                       record.spa, mapping.gpa, mapping.asid, 0U,
                       record_index);
            continue;
        }
        if (entry.asid != mapping.asid) {
            report.add(AuditCode::NptAsidMismatch,
                       "NPT and RMP ASID values differ", record.spa,
                       mapping.gpa, mapping.asid, 0U, record_index);
        }

        const std::uint64_t expected_gpa =
            mapping.gpa + static_cast<std::uint64_t>(offset) * kPageSize4K;
        if (entry.gpa != expected_gpa) {
            report.add(AuditCode::NptGpaMismatch,
                       "NPT GPA was remapped without updating the RMP GPA",
                       record.spa, expected_gpa, mapping.asid, 0U,
                       record_index);
        }
        if (!entry.validated) {
            report.add(AuditCode::NptUnvalidatedPage,
                       "confidential NPT mapping injects an unvalidated page",
                       record.spa, expected_gpa, mapping.asid, 0U,
                       record_index);
        }
        if (entry.immutable && mapping.writable) {
            report.add(AuditCode::NptImmutableWritable,
                       "immutable firmware/metadata page is writable in NPT",
                       record.spa, expected_gpa, mapping.asid, 0U,
                       record_index);
        }
        if (entry.immutable && mapping.vmsa_mapping) {
            report.add(AuditCode::NptImmutableVmsa,
                       "immutable firmware/metadata page cannot be a VMSA page",
                       record.spa, expected_gpa, mapping.asid, 0U,
                       record_index);
        }
        if (entry.vmsa != mapping.vmsa_mapping) {
            report.add(AuditCode::NptVmsaMismatch,
                       "NPT VMSA designation does not match RMP VMSA state",
                       record.spa, expected_gpa, mapping.asid, 0U,
                       record_index);
        }
        if (entry.vmsa && mapping.writable) {
            report.add(AuditCode::VmsaWritable,
                       "VMSA page is writable through NPT", record.spa,
                       expected_gpa, mapping.asid, 0U, record_index);
        }
    }
}

void audit_shared_mapping(const RmpTable& table, const NptMapping& mapping,
                          AuditReport& report) {
    const std::uint64_t size = page_bytes(mapping.page_size);
    if (!is_aligned(mapping.gpa, size) || !is_aligned(mapping.spa, size)) {
        report.add(AuditCode::NptRangeNotAligned,
                   "shared NPT mapping address is not aligned", mapping.spa,
                   mapping.gpa, mapping.asid);
        return;
    }

    const std::uint32_t entry_count =
        mapping.page_size == PageSize::TwoM ? kEntriesPer2MPage : 1U;
    for (std::uint32_t offset = 0U; offset < entry_count; ++offset) {
        const std::uint64_t spa =
            mapping.spa + static_cast<std::uint64_t>(offset) * kPageSize4K;
        const RmpRecord* record = table.find(spa);
        if (record != nullptr && record->entry.assigned) {
            report.add(AuditCode::SharedAliasOfPrivatePage,
                       "shared NPT mapping aliases a confidential RMP page",
                       spa, mapping.gpa, mapping.asid, 0U, offset);
        }
    }
}

}  // namespace

void AuditReport::add(AuditCode code, std::string message, std::uint64_t spa,
                      std::uint64_t gpa, std::uint32_t asid,
                      std::uint32_t vmpl, std::size_t index) {
    issues_.push_back(AuditIssue{code, std::move(message), spa, gpa, asid,
                                 vmpl, index});
}

bool AuditReport::ok() const noexcept {
    return issues_.empty();
}

const std::vector<AuditIssue>& AuditReport::issues() const noexcept {
    return issues_;
}

bool VmplPermissions::read() const noexcept {
    return (raw & kPermissionRead) != 0U;
}

bool VmplPermissions::write() const noexcept {
    return (raw & kPermissionWrite) != 0U;
}

bool VmplPermissions::user_execute() const noexcept {
    return (raw & kPermissionUserExecute) != 0U;
}

bool VmplPermissions::supervisor_execute() const noexcept {
    return (raw & kPermissionSupervisorExecute) != 0U;
}

bool VmplPermissions::shadow_stack() const noexcept {
    return (raw & kPermissionShadowStack) != 0U;
}

void AuditReport::append(const AuditReport& other) {
    issues_.insert(issues_.end(), other.issues_.begin(), other.issues_.end());
}

const RmpRecord* RmpTable::find(std::uint64_t spa) const {
    if (!is_aligned(spa, kPageSize4K) || spa < base_spa) {
        return nullptr;
    }
    const std::uint64_t offset = spa - base_spa;
    const std::uint64_t index_value = offset / kPageSize4K;
    if (index_value >
        static_cast<std::uint64_t>(
            std::numeric_limits<std::size_t>::max())) {
        return nullptr;
    }
    const std::size_t index = static_cast<std::size_t>(index_value);
    if (index >= records.size() || records[index].spa != spa) {
        return nullptr;
    }
    return &records[index];
}

std::uint64_t page_bytes(PageSize page_size) noexcept {
    return page_size == PageSize::TwoM ? kPageSize2M : kPageSize4K;
}

bool is_aligned(std::uint64_t value, std::uint64_t alignment) noexcept {
    return alignment != 0U && (value % alignment) == 0U;
}

AuditReport parse_rmp_entry(const std::uint8_t* raw, std::size_t raw_size,
                            RmpEntry& entry) {
    AuditReport report;
    if (raw == nullptr || raw_size != kRmpEntrySize) {
        report.add(AuditCode::InvalidArgument,
                   "RMP entry parser requires exactly 16 input bytes");
        return report;
    }

    const std::uint16_t flags = load_le16(raw);
    const std::uint32_t low_asid =
        static_cast<std::uint32_t>(load_le16(raw + 2U));
    const std::uint32_t high_asid =
        static_cast<std::uint32_t>(raw[6U] & kAsidHighMask) << 16U;
    const std::uint32_t asid =
        (low_asid | high_asid) & kAsidMask;
    const std::uint64_t gpa_frame = load_le64(raw + 8U) & kGpaFrameMask;

    entry.assigned = (flags & kWord0AssignedMask) != 0U;
    entry.page_size = (flags & kWord0PageSizeMask) != 0U ? PageSize::TwoM
                                                         : PageSize::FourK;
    entry.immutable = (flags & kWord0ImmutableMask) != 0U;
    entry.validated = (flags & kWord0ValidatedMask) != 0U;
    entry.vmsa = (flags & kWord0VmsaMask) != 0U;
    entry.asid = asid;
    entry.gpa = gpa_frame * kPageSize4K;

    entry.vmpl[0U].raw = raw[4U];
    entry.vmpl[1U].raw = raw[5U];
    entry.vmpl[2U].raw = raw[14U];
    entry.vmpl[3U].raw = raw[15U];

    if ((flags & kWord0ReservedMask) != 0U) {
        report.add(AuditCode::ReservedBitSet,
                   "reserved bit in RMP flags word is set");
    }
    constexpr std::uint64_t kFiveByteMask = 0x000000FFFFFFFFFFULL;
    if ((load_le64(raw + 8U) & kFiveByteMask & ~kGpaFrameMask) != 0U) {
        report.add(AuditCode::ReservedBitSet,
                   "reserved GPA field bit is set");
    }
    if ((raw[6U] & kAsidHighReservedMask) != 0U ||
        raw[7U] != 0U) {
        report.add(AuditCode::ReservedBitSet,
                   "reserved ASID extension byte is set");
    }
    for (std::size_t vmpl = 0U; vmpl < kVmplCount; ++vmpl) {
        if ((entry.vmpl[vmpl].raw & ~kPermissionValidMask) != 0U) {
            report.add(AuditCode::ReservedBitSet,
                       "reserved VMPL permission bit is set", 0U, 0U, 0U,
                       static_cast<std::uint32_t>(vmpl));
        }
    }
    return report;
}

AuditReport parse_rmp_table(const std::uint8_t* raw, std::size_t raw_size,
                            std::uint64_t base_spa, RmpTable& table) {
    AuditReport report;
    if (raw == nullptr || (raw_size % kRmpEntrySize) != 0U ||
        !is_aligned(base_spa, kPageSize4K)) {
        report.add(AuditCode::InvalidArgument,
                   "RMP table input must be 16-byte records at a 4 KiB SPA base");
        return report;
    }

    table.base_spa = base_spa;
    table.records.clear();
    const std::size_t record_count = raw_size / kRmpEntrySize;
    table.records.reserve(record_count);

    for (std::size_t index = 0U; index < record_count; ++index) {
        RmpRecord record;
        std::uint64_t spa = 0U;
        if (!add_aligned(base_spa,
                         static_cast<std::uint64_t>(index) * kPageSize4K,
                         spa)) {
            report.add(AuditCode::InvalidArgument,
                       "RMP SPA range overflows", 0U, 0U, 0U, 0U, index);
            break;
        }
        record.spa = spa;
        AuditReport entry_report =
            parse_rmp_entry(raw + (index * kRmpEntrySize), kRmpEntrySize,
                            record.entry);
        if (!entry_report.ok()) {
            for (const AuditIssue& issue : entry_report.issues()) {
                AuditIssue copy = issue;
                copy.spa = spa;
                copy.index = index;
                report.add(copy.code, copy.message, copy.spa, copy.gpa,
                           copy.asid, copy.vmpl, copy.index);
            }
            table.records.clear();
            return report;
        }
        table.records.push_back(record);
    }
    return report;
}

AuditReport audit_rmp_table(const RmpTable& table) {
    AuditReport report;
    if (!is_aligned(table.base_spa, kPageSize4K)) {
        report.add(AuditCode::InvalidArgument,
                   "RMP table base SPA is not 4 KiB aligned");
        return report;
    }
    for (std::size_t index = 0U; index < table.records.size(); ++index) {
        const RmpRecord& record = table.records[index];
        const std::uint64_t expected_spa =
            table.base_spa + static_cast<std::uint64_t>(index) * kPageSize4K;
        if (record.spa != expected_spa) {
            report.add(AuditCode::MalformedRmpRecord,
                       "RMP record SPA does not match its table index",
                       record.spa, record.entry.gpa, record.entry.asid, 0U,
                       index);
        }
        audit_single_rmp_entry(record, report);
    }
    audit_large_rmp_groups(table, report);
    return report;
}

AuditReport audit_npt_mappings(const RmpTable& table,
                               const std::vector<NptMapping>& mappings) {
    AuditReport report;
    using GuestKey =
        std::tuple<std::uint32_t, std::uint64_t, std::uint64_t,
                   std::uint64_t, std::size_t>;
    using PhysicalKey =
        std::tuple<std::uint64_t, std::uint64_t, std::uint32_t,
                   std::uint64_t, std::size_t>;
    std::vector<GuestKey> guest_keys;
    std::vector<PhysicalKey> physical_keys;
    guest_keys.reserve(mappings.size());
    physical_keys.reserve(mappings.size());

    for (std::size_t index = 0U; index < mappings.size(); ++index) {
        const NptMapping& mapping = mappings[index];
        const std::uint64_t size = page_bytes(mapping.page_size);
        std::uint64_t gpa_end = 0U;
        std::uint64_t spa_end = 0U;
        if (!add_aligned(mapping.gpa, size, gpa_end) ||
            !add_aligned(mapping.spa, size, spa_end)) {
            report.add(AuditCode::NptRangeNotAligned,
                       "NPT mapping range overflows", mapping.spa,
                       mapping.gpa, mapping.asid, 0U, index);
            continue;
        }

        if (mapping.confidential) {
            audit_one_confidential_mapping(table, mapping, report);
        } else {
            audit_shared_mapping(table, mapping, report);
        }

        guest_keys.emplace_back(mapping.asid, mapping.gpa, gpa_end,
                                mapping.spa, index);
        physical_keys.emplace_back(mapping.spa, spa_end, mapping.asid,
                                   mapping.gpa, index);
    }

    std::sort(guest_keys.begin(), guest_keys.end());
    for (std::size_t index = 1U; index < guest_keys.size(); ++index) {
        const GuestKey& previous = guest_keys[index - 1U];
        const GuestKey& current = guest_keys[index];
        if (std::get<0U>(previous) != std::get<0U>(current) ||
            std::get<1U>(current) >= std::get<2U>(previous)) {
            continue;
        }

        const NptMapping& current_mapping =
            mappings[std::get<4U>(current)];
        if (std::get<1U>(previous) == std::get<1U>(current) &&
            std::get<2U>(previous) == std::get<2U>(current) &&
            std::get<3U>(previous) == std::get<3U>(current)) {
            continue;
        }
        report.add(AuditCode::DuplicateGuestMapping,
                   "same ASID/GPA range maps to more than one SPA or overlaps",
                   current_mapping.spa, current_mapping.gpa,
                   current_mapping.asid, 0U, std::get<4U>(current));
    }

    std::sort(physical_keys.begin(), physical_keys.end());
    for (std::size_t index = 1U; index < physical_keys.size(); ++index) {
        const PhysicalKey& previous = physical_keys[index - 1U];
        const PhysicalKey& current = physical_keys[index];
        if (std::get<0U>(current) >= std::get<1U>(previous)) {
            continue;
        }

        const NptMapping& current_mapping =
            mappings[std::get<4U>(current)];
        if (std::get<0U>(previous) == std::get<0U>(current) &&
            std::get<1U>(previous) == std::get<1U>(current) &&
            std::get<2U>(previous) == std::get<2U>(current) &&
            std::get<3U>(previous) == std::get<3U>(current)) {
            continue;
        }
        const AuditCode code =
            std::get<2U>(previous) != std::get<2U>(current)
                ? AuditCode::DuplicatePhysicalMapping
                : AuditCode::PhysicalMappingOverlap;
        report.add(code,
                   "confidential SPA is aliased by another ASID or GPA range",
                   current_mapping.spa, current_mapping.gpa,
                   current_mapping.asid, 0U, std::get<4U>(current));
    }

    return report;
}

AuditReport audit_vmpl_permissions(const RmpTable& table) {
    AuditReport report;
    for (std::size_t index = 0U; index < table.records.size(); ++index) {
        const RmpRecord& record = table.records[index];
        const RmpEntry& entry = record.entry;
        if (!entry.assigned) {
            continue;
        }

        const bool code_page =
            entry.vmpl[0U].user_execute() ||
            entry.vmpl[0U].supervisor_execute();
        for (std::uint32_t vmpl = 0U; vmpl < kVmplCount; ++vmpl) {
            const VmplPermissions& permissions = entry.vmpl[vmpl];
            if (entry.vmsa && permissions.write()) {
                report.add(AuditCode::VmsaWritable,
                           "VMSA page grants write permission to a VMPL",
                           record.spa, entry.gpa, entry.asid, vmpl, index);
            }
            if (vmpl > 0U && code_page && permissions.write()) {
                report.add(
                    AuditCode::LowVmplCanWriteHighPrivilegeCode,
                    "low-privilege VMPL can write VMPL0 code page",
                    record.spa, entry.gpa, entry.asid, vmpl, index);
            }
        }
    }
    return report;
}

namespace {

bool event_range_valid(const TransitionEvent& event) {
    const std::uint64_t size = page_bytes(event.page_size);
    return is_aligned(event.spa, size) && is_aligned(event.gpa, kPageSize4K) &&
           event.gpa <= kMaxGpa;
}

bool states_match(const MutablePageState& state, const RmpEntry& entry) {
    if (state.assigned != entry.assigned ||
        state.immutable != entry.immutable ||
        state.validated != entry.validated || state.vmsa != entry.vmsa ||
        state.asid != entry.asid || state.gpa != entry.gpa ||
        state.page_size != entry.page_size) {
        return false;
    }
    for (std::uint32_t vmpl = 0U; vmpl < kVmplCount; ++vmpl) {
        if (state.permissions[vmpl] != entry.vmpl[vmpl].raw) {
            return false;
        }
    }
    return true;
}

}  // namespace

AuditReport audit_transition_log(
    const std::vector<TransitionEvent>& events,
    const RmpTable* expected_final_table) {
    AuditReport report;
    std::map<std::uint64_t, MutablePageState> states;

    for (std::size_t index = 0U; index < events.size(); ++index) {
        const TransitionEvent& event = events[index];
        if (!event_range_valid(event) ||
            (event.page_size == PageSize::TwoM &&
             !is_aligned(event.gpa, kPageSize2M))) {
            report.add(AuditCode::TransitionInvalidArgument,
                       "transition event has an invalid or unaligned address",
                       event.spa, event.gpa, event.asid,
                       event.initiating_vmpl, index);
            continue;
        }

        MutablePageState& state = states[event.spa];
        switch (event.type) {
            case TransitionEventType::RmpUpdate: {
                if (state.assigned && state.validated) {
                    report.add(AuditCode::ReassignmentWithoutInvalidation,
                               "page was reassigned to a new ASID before PVALIDATE invalidation",
                               event.spa, event.gpa, event.asid, 0U, index);
                    break;
                }
                if (event.initiating_vmpl >= kVmplCount) {
                    report.add(AuditCode::TransitionInvalidArgument,
                               "RMPUPDATE requires a valid initiating VMPL",
                               event.spa, event.gpa, event.asid,
                               event.initiating_vmpl, index);
                    break;
                }
                if (event.asid == 0U) {
                    state = MutablePageState{};
                    break;
                }

                state.assigned = true;
                state.immutable = event.immutable;
                state.validated = false;
                state.vmsa = false;
                state.asid = event.asid;
                state.gpa = event.gpa;
                state.page_size = event.page_size;
                state.permissions.fill(0U);
                break;
            }
            case TransitionEventType::Pvalidate: {
                if (!state.assigned) {
                    report.add(AuditCode::TransitionPageNotAssigned,
                               "PVALIDATE targeted a page without an RMPUPDATE assignment",
                               event.spa, event.gpa, event.asid, 0U, index);
                    break;
                }
                if (state.asid != event.asid || state.gpa != event.gpa ||
                    state.page_size != event.page_size) {
                    const AuditCode code =
                        state.asid != event.asid
                            ? AuditCode::TransitionAsidMismatch
                            : (state.gpa != event.gpa
                                   ? AuditCode::TransitionGpaMismatch
                                   : AuditCode::TransitionPageSizeMismatch);
                    report.add(code,
                               "PVALIDATE identity does not match the active RMP assignment",
                               event.spa, event.gpa, event.asid, 0U, index);
                    break;
                }
                if (event.validate && state.immutable && event.vmsa) {
                    report.add(AuditCode::ImmutableVmsa,
                               "immutable page cannot be validated as VMSA",
                               event.spa, event.gpa, event.asid, 0U, index);
                    break;
                }
                state.validated = event.validate;
                if (event.validate) {
                    state.vmsa = event.vmsa;
                } else {
                    state.vmsa = false;
                }
                break;
            }
            case TransitionEventType::RmpAdjust: {
                if (!state.assigned) {
                    report.add(AuditCode::TransitionPageNotAssigned,
                               "RMPADJUST targeted an unassigned page",
                               event.spa, event.gpa, event.asid, 0U, index);
                    break;
                }
                if (state.asid != event.asid || state.gpa != event.gpa ||
                    state.page_size != event.page_size) {
                    const AuditCode code =
                        state.asid != event.asid
                            ? AuditCode::TransitionAsidMismatch
                            : (state.gpa != event.gpa
                                   ? AuditCode::TransitionGpaMismatch
                                   : AuditCode::TransitionPageSizeMismatch);
                    report.add(code,
                               "RMPADJUST identity does not match the active RMP assignment",
                               event.spa, event.gpa, event.asid, 0U, index);
                    break;
                }
                if (event.target_vmpl >= kVmplCount ||
                    (event.permission_mask & ~kPermissionValidMask) != 0U) {
                    report.add(AuditCode::TransitionInvalidArgument,
                               "RMPADJUST has an invalid target VMPL or permission mask",
                               event.spa, event.gpa, event.asid,
                               event.target_vmpl, index);
                    break;
                }

                const std::uint8_t old_permissions =
                    state.permissions[event.target_vmpl];
                if (event.initiating_vmpl != 0U &&
                    (event.permission_mask &
                     static_cast<std::uint8_t>(~old_permissions)) != 0U) {
                    report.add(AuditCode::NonVmpl0PermissionEscalation,
                               "non-VMPL0 initiator attempted to add permission bits",
                               event.spa, event.gpa, event.asid,
                               event.initiating_vmpl, index);
                    break;
                }
                const bool adds_write =
                    (event.permission_mask & kPermissionWrite) != 0U &&
                    (old_permissions & kPermissionWrite) == 0U;
                if (adds_write && state.vmsa) {
                    report.add(AuditCode::TransitionVmsaWritable,
                               "RMPADJUST attempted to make a VMSA page writable",
                               event.spa, event.gpa, event.asid,
                               event.target_vmpl, index);
                    break;
                }

                const bool code_page =
                    (state.permissions[0U] &
                     (kPermissionUserExecute |
                      kPermissionSupervisorExecute)) != 0U;
                if (adds_write && event.target_vmpl != 0U && code_page) {
                    report.add(AuditCode::TransitionLowVmplCodeWrite,
                               "RMPADJUST granted a low VMPL write access to VMPL0 code",
                               event.spa, event.gpa, event.asid,
                               event.target_vmpl, index);
                    break;
                }

                state.permissions[event.target_vmpl] = event.permission_mask;
                break;
            }
        }
    }

    if (expected_final_table != nullptr) {
        for (const std::pair<const std::uint64_t, MutablePageState>& item :
             states) {
            const RmpRecord* record = expected_final_table->find(item.first);
            if (record == nullptr ||
                !states_match(item.second, record->entry)) {
                report.add(AuditCode::FinalRmpStateMismatch,
                           "replayed transition state does not match final RMP table",
                           item.first, item.second.gpa, item.second.asid);
            }
        }
    }

    return report;
}

AuditReport audit_snapshot(const RmpTable& table,
                           const std::vector<NptMapping>& mappings,
                           const std::vector<TransitionEvent>& events) {
    AuditReport report;
    report.append(audit_rmp_table(table));
    report.append(audit_npt_mappings(table, mappings));
    report.append(audit_vmpl_permissions(table));
    report.append(audit_transition_log(events, &table));
    return report;
}

const char* audit_code_name(AuditCode code) noexcept {
    switch (code) {
        case AuditCode::InvalidArgument:
            return "InvalidArgument";
        case AuditCode::MalformedRmpRecord:
            return "MalformedRmpRecord";
        case AuditCode::ReservedBitSet:
            return "ReservedBitSet";
        case AuditCode::UnassignedPageHasState:
            return "UnassignedPageHasState";
        case AuditCode::InvalidAssignedState:
            return "InvalidAssignedState";
        case AuditCode::LargePageNotAligned:
            return "LargePageNotAligned";
        case AuditCode::LargePageGroupTruncated:
            return "LargePageGroupTruncated";
        case AuditCode::LargePageChildOccupied:
            return "LargePageChildOccupied";
        case AuditCode::LargePageChildStaleValidated:
            return "LargePageChildStaleValidated";
        case AuditCode::LargePageChildSplit:
            return "LargePageChildSplit";
        case AuditCode::VmsaNotValidated:
            return "VmsaNotValidated";
        case AuditCode::VmsaWritable:
            return "VmsaWritable";
        case AuditCode::ImmutableVmsa:
            return "ImmutableVmsa";
        case AuditCode::LowVmplCanWriteHighPrivilegeCode:
            return "LowVmplCanWriteHighPrivilegeCode";
        case AuditCode::NptRangeNotAligned:
            return "NptRangeNotAligned";
        case AuditCode::NptUnassignedRmpPage:
            return "NptUnassignedRmpPage";
        case AuditCode::NptAsidMismatch:
            return "NptAsidMismatch";
        case AuditCode::NptGpaMismatch:
            return "NptGpaMismatch";
        case AuditCode::NptUnvalidatedPage:
            return "NptUnvalidatedPage";
        case AuditCode::NptImmutableWritable:
            return "NptImmutableWritable";
        case AuditCode::NptImmutableVmsa:
            return "NptImmutableVmsa";
        case AuditCode::NptVmsaMismatch:
            return "NptVmsaMismatch";
        case AuditCode::NptUnsplitLargePage:
            return "NptUnsplitLargePage";
        case AuditCode::SharedAliasOfPrivatePage:
            return "SharedAliasOfPrivatePage";
        case AuditCode::DuplicateGuestMapping:
            return "DuplicateGuestMapping";
        case AuditCode::DuplicatePhysicalMapping:
            return "DuplicatePhysicalMapping";
        case AuditCode::GuestMappingOverlap:
            return "GuestMappingOverlap";
        case AuditCode::PhysicalMappingOverlap:
            return "PhysicalMappingOverlap";
        case AuditCode::TransitionInvalidArgument:
            return "TransitionInvalidArgument";
        case AuditCode::TransitionPageNotAssigned:
            return "TransitionPageNotAssigned";
        case AuditCode::TransitionAsidMismatch:
            return "TransitionAsidMismatch";
        case AuditCode::TransitionGpaMismatch:
            return "TransitionGpaMismatch";
        case AuditCode::TransitionPageSizeMismatch:
            return "TransitionPageSizeMismatch";
        case AuditCode::ReassignmentWithoutInvalidation:
            return "ReassignmentWithoutInvalidation";
        case AuditCode::NonVmpl0PermissionEscalation:
            return "NonVmpl0PermissionEscalation";
        case AuditCode::TransitionVmsaWritable:
            return "TransitionVmsaWritable";
        case AuditCode::TransitionLowVmplCodeWrite:
            return "TransitionLowVmplCodeWrite";
        case AuditCode::FinalRmpStateMismatch:
            return "FinalRmpStateMismatch";
    }
    return "UnknownAuditCode";
}

}  // namespace sev_snp_audit
