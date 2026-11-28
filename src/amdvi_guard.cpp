#include "amdvi_guard/amdvi_guard.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <utility>

namespace amdvi_guard {
namespace {

constexpr std::uint64_t kBit0 = 1ULL << 0U;
constexpr std::uint64_t kBit1 = 1ULL << 1U;
constexpr std::uint64_t kDteHadMask = 3ULL << 7U;
constexpr std::uint64_t kDteModeMask = 7ULL << 9U;
constexpr std::uint64_t kDteRootMask = ((1ULL << 40U) - 1ULL) << 12U;
constexpr std::uint64_t kDteIr = 1ULL << 61U;
constexpr std::uint64_t kDteIw = 1ULL << 62U;
constexpr std::uint64_t kDteAllowedWord0 =
    kBit0 | kBit1 | kDteHadMask | kDteModeMask | kDteRootMask |
    (0x3FULL << 52U) | kDteIr | kDteIw;

constexpr std::uint64_t kIrTableBaseMask = ((1ULL << 46U) - 1ULL) << 6U;
constexpr std::uint64_t kDteAllowedWord2 =
    kBit0 | (0xFULL << 1U) | kIrTableBaseMask | (3ULL << 60U);

constexpr std::uint64_t kPtePresent = 1ULL << 0U;
constexpr std::uint64_t kPteNextLevelMask = 7ULL << 9U;
constexpr std::uint64_t kPteAddressMask = ((1ULL << 40U) - 1ULL) << 12U;
constexpr std::uint64_t kPteIr = 1ULL << 61U;
constexpr std::uint64_t kPteIw = 1ULL << 62U;
constexpr std::uint64_t kPteAllowed =
    kPtePresent | kPteNextLevelMask | kPteAddressMask | (1ULL << 59U) |
    (1ULL << 60U) | kPteIr | kPteIw;

constexpr std::uint64_t kIrteLowAllowed = (1ULL << 32U) - 1ULL;
constexpr std::uint64_t kIrteHighAllowed = 0xFFULL | (0xFFULL << 56U);

constexpr std::uint64_t kMaxU64 = std::numeric_limits<std::uint64_t>::max();

std::uint64_t load_le64(const std::uint8_t* bytes) noexcept
{
    std::uint64_t value = 0U;
    for (unsigned int index = 0U; index < 8U; ++index) {
        value |= static_cast<std::uint64_t>(bytes[index])
                 << static_cast<unsigned int>(index * 8U);
    }
    return value;
}

std::uint64_t address_limit(std::uint8_t width) noexcept
{
    if (width >= 64U) {
        return kMaxU64;
    }
    return (1ULL << width) - 1ULL;
}

bool interval_fits(std::uint64_t base, std::uint64_t length,
                   std::uint8_t width) noexcept
{
    if (length == 0U || interval_add_overflows(base, length)) {
        return false;
    }
    const std::uint64_t limit = address_limit(width);
    if (base > limit) {
        return false;
    }
    return (length - 1ULL) <= (limit - base);
}

bool ranges_are_well_formed(std::uint64_t base, std::uint64_t length,
                            std::uint8_t width) noexcept
{
    return base == (base & ~(kPageSize - 1ULL)) &&
           length == (length & ~(kPageSize - 1ULL)) &&
           interval_fits(base, length, width);
}

bool contains_apic_id(const std::vector<std::uint32_t>& ids,
                      std::uint32_t value) noexcept
{
    return std::find(ids.begin(), ids.end(), value) != ids.end();
}

bool sets_are_disjoint(const std::vector<std::uint32_t>& first,
                       const std::vector<std::uint32_t>& second) noexcept
{
    for (const std::uint32_t id : first) {
        if (contains_apic_id(second, id)) {
            return false;
        }
    }
    return !first.empty() && !second.empty();
}

class Validator {
public:
    Validator(const ValidationConfig& config,
              const PhysicalReadCallback& read_physical)
        : config_(config), read_physical_(read_physical)
    {
    }

    ValidationReport run()
    {
        validate_config();
        if (!read_physical_) {
            add_issue(IssueCode::InvalidConfig, 0xFFFFU, 0U,
                      "physical memory callback is empty");
            return std::move(report_);
        }

        for (const DeviceSpec& spec : config_.devices) {
            validate_device(spec);
        }
        detect_cross_device_conflicts();
        validate_ivmd_regions();
        return std::move(report_);
    }

private:
    void add_issue(IssueCode code, DeviceId device_id, std::uint64_t address,
                   std::string detail)
    {
        Issue issue;
        issue.severity = Severity::Error;
        issue.code = code;
        issue.device_id = device_id;
        issue.address = address;
        issue.detail = std::move(detail);
        report_.issues.push_back(std::move(issue));
    }

    std::size_t error_count() const noexcept
    {
        return report_.error_count();
    }

    bool read_memory(std::uint64_t address, void* destination,
                     std::size_t length)
    {
        return read_physical_(address, destination, length);
    }

    void validate_config()
    {
        if (config_.host_physical_address_width == 0U ||
            config_.host_physical_address_width > 64U) {
            add_issue(IssueCode::InvalidConfig, 0xFFFFU, 0U,
                      "host physical address width must be 1..64");
        }
        if (config_.guest_physical_address_width == 0U ||
            config_.guest_physical_address_width > 64U) {
            add_issue(IssueCode::InvalidConfig, 0xFFFFU, 0U,
                      "guest physical address width must be 1..64");
        }
        if (config_.minimum_vector > config_.maximum_vector) {
            add_issue(IssueCode::InvalidConfig, 0xFFFFU, 0U,
                      "minimum vector exceeds maximum vector");
        }
        if (config_.max_irte_entries == 0U ||
            config_.max_page_table_reads == 0U ||
            config_.max_pte_visits == 0U) {
            add_issue(IssueCode::InvalidConfig, 0xFFFFU, 0U,
                      "walk or IRTE limit must be non-zero");
        }
        if (config_.device_table_base !=
            (config_.device_table_base & ~(kPageSize - 1ULL))) {
            add_issue(IssueCode::InvalidConfig, 0xFFFFU,
                      config_.device_table_base,
                      "device table base is not 4KB aligned");
        }
        if (config_.device_table_base >
            address_limit(config_.host_physical_address_width)) {
            add_issue(IssueCode::InvalidConfig, 0xFFFFU,
                      config_.device_table_base,
                      "device table base exceeds host address width");
        }

        for (const AliasRange& alias : config_.alias_ranges) {
            if (alias.first_device_id > alias.last_device_id ||
                (alias.alias_device_id >= alias.first_device_id &&
                 alias.alias_device_id <= alias.last_device_id)) {
                add_issue(IssueCode::AliasRangeInvalid, alias.alias_device_id,
                          0U, "alias range is reversed or points into itself");
            }
        }
        for (std::size_t left = 0U; left < config_.alias_ranges.size();
             ++left) {
            for (std::size_t right = left + 1U;
                 right < config_.alias_ranges.size(); ++right) {
                const AliasRange& first = config_.alias_ranges[left];
                const AliasRange& second = config_.alias_ranges[right];
                const bool overlap =
                    first.first_device_id <= second.last_device_id &&
                    second.first_device_id <= first.last_device_id;
                if (overlap &&
                    first.alias_device_id != second.alias_device_id) {
                    add_issue(IssueCode::AliasRangeInvalid,
                              first.alias_device_id, 0U,
                              "overlapping alias ranges have different "
                              "targets");
                }
            }
        }

        for (const ProtectedRange& range : config_.protected_ranges) {
            if (!ranges_are_well_formed(
                    range.base, range.length,
                    config_.host_physical_address_width)) {
                add_issue(IssueCode::InvalidConfig, 0xFFFFU, range.base,
                          "protected range is empty, unaligned, wrapping, or "
                          "outside host address width");
            }
        }

        std::vector<DeviceId> seen;
        seen.reserve(config_.devices.size());
        for (const DeviceSpec& spec : config_.devices) {
            if (std::find(seen.begin(), seen.end(), spec.device_id) !=
                seen.end()) {
                add_issue(IssueCode::DuplicateDevice, spec.device_id, 0U,
                          "device appears more than once");
            } else {
                seen.push_back(spec.device_id);
            }
        }
    }

    void validate_device(const DeviceSpec& spec)
    {
        DeviceReport report;
        report.device_id = spec.device_id;
        report.dte_device_id =
            resolve_dte_device_id(spec.device_id, config_.alias_ranges);

        const std::uint64_t dte_index =
            static_cast<std::uint64_t>(report.dte_device_id);
        if (dte_index > (kMaxU64 - config_.device_table_base) / kDteSize) {
            add_issue(IssueCode::DeviceTableAddressOverflow, spec.device_id,
                      config_.device_table_base,
                      "device table entry address overflows");
            report_.devices.push_back(std::move(report));
            return;
        }
        report.dte_physical_address =
            config_.device_table_base + dte_index * kDteSize;
        const std::uint64_t host_limit =
            address_limit(config_.host_physical_address_width);
        if (!interval_fits(report.dte_physical_address,
                           static_cast<std::uint64_t>(kDteSize),
                           config_.host_physical_address_width) ||
            report.dte_physical_address > host_limit) {
            add_issue(IssueCode::DeviceTableAddressOverflow, spec.device_id,
                      report.dte_physical_address,
                      "device table entry exceeds host address width");
            report_.devices.push_back(std::move(report));
            return;
        }

        std::array<std::uint8_t, kDteSize> raw_dte{};
        if (!read_memory(report.dte_physical_address, raw_dte.data(),
                         raw_dte.size())) {
            add_issue(IssueCode::DeviceTableReadFailed, spec.device_id,
                      report.dte_physical_address,
                      "failed to read 32-byte device table entry");
            report_.devices.push_back(std::move(report));
            return;
        }
        if (!Dte::from_bytes(raw_dte.data(), report.dte)) {
            add_issue(IssueCode::DeviceTableReadFailed, spec.device_id,
                      report.dte_physical_address,
                      "failed to decode device table entry");
            report_.devices.push_back(std::move(report));
            return;
        }
        report.dte_fields = decode_dte_fields(report.dte);

        const std::size_t before_dte = error_count();
        validate_dte(spec.device_id, report);
        report.dte_valid = error_count() == before_dte;

        if (report.dte_valid && report.dte_fields.mode >= 1U &&
            report.dte_fields.mode <= 6U) {
            const std::size_t before_pages = error_count();
            table_reads_ = 0U;
            pte_visits_ = 0U;
            walk_page_table(report, report.dte_fields.mode,
                            report.dte_fields.page_table_root, 0U,
                            report.dte_fields.read_allowed,
                            report.dte_fields.write_allowed);
            finalize_mappings(report);
            report.page_tables_valid = error_count() == before_pages;
        }

        if (report.dte_valid && report.dte_fields.interrupt_remap_enabled) {
            const std::size_t before_irte = error_count();
            validate_irte_table(spec, report);
            report.interrupts_valid = error_count() == before_irte;
        }

        report_.devices.push_back(std::move(report));
    }

    void validate_dte(DeviceId device_id, DeviceReport& report)
    {
        const Dte& dte = report.dte;
        const DteFields& fields = report.dte_fields;
        const std::uint64_t host_limit =
            address_limit(config_.host_physical_address_width);

        if ((dte.words[0] & ~kDteAllowedWord0) != 0U) {
            add_issue(IssueCode::DteReservedBitsSet, device_id,
                      report.dte_physical_address,
                      "reserved DTE DW0 bits are non-zero");
        }
        if ((dte.words[1] & ~0xFFFFULL) != 0U) {
            add_issue(IssueCode::DteReservedWordSet, device_id,
                      report.dte_physical_address,
                      "reserved DTE DW1 bits are non-zero");
        }
        if ((dte.words[2] & ~kDteAllowedWord2) != 0U) {
            add_issue(IssueCode::DteReservedBitsSet, device_id,
                      report.dte_physical_address,
                      "reserved interrupt-remapping DTE bits are non-zero");
        }
        if (dte.words[3] != 0U) {
            add_issue(IssueCode::DteReservedWordSet, device_id,
                      report.dte_physical_address,
                      "reserved DTE DW3 is non-zero");
        }

        if (!fields.valid) {
            add_issue(IssueCode::DteNotPresent, device_id,
                      report.dte_physical_address, "DTE V bit is clear");
        }

        if (fields.mode == 0U) {
            if (!config_.allow_identity_mode) {
                add_issue(IssueCode::DtePassthroughMode, device_id,
                          fields.page_table_root,
                          "DTE Mode=0 passthrough bypass is rejected");
            }
        } else if (fields.mode > 6U) {
            add_issue(IssueCode::DteInvalidMode, device_id,
                      report.dte_physical_address,
                      "DTE Mode must be 1..6 for translated DMA");
        } else {
            if (!fields.translation_valid) {
                add_issue(IssueCode::DteTranslationInvalid, device_id,
                          report.dte_physical_address,
                          "DTE TV bit is clear in a translated mode");
            }
            if ((fields.page_table_root & (kPageSize - 1ULL)) != 0U) {
                add_issue(IssueCode::DteRootMisaligned, device_id,
                          fields.page_table_root,
                          "DTE page table root is not 4KB aligned");
            }
            if (fields.page_table_root == 0U ||
                fields.page_table_root > host_limit) {
                add_issue(IssueCode::DteRootOutOfRange, device_id,
                          fields.page_table_root,
                          "DTE page table root is zero or exceeds host "
                          "address width");
            }
        }

        if (!fields.interrupt_remap_enabled) {
            add_issue(IssueCode::DteInterruptRemapDisabled, device_id,
                      report.dte_physical_address,
                      "DTE does not enable interrupt remapping");
        }
        if (fields.interrupt_control != 2U) {
            add_issue(IssueCode::DteInterruptControlUnsupported, device_id,
                      report.dte_physical_address,
                      "IntCtl is not the 128-bit IRTE format value 2");
        }
        if (fields.interrupt_table_base >
            (host_limit & ~0x7FULL)) {
            add_issue(IssueCode::DteInterruptTableOutOfRange, device_id,
                      fields.interrupt_table_base,
                      "interrupt table base exceeds host address width");
        }
        if ((fields.interrupt_table_base & 0x7FULL) != 0U) {
            add_issue(IssueCode::DteInterruptTableMisaligned, device_id,
                      fields.interrupt_table_base,
                      "interrupt table base is not 128-byte aligned");
        }

        std::uint64_t entry_count = 1U;
        if (fields.interrupt_table_length >= 63U) {
            entry_count = kMaxU64;
        } else {
            entry_count = 1ULL << fields.interrupt_table_length;
        }
        if (entry_count > static_cast<std::uint64_t>(
                              config_.max_irte_entries)) {
            add_issue(IssueCode::DteInterruptTableTooLarge, device_id,
                      fields.interrupt_table_base,
                      "2^IntTabLen exceeds configured IRTE limit");
        }
    }

    void walk_page_table(DeviceReport& report, std::uint8_t level,
                         std::uint64_t table_address, std::uint64_t prefix,
                         bool readable, bool writable)
    {
        if (level == 0U || level > 6U) {
            add_issue(IssueCode::PageTableInvalidNextLevel, report.device_id,
                      table_address, "page-table walk level is outside 1..6");
            return;
        }
        if (table_reads_ >= config_.max_page_table_reads) {
            report_walk_budget(report, table_address);
            return;
        }
        ++table_reads_;

        std::array<std::uint8_t, kPageSize> raw_table{};
        if (!read_memory(table_address, raw_table.data(), raw_table.size())) {
            add_issue(IssueCode::PageTableReadFailed, report.device_id,
                      table_address, "failed to read a 4KB I/O page table");
            return;
        }

        const unsigned int shift = static_cast<unsigned int>(
            12U + 9U * (static_cast<unsigned int>(level) - 1U));
        for (std::size_t index = 0U; index < kPageTableEntries; ++index) {
            if (pte_visits_ >= config_.max_pte_visits) {
                report_walk_budget(report, table_address);
                return;
            }
            ++pte_visits_;

            const std::uint64_t pte =
                load_le64(raw_table.data() + index * sizeof(std::uint64_t));
            if ((pte & kPtePresent) == 0U) {
                continue;
            }
            if ((pte & ~kPteAllowed) != 0U) {
                add_issue(IssueCode::PageTableReservedBitsSet,
                          report.device_id, pte,
                          "reserved I/O PTE bits are non-zero");
                continue;
            }

            const bool path_readable = readable && ((pte & kPteIr) != 0U);
            const bool path_writable = writable && ((pte & kPteIw) != 0U);
            const std::uint8_t next_level = static_cast<std::uint8_t>(
                (pte & kPteNextLevelMask) >> 9U);
            const std::uint64_t iova =
                prefix | (static_cast<std::uint64_t>(index) << shift);

            if (next_level == 7U) {
                handle_huge_page(report, level, pte, iova, path_readable,
                                 path_writable);
                continue;
            }

            if (next_level == 0U) {
                if (level != 1U) {
                    add_issue(IssueCode::PageTableInvalidNextLevel,
                              report.device_id, pte,
                              "4KB leaf is only accepted at level 1");
                    continue;
                }
                const std::uint64_t spa = pte & kPteAddressMask;
                add_mapping(report, iova, kPageSize, spa, path_readable,
                            path_writable);
                continue;
            }

            if (next_level != static_cast<std::uint8_t>(level - 1U)) {
                add_issue(IssueCode::PageTableInvalidNextLevel,
                          report.device_id, pte,
                          "Next Level does not descend one table level");
                continue;
            }

            const std::uint64_t child = pte & kPteAddressMask;
            if ((child & (kPageSize - 1ULL)) != 0U) {
                add_issue(IssueCode::PageTableAddressMisaligned,
                          report.device_id, child,
                          "next page table is not 4KB aligned");
                continue;
            }
            if (child == 0U) {
                add_issue(IssueCode::PageTableAddressMisaligned,
                          report.device_id, child,
                          "next page table address is zero");
                continue;
            }
            if (child > address_limit(config_.host_physical_address_width)) {
                add_issue(IssueCode::PageTableAddressOutOfRange,
                          report.device_id, child,
                          "next page table exceeds host address width");
                continue;
            }
            walk_page_table(report, static_cast<std::uint8_t>(level - 1U),
                            child, iova, path_readable, path_writable);
        }
    }

    void handle_huge_page(DeviceReport& report, std::uint8_t level,
                          std::uint64_t pte, std::uint64_t iova,
                          bool readable, bool writable)
    {
        std::uint64_t page_size = 0U;
        std::uint64_t spa = 0U;
        if (!decode_huge_page(pte, page_size, spa)) {
            add_issue(IssueCode::PageTableHugePageMalformed, report.device_id,
                      pte, "Next Level=7 page-size marker is malformed");
            return;
        }

        const unsigned int covered_bits = 12U + 9U * level;
        const std::uint64_t covered_size =
            covered_bits >= 64U ? 0U : (1ULL << covered_bits);
        if (covered_size != 0U && page_size > covered_size) {
            add_issue(IssueCode::PageTableHugePageTooLarge, report.device_id,
                      pte, "huge page exceeds the DTE Mode address span");
            return;
        }
        const unsigned int minimum_bits = 12U + 9U * (level - 1U);
        const std::uint64_t minimum_size = 1ULL << minimum_bits;
        if (page_size < minimum_size) {
            add_issue(IssueCode::PageTableHugePageTooSmall, report.device_id,
                      pte,
                      "huge page is smaller than the current table entry span");
            return;
        }

        const std::uint64_t page_mask = page_size - 1ULL;
        const std::uint64_t iova_base = iova & ~page_mask;
        add_mapping(report, iova_base, page_size, spa, readable, writable);
    }

    void add_mapping(DeviceReport& report, std::uint64_t iova,
                     std::uint64_t length, std::uint64_t spa, bool readable,
                     bool writable)
    {
        if (interval_add_overflows(iova, length)) {
            add_issue(IssueCode::PageTableIovaOverflow, report.device_id, iova,
                      "mapped I/O virtual range wraps the 64-bit IOVA space");
            return;
        }

        const std::uint8_t output_width =
            std::min(config_.host_physical_address_width,
                     config_.guest_physical_address_width);
        if (!interval_fits(spa, length, output_width)) {
            add_issue(IssueCode::PageTableOutputOutOfRange, report.device_id,
                      spa,
                      "translated SPA range exceeds configured physical width");
            return;
        }

        for (const ProtectedRange& range : config_.protected_ranges) {
            if (ranges_overlap(spa, length, range.base, range.length)) {
                const IssueCode code =
                    range.kind == ProtectedRangeKind::SensitiveMmio
                        ? IssueCode::SensitiveMmioOverlap
                        : IssueCode::ProtectedRangeOverlap;
                add_issue(code, report.device_id, spa,
                          "DMA mapping overlaps protected range '" +
                              range.name + "'");
            }
        }

        Mapping mapping;
        mapping.iova_begin = iova;
        mapping.iova_end = iova + length;
        mapping.spa_begin = spa;
        mapping.readable = readable;
        mapping.writable = writable;
        report.mappings.push_back(mapping);
    }

    void finalize_mappings(DeviceReport& report)
    {
        std::sort(report.mappings.begin(), report.mappings.end(),
                  [](const Mapping& left, const Mapping& right) {
                      if (left.iova_begin != right.iova_begin) {
                          return left.iova_begin < right.iova_begin;
                      }
                      return left.iova_end < right.iova_end;
                  });

        std::vector<Mapping> merged;
        merged.reserve(report.mappings.size());
        for (const Mapping& mapping : report.mappings) {
            if (merged.empty()) {
                merged.push_back(mapping);
                continue;
            }

            Mapping& previous = merged.back();
            if (mapping.iova_begin < previous.iova_end) {
                const bool exact_duplicate =
                    mapping.iova_begin == previous.iova_begin &&
                    mapping.iova_end == previous.iova_end &&
                    mapping.spa_begin == previous.spa_begin &&
                    mapping.readable == previous.readable &&
                    mapping.writable == previous.writable;
                if (!exact_duplicate) {
                    add_issue(IssueCode::OverlappingMapping, report.device_id,
                              mapping.iova_begin,
                              "overlapping IOVA mappings have different "
                              "translation or permissions");
                }
                continue;
            }

            const bool contiguous =
                mapping.iova_begin == previous.iova_end &&
                mapping.spa_begin ==
                    previous.spa_begin + previous.length() &&
                mapping.readable == previous.readable &&
                mapping.writable == previous.writable;
            if (contiguous) {
                previous.iova_end = mapping.iova_end;
            } else {
                merged.push_back(mapping);
            }
        }
        report.mappings = std::move(merged);
    }

    void report_walk_budget(DeviceReport& report, std::uint64_t address)
    {
        if (!walk_budget_reported_) {
            walk_budget_reported_ = true;
            add_issue(IssueCode::PageWalkBudgetExceeded, report.device_id,
                      address,
                      "page-table walk exceeded configured read/PTE budget");
        }
    }

    void validate_irte_table(const DeviceSpec& spec, DeviceReport& report)
    {
        const DteFields& fields = report.dte_fields;
        std::uint64_t entry_count = 1U;
        if (fields.interrupt_table_length >= 63U) {
            add_issue(IssueCode::DteInterruptTableTooLarge, spec.device_id,
                      fields.interrupt_table_base,
                      "2^IntTabLen cannot be represented");
            return;
        }
        entry_count = 1ULL << fields.interrupt_table_length;
        report.irte_count = entry_count;
        if (entry_count > static_cast<std::uint64_t>(
                              config_.max_irte_entries)) {
            add_issue(IssueCode::DteInterruptTableTooLarge, spec.device_id,
                      fields.interrupt_table_base,
                      "interrupt table exceeds configured IRTE limit");
            return;
        }

        const std::size_t count = static_cast<std::size_t>(entry_count);
        std::vector<std::uint32_t> observed_destinations;
        bool empty_whitelist_reported = false;

        for (std::size_t index = 0U; index < count; ++index) {
            const std::uint64_t offset =
                static_cast<std::uint64_t>(index) *
                static_cast<std::uint64_t>(kIrteSize);
            if (offset > kMaxU64 - fields.interrupt_table_base) {
                add_issue(IssueCode::DteInterruptTableOutOfRange,
                          spec.device_id, fields.interrupt_table_base,
                          "IRTE address arithmetic overflows");
                return;
            }
            const std::uint64_t address =
                fields.interrupt_table_base + offset;
            if (!interval_fits(
                    address, static_cast<std::uint64_t>(kIrteSize),
                    config_.host_physical_address_width)) {
                add_issue(IssueCode::DteInterruptTableOutOfRange,
                          spec.device_id, address,
                          "IRTE exceeds host address width");
                return;
            }

            std::array<std::uint8_t, kIrteSize> raw{};
            if (!read_memory(address, raw.data(), raw.size())) {
                add_issue(IssueCode::IrteTableReadFailed, spec.device_id,
                          address, "failed to read a 128-bit IRTE");
                return;
            }

            Irte irte{};
            if (!Irte::from_bytes(raw.data(), irte)) {
                add_issue(IssueCode::IrteTableReadFailed, spec.device_id,
                          address, "failed to decode a 128-bit IRTE");
                return;
            }

            if ((irte.words[0] & ~kIrteLowAllowed) != 0U ||
                (irte.words[1] & ~kIrteHighAllowed) != 0U) {
                add_issue(IssueCode::IrteReservedBitsSet, spec.device_id,
                          address, "reserved IRTE bits are non-zero");
            }
            if (!irte.remap_enabled()) {
                continue;
            }

            const std::uint8_t delivery = irte.delivery_mode();
            if (delivery == 2U || delivery == 4U || delivery == 5U ||
                delivery == 6U) {
                add_issue(IssueCode::IrtePrivilegedDeliveryMode,
                          spec.device_id, address,
                          "IRTE attempts SMI/NMI/INIT/ExtINT delivery");
            } else if (delivery == 3U || delivery > 6U) {
                add_issue(IssueCode::IrteInvalidDeliveryMode, spec.device_id,
                          address, "IRTE uses a reserved delivery mode");
            }

            if (irte.logical_destination()) {
                add_issue(IssueCode::IrteLogicalDestinationUnsupported,
                          spec.device_id, address,
                          "logical APIC destination bypasses physical-ID "
                          "whitelist semantics");
            }
            if (irte.guest_mode()) {
                add_issue(IssueCode::IrteGuestModeUnsupported, spec.device_id,
                          address,
                          "guest/virtual APIC IRTE mode is not auditable here");
            }

            const std::uint8_t vector = irte.vector();
            if (vector < config_.minimum_vector ||
                vector > config_.maximum_vector) {
                add_issue(IssueCode::IrteVectorOutOfRange, spec.device_id,
                          address, "IRTE vector is outside configured range");
            }

            const std::uint32_t apic_id = irte.destination_apic_id();
            if (!contains_apic_id(observed_destinations, apic_id)) {
                observed_destinations.push_back(apic_id);
            }
            if (config_.allowed_apic_ids.empty()) {
                if (!empty_whitelist_reported) {
                    empty_whitelist_reported = true;
                    add_issue(IssueCode::IrteApicIdNotAllowed,
                              spec.device_id, address,
                              "APIC ID whitelist is empty; fail-closed");
                }
            } else if (!contains_apic_id(config_.allowed_apic_ids,
                                         apic_id)) {
                add_issue(IssueCode::IrteApicIdNotAllowed, spec.device_id,
                          address,
                          "IRTE destination APIC ID is not whitelisted");
            }
        }

        observed_destinations_[spec.device_id] = observed_destinations;
    }

    void detect_cross_device_conflicts()
    {
        std::map<std::uint64_t, std::vector<std::size_t>> by_dte;
        std::map<std::uint16_t, std::vector<std::size_t>> by_domain;
        std::map<std::uint64_t, std::vector<std::size_t>> by_irt;

        for (std::size_t index = 0U; index < report_.devices.size(); ++index) {
            const DeviceReport& device = report_.devices[index];
            if (device.dte_valid) {
                by_dte[device.dte_physical_address].push_back(index);
                by_domain[device.dte_fields.domain_id].push_back(index);
                if (device.dte_fields.interrupt_remap_enabled) {
                    by_irt[device.dte_fields.interrupt_table_base].push_back(
                        index);
                }
            }
        }

        for (const auto& entry : by_dte) {
            const std::vector<std::size_t>& members = entry.second;
            for (std::size_t left = 0U; left < members.size(); ++left) {
                for (std::size_t right = left + 1U; right < members.size();
                     ++right) {
                    const DeviceReport& first = report_.devices[members[left]];
                    const DeviceReport& second =
                        report_.devices[members[right]];
                    if (tenant_of(first.device_id) ==
                        tenant_of(second.device_id)) {
                        continue;
                    }
                    const bool alias_involved =
                        first.dte_device_id != first.device_id ||
                        second.dte_device_id != second.device_id;
                    add_issue(alias_involved
                                  ? IssueCode::AliasSharedDteCrossTenant
                                  : IssueCode::SharedDteCrossTenant,
                              first.device_id, entry.first,
                              "different tenants resolve to one DTE");
                }
            }
        }

        if (config_.require_unique_domain_per_tenant) {
            for (const auto& entry : by_domain) {
                const std::vector<std::size_t>& members = entry.second;
                for (std::size_t left = 0U; left < members.size(); ++left) {
                    for (std::size_t right = left + 1U;
                         right < members.size(); ++right) {
                        const DeviceReport& first =
                            report_.devices[members[left]];
                        const DeviceReport& second =
                            report_.devices[members[right]];
                        if (tenant_of(first.device_id) !=
                            tenant_of(second.device_id)) {
                            add_issue(
                                IssueCode::CrossTenantDomainConflict,
                                first.device_id,
                                static_cast<std::uint64_t>(
                                    entry.first),
                                "different tenants share one DomainID");
                        }
                    }
                }
            }
        }

        if (!config_.reject_shared_irte_table_disjoint_targets) {
            return;
        }
        for (const auto& entry : by_irt) {
            const std::vector<std::size_t>& members = entry.second;
            for (std::size_t left = 0U; left < members.size(); ++left) {
                for (std::size_t right = left + 1U; right < members.size();
                     ++right) {
                    const DeviceReport& first = report_.devices[members[left]];
                    const DeviceReport& second =
                        report_.devices[members[right]];
                    if (tenant_of(first.device_id) !=
                        tenant_of(second.device_id)) {
                        add_issue(IssueCode::SharedIrteTableCrossTenant,
                                  first.device_id, entry.first,
                                  "different tenants share one IRTE table");
                    }

                    const std::vector<std::uint32_t> first_targets =
                        targets_of(members[left]);
                    const std::vector<std::uint32_t> second_targets =
                        targets_of(members[right]);
                    if (sets_are_disjoint(first_targets, second_targets)) {
                        add_issue(
                            IssueCode::SharedIrteTableDisjointTargets,
                            first.device_id, entry.first,
                            "devices with mutually exclusive target queues "
                            "share an IRTE table");
                    }

                    const DeviceSpec* first_spec =
                        spec_of(first.device_id);
                    const DeviceSpec* second_spec =
                        spec_of(second.device_id);
                    if (first_spec != nullptr && second_spec != nullptr &&
                        first_spec->interrupt_queue != 0U &&
                        second_spec->interrupt_queue != 0U &&
                        first_spec->interrupt_queue !=
                            second_spec->interrupt_queue) {
                        add_issue(
                            IssueCode::SharedIrteTableDisjointTargets,
                            first.device_id, entry.first,
                            "different interrupt queues share an IRTE table");
                    }
                }
            }
        }
    }

    void validate_ivmd_regions()
    {
        for (const IvmdRegion& region : config_.ivmd_regions) {
            if (region.first_device_id > region.last_device_id ||
                !ranges_are_well_formed(
                    region.base, region.length,
                    config_.host_physical_address_width)) {
                const IssueCode code =
                    interval_add_overflows(region.base, region.length)
                        ? IssueCode::IvmdOverflow
                        : IssueCode::IvmdRangeInvalid;
                add_issue(code, region.first_device_id, region.base,
                          "IVMD range is reversed, unaligned, empty, wrapping, "
                          "or outside host address width");
                continue;
            }

            for (const ProtectedRange& range : config_.protected_ranges) {
                if (ranges_overlap(region.base, region.length, range.base,
                                   range.length)) {
                    add_issue(IssueCode::IvmdProtectedOverlap,
                              region.first_device_id, region.base,
                              "IVMD overlaps protected range '" + range.name +
                                  "'");
                }
            }

            bool matched_device = false;
            for (const DeviceSpec& spec : config_.devices) {
                if (spec.device_id < region.first_device_id ||
                    spec.device_id > region.last_device_id) {
                    continue;
                }
                matched_device = true;
                const DeviceReport* report = report_of(spec.device_id);
                if (report == nullptr || !report->page_tables_valid) {
                    add_issue(IssueCode::IvmdIdentityMappingMissing,
                              spec.device_id, region.base,
                              "IVMD device has no valid page table");
                    continue;
                }
                validate_identity_range(*report, region);
            }
            if (!matched_device) {
                add_issue(IssueCode::IvmdNoDevice, region.first_device_id,
                          region.base,
                          "IVMD range covers no configured device");
            }
        }
    }

    void validate_identity_range(const DeviceReport& report,
                                 const IvmdRegion& region)
    {
        const std::uint64_t end = region.base + region.length;
        std::uint64_t cursor = region.base;
        bool missing = false;
        bool permissions = false;

        for (const Mapping& mapping : report.mappings) {
            if (mapping.iova_end <= cursor) {
                continue;
            }
            if (mapping.iova_begin > cursor) {
                missing = true;
                break;
            }
            if ((region.require_read && !mapping.readable) ||
                (region.require_write && !mapping.writable)) {
                permissions = true;
            }

            const std::uint64_t offset = cursor - mapping.iova_begin;
            if (mapping.spa_begin + offset != cursor) {
                add_issue(IssueCode::IvmdIdentityMappingMissing,
                          report.device_id, cursor,
                          "IVMD mapping is not strictly identity-equal");
                return;
            }

            cursor = std::min(mapping.iova_end, end);
            if (cursor == end) {
                break;
            }
        }

        if (cursor != end || missing) {
            add_issue(IssueCode::IvmdIdentityMappingMissing, report.device_id,
                      cursor, "IVMD range has a translation gap");
        }
        if (permissions) {
            add_issue(IssueCode::IvmdIdentityMappingMissing, report.device_id,
                      region.base,
                      "IVMD identity mapping lacks required permissions");
        }
    }

    std::uint64_t tenant_of(DeviceId device_id) const
    {
        const DeviceSpec* spec = spec_of(device_id);
        return spec == nullptr ? 0U : spec->tenant_id;
    }

    const DeviceSpec* spec_of(DeviceId device_id) const
    {
        for (const DeviceSpec& spec : config_.devices) {
            if (spec.device_id == device_id) {
                return &spec;
            }
        }
        return nullptr;
    }

    const DeviceReport* report_of(DeviceId device_id) const
    {
        for (const DeviceReport& report : report_.devices) {
            if (report.device_id == device_id) {
                return &report;
            }
        }
        return nullptr;
    }

    std::vector<std::uint32_t> targets_of(std::size_t report_index) const
    {
        const DeviceReport& report = report_.devices[report_index];
        const DeviceSpec* spec = spec_of(report.device_id);
        if (spec != nullptr && !spec->target_apic_ids.empty()) {
            return spec->target_apic_ids;
        }
        const auto observed = observed_destinations_.find(report.device_id);
        if (observed != observed_destinations_.end()) {
            return observed->second;
        }
        return {};
    }

    const ValidationConfig& config_;
    const PhysicalReadCallback& read_physical_;
    ValidationReport report_;
    std::size_t table_reads_{0U};
    std::size_t pte_visits_{0U};
    bool walk_budget_reported_{false};
    std::map<DeviceId, std::vector<std::uint32_t>> observed_destinations_;
};

}

const char* to_string(IssueCode code) noexcept
{
    switch (code) {
    case IssueCode::None:
        return "None";
    case IssueCode::InvalidConfig:
        return "InvalidConfig";
    case IssueCode::DuplicateDevice:
        return "DuplicateDevice";
    case IssueCode::DeviceTableReadFailed:
        return "DeviceTableReadFailed";
    case IssueCode::DeviceTableAddressOverflow:
        return "DeviceTableAddressOverflow";
    case IssueCode::DteNotPresent:
        return "DteNotPresent";
    case IssueCode::DteTranslationInvalid:
        return "DteTranslationInvalid";
    case IssueCode::DtePassthroughMode:
        return "DtePassthroughMode";
    case IssueCode::DteInvalidMode:
        return "DteInvalidMode";
    case IssueCode::DteReservedBitsSet:
        return "DteReservedBitsSet";
    case IssueCode::DteRootMisaligned:
        return "DteRootMisaligned";
    case IssueCode::DteRootOutOfRange:
        return "DteRootOutOfRange";
    case IssueCode::DteInterruptRemapDisabled:
        return "DteInterruptRemapDisabled";
    case IssueCode::DteInterruptControlUnsupported:
        return "DteInterruptControlUnsupported";
    case IssueCode::DteInterruptTableMisaligned:
        return "DteInterruptTableMisaligned";
    case IssueCode::DteInterruptTableOutOfRange:
        return "DteInterruptTableOutOfRange";
    case IssueCode::DteInterruptTableTooLarge:
        return "DteInterruptTableTooLarge";
    case IssueCode::DteReservedWordSet:
        return "DteReservedWordSet";
    case IssueCode::PageTableReadFailed:
        return "PageTableReadFailed";
    case IssueCode::PageTableAddressMisaligned:
        return "PageTableAddressMisaligned";
    case IssueCode::PageTableAddressOutOfRange:
        return "PageTableAddressOutOfRange";
    case IssueCode::PageTableReservedBitsSet:
        return "PageTableReservedBitsSet";
    case IssueCode::PageTableInvalidNextLevel:
        return "PageTableInvalidNextLevel";
    case IssueCode::PageTableHugePageMalformed:
        return "PageTableHugePageMalformed";
    case IssueCode::PageTableHugePageTooSmall:
        return "PageTableHugePageTooSmall";
    case IssueCode::PageTableHugePageTooLarge:
        return "PageTableHugePageTooLarge";
    case IssueCode::PageTableOutputOutOfRange:
        return "PageTableOutputOutOfRange";
    case IssueCode::PageTableIovaOverflow:
        return "PageTableIovaOverflow";
    case IssueCode::PageWalkBudgetExceeded:
        return "PageWalkBudgetExceeded";
    case IssueCode::OverlappingMapping:
        return "OverlappingMapping";
    case IssueCode::ProtectedRangeOverlap:
        return "ProtectedRangeOverlap";
    case IssueCode::SensitiveMmioOverlap:
        return "SensitiveMmioOverlap";
    case IssueCode::IrteTableReadFailed:
        return "IrteTableReadFailed";
    case IssueCode::IrteRemapDisabled:
        return "IrteRemapDisabled";
    case IssueCode::IrteReservedBitsSet:
        return "IrteReservedBitsSet";
    case IssueCode::IrtePrivilegedDeliveryMode:
        return "IrtePrivilegedDeliveryMode";
    case IssueCode::IrteInvalidDeliveryMode:
        return "IrteInvalidDeliveryMode";
    case IssueCode::IrteVectorOutOfRange:
        return "IrteVectorOutOfRange";
    case IssueCode::IrteApicIdNotAllowed:
        return "IrteApicIdNotAllowed";
    case IssueCode::IrteLogicalDestinationUnsupported:
        return "IrteLogicalDestinationUnsupported";
    case IssueCode::IrteGuestModeUnsupported:
        return "IrteGuestModeUnsupported";
    case IssueCode::SharedIrteTableCrossTenant:
        return "SharedIrteTableCrossTenant";
    case IssueCode::SharedIrteTableDisjointTargets:
        return "SharedIrteTableDisjointTargets";
    case IssueCode::AliasRangeInvalid:
        return "AliasRangeInvalid";
    case IssueCode::AliasSharedDteCrossTenant:
        return "AliasSharedDteCrossTenant";
    case IssueCode::SharedDteCrossTenant:
        return "SharedDteCrossTenant";
    case IssueCode::CrossTenantDomainConflict:
        return "CrossTenantDomainConflict";
    case IssueCode::IvmdRangeInvalid:
        return "IvmdRangeInvalid";
    case IssueCode::IvmdOverflow:
        return "IvmdOverflow";
    case IssueCode::IvmdProtectedOverlap:
        return "IvmdProtectedOverlap";
    case IssueCode::IvmdIdentityMappingMissing:
        return "IvmdIdentityMappingMissing";
    case IssueCode::IvmdNoDevice:
        return "IvmdNoDevice";
    }
    return "Unknown";
}

const char* to_string(Severity severity) noexcept
{
    switch (severity) {
    case Severity::Warning:
        return "warning";
    case Severity::Error:
        return "error";
    }
    return "unknown";
}

bool Dte::from_bytes(const std::uint8_t* bytes, Dte& output) noexcept
{
    if (bytes == nullptr) {
        return false;
    }
    for (std::size_t index = 0U; index < output.words.size(); ++index) {
        output.words[index] =
            load_le64(bytes + index * sizeof(std::uint64_t));
    }
    return true;
}

DteFields decode_dte_fields(const Dte& dte) noexcept
{
    DteFields fields;
    const std::uint64_t word0 = dte.words[0];
    const std::uint64_t word1 = dte.words[1];
    const std::uint64_t word2 = dte.words[2];

    fields.valid = (word0 & kBit0) != 0U;
    fields.translation_valid = (word0 & kBit1) != 0U;
    fields.had = (word0 & kDteHadMask) != 0U;
    fields.mode = static_cast<std::uint8_t>((word0 & kDteModeMask) >> 9U);
    fields.page_table_root = word0 & kDteRootMask;
    fields.gio_valid = (word0 & (1ULL << 54U)) != 0U;
    fields.guest_translation_valid = (word0 & (1ULL << 55U)) != 0U;
    fields.glx = static_cast<std::uint8_t>((word0 >> 56U) & 0x3U);
    fields.read_allowed = (word0 & kDteIr) != 0U;
    fields.write_allowed = (word0 & kDteIw) != 0U;
    fields.domain_id = static_cast<std::uint16_t>(word1 & 0xFFFFULL);
    fields.interrupt_remap_enabled = (word2 & kBit0) != 0U;
    fields.interrupt_table_length =
        static_cast<std::uint8_t>((word2 >> 1U) & 0xFU);
    fields.interrupt_table_base = word2 & kIrTableBaseMask;
    fields.interrupt_control =
        static_cast<std::uint8_t>((word2 >> 60U) & 0x3U);
    return fields;
}

bool decode_huge_page(std::uint64_t pte, std::uint64_t& page_size,
                      std::uint64_t& page_base) noexcept
{
    if (((pte & kPteNextLevelMask) >> 9U) != 7U) {
        return false;
    }
    std::uint64_t marker = pte | (kPageSize - 1ULL);
    unsigned int size_bits = 0U;
    while (size_bits < 64U &&
           (marker & (1ULL << size_bits)) != 0U) {
        ++size_bits;
    }
    if (size_bits >= 52U) {
        return false;
    }
    page_size = 1ULL << (size_bits + 1U);
    const std::uint64_t page_mask = page_size - 1ULL;
    page_base = (pte & kPteAddressMask) & ~page_mask;
    return true;
}

DeviceId resolve_dte_device_id(DeviceId device_id,
                               const std::vector<AliasRange>& aliases) noexcept
{
    for (const AliasRange& alias : aliases) {
        if (device_id >= alias.first_device_id &&
            device_id <= alias.last_device_id) {
            return alias.alias_device_id;
        }
    }
    return device_id;
}

bool ranges_overlap(std::uint64_t first_base, std::uint64_t first_length,
                    std::uint64_t second_base,
                    std::uint64_t second_length) noexcept
{
    if (first_length == 0U || second_length == 0U) {
        return false;
    }
    if (interval_add_overflows(first_base, first_length) ||
        interval_add_overflows(second_base, second_length)) {
        return true;
    }
    const std::uint64_t first_last = first_base + first_length - 1ULL;
    const std::uint64_t second_last = second_base + second_length - 1ULL;
    return first_base <= second_last && second_base <= first_last;
}

bool interval_add_overflows(std::uint64_t base,
                            std::uint64_t length) noexcept
{
    if (length == 0U) {
        return false;
    }
    return base > kMaxU64 - length;
}

bool ValidationReport::ok() const noexcept
{
    return error_count() == 0U;
}

std::size_t ValidationReport::error_count() const noexcept
{
    std::size_t count = 0U;
    for (const Issue& issue : issues) {
        if (issue.is_error()) {
            ++count;
        }
    }
    return count;
}

const Issue* ValidationReport::first_error() const noexcept
{
    for (const Issue& issue : issues) {
        if (issue.is_error()) {
            return &issue;
        }
    }
    return nullptr;
}

bool Irte::remap_enabled() const noexcept
{
    return (words[0] & kBit0) != 0U;
}

bool Irte::from_bytes(const std::uint8_t* bytes, Irte& output) noexcept
{
    if (bytes == nullptr) {
        return false;
    }
    output.words[0] = load_le64(bytes);
    output.words[1] = load_le64(bytes + sizeof(std::uint64_t));
    return true;
}

bool Irte::no_fault() const noexcept
{
    return (words[0] & kBit1) != 0U;
}

std::uint8_t Irte::delivery_mode() const noexcept
{
    return static_cast<std::uint8_t>((words[0] >> 2U) & 0x7U);
}

bool Irte::request_eoi() const noexcept
{
    return (words[0] & (1ULL << 5U)) != 0U;
}

bool Irte::logical_destination() const noexcept
{
    return (words[0] & (1ULL << 6U)) != 0U;
}

bool Irte::guest_mode() const noexcept
{
    return (words[0] & (1ULL << 7U)) != 0U;
}

std::uint32_t Irte::destination_apic_id() const noexcept
{
    const std::uint32_t low =
        static_cast<std::uint32_t>((words[0] >> 8U) & 0xFFFFFFU);
    const std::uint32_t high =
        static_cast<std::uint32_t>((words[1] >> 56U) & 0xFFU);
    return low | (high << 24U);
}

std::uint8_t Irte::vector() const noexcept
{
    return static_cast<std::uint8_t>(words[1] & 0xFFU);
}

ValidationReport validate(const ValidationConfig& config,
                          const PhysicalReadCallback& read_physical)
{
    Validator validator(config, read_physical);
    return validator.run();
}

ValidationReport validate(const ValidationConfig& config,
                          const PhysicalMemory& memory)
{
    const PhysicalReadCallback callback =
        [&memory](std::uint64_t physical_address, void* destination,
                  std::size_t length) {
            return memory.read(physical_address, destination, length);
        };
    return validate(config, callback);
}

}
