#include "radix_audit/auditor.hpp"

#include "radix_audit/endian.hpp"

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace radix_audit {

using namespace ppc_radix;

namespace {

void addFinding(Report& report, Severity severity, FindingCode code,
                std::string message, uint64_t lpid, uint32_t pid = 0,
                uint32_t depth = 0, uint64_t table_base = 0,
                uint64_t entry_address = 0, uint64_t raw_entry = 0) {
    Finding finding{severity,
                     code,
                     std::move(message),
                     lpid,
                     pid,
                     depth,
                     table_base,
                     entry_address,
                     raw_entry,
                     0,
                     0,
                     0};
    report.push_back(std::move(finding));
}

uint64_t directoryAlignment(uint8_t nls) {
    return UINT64_C(1) << (static_cast<uint32_t>(nls) + 3U);
}

uint64_t tableEntryCount(uint8_t nls) {
    return UINT64_C(1) << static_cast<uint32_t>(nls);
}

bool validateRootGeometry(const RootDescriptor& root, const AuditConfig& config,
                          const PhysicalWhitelist& whitelist, Report& report,
                          uint64_t lpid, uint32_t pid) {
    bool valid = true;

    if (root.address_bits < RTS_ADDRESS_BASE || root.address_bits > 62) {
        addFinding(report, Severity::Error, FindingCode::RtsEncodingInvalid,
                   "RTS decoded address width is outside 31..62 bits", lpid,
                   pid, 0, root.root_address, 0, root.raw);
        valid = false;
    }

    if (root.rpds < 5) {
        addFinding(report, Severity::Error, FindingCode::RpdsInvalid,
                   "RPDS root directory size is smaller than 5", lpid, pid, 0,
                   root.root_address, 0, root.raw);
        report.back().actual = root.rpds;
        valid = false;
    } else if (root.address_bits != 0 && root.rpds > root.address_bits) {
        addFinding(report, Severity::Error,
                   FindingCode::DirectoryNlsExceedsAddressBits,
                   "RPDS exceeds the remaining Radix address width", lpid, pid,
                   0, root.root_address, 0, root.raw);
        report.back().expected = root.address_bits;
        report.back().actual = root.rpds;
        valid = false;
    }

    if (root.rpds >= 5) {
        const uint64_t alignment = directoryAlignment(root.rpds);
        if ((root.root_address & (alignment - 1)) != 0) {
            addFinding(report, Severity::Error,
                       FindingCode::RootPointerMisaligned,
                       "root table base is not aligned to 2^(RPDS+3)", lpid,
                       pid, 0, root.root_address, 0, root.raw);
            report.back().expected = alignment;
            valid = false;
        }

        const uint64_t table_bytes = tableEntryCount(root.rpds) * 8U;
        if (config.enforce_whitelist &&
            !whitelist.allows(root.root_address, table_bytes)) {
            addFinding(report, Severity::Error,
                       FindingCode::RootPointerOutOfWhitelist,
                       "root table range is not granted to this LPID", lpid, pid,
                       0, root.root_address, 0, root.raw);
            report.back().expected = table_bytes;
            valid = false;
        }
    }

    return valid;
}

struct DirectoryCheck {
    bool follow = false;
    uint8_t nls = 0;
    uint64_t base = 0;
};

DirectoryCheck checkDirectoryEntry(
    uint64_t raw, uint32_t depth, uint32_t consumed_bits,
    uint32_t address_bits, const AuditConfig& config,
    const PhysicalWhitelist& whitelist, Report& report, uint64_t lpid,
    uint32_t pid, const std::unordered_set<uint64_t>& active_bases) {
    DirectoryCheck result;
    result.nls = static_cast<uint8_t>(raw & PDE_NLS_MASK);
    result.base = raw & PDE_NLB_MASK;

    bool geometry_valid = true;

    if (config.reject_reserved_sw && (raw & PTE_SW0) != 0) {
        addFinding(report, Severity::Error, FindingCode::ReservedSwBitsSet,
                   "directory entry sets reserved SW0 bit", lpid, pid, depth,
                   result.base, 0, raw);
    }

    if (result.nls < 5) {
        addFinding(report, Severity::Error,
                   FindingCode::DirectoryNlsTooSmall,
                   "directory NLS is smaller than 5", lpid, pid, depth,
                   result.base, 0, raw);
        report.back().actual = result.nls;
        geometry_valid = false;
    }

    const uint32_t remaining_bits =
        address_bits >= consumed_bits ? address_bits - consumed_bits : 0;
    if (result.nls > remaining_bits) {
        addFinding(report, Severity::Error,
                   FindingCode::DirectoryNlsExceedsAddressBits,
                   "directory NLS exceeds remaining untranslated address bits",
                   lpid, pid, depth, result.base, 0, raw);
        report.back().expected = remaining_bits;
        report.back().actual = result.nls;
        geometry_valid = false;
    }

    const uint64_t alignment = directoryAlignment(result.nls);
    if ((result.base & (alignment - 1)) != 0) {
        addFinding(report, Severity::Error,
                   FindingCode::DirectoryPointerMisaligned,
                   "next directory base is not aligned to 2^(NLS+3)", lpid,
                   pid, depth, result.base, 0, raw);
        report.back().expected = alignment;
        geometry_valid = false;
    }

    const uint64_t table_bytes = tableEntryCount(result.nls) * 8U;
    if (config.enforce_whitelist &&
        !whitelist.allows(result.base, table_bytes)) {
        addFinding(report, Severity::Error,
                   FindingCode::DirectoryPointerOutOfWhitelist,
                   "next directory range is outside the LPID physical whitelist",
                   lpid, pid, depth, result.base, 0, raw);
        report.back().expected = table_bytes;
        geometry_valid = false;
    }

    if (active_bases.find(result.base) != active_bases.end()) {
        addFinding(report, Severity::Error, FindingCode::PointerCycle,
                   "directory pointer returns to an active table and forms a cycle",
                   lpid, pid, depth, result.base, 0, raw);
        geometry_valid = false;
    }

    if (depth + 1U >= config.max_tree_depth) {
        addFinding(report, Severity::Error, FindingCode::DepthLimitExceeded,
                   "Radix walk exceeds the configured four-level tree depth",
                   lpid, pid, depth, result.base, 0, raw);
        geometry_valid = false;
    }

    result.follow = geometry_valid;
    return result;
}

struct LeafCheck {
    uint32_t page_shift = 0;
    uint64_t page_size = 0;
    uint64_t physical_base = 0;
    bool readable = false;
    bool writable = false;
    bool executable = false;
    bool privileged = false;
};

LeafCheck checkLeafEntry(uint64_t raw, uint32_t depth, uint32_t consumed_bits,
                         uint32_t address_bits, const AuditConfig& config,
                         const PhysicalWhitelist& whitelist, Report& report,
                         uint64_t lpid, uint32_t pid,
                         uint64_t entry_address) {
    LeafCheck leaf;
    leaf.page_shift = address_bits - consumed_bits;

    if (config.enforce_generic_geometry &&
        (leaf.page_shift < 12U || leaf.page_shift > 57U)) {
        addFinding(report, Severity::Error, FindingCode::LeafPageSizeInvalid,
                   "leaf page shift is outside supported Radix page geometry",
                   lpid, pid, depth, 0, entry_address, raw);
        report.back().actual = leaf.page_shift;
    }

    if (leaf.page_shift < 64U) {
        leaf.page_size = UINT64_C(1) << leaf.page_shift;
    }

    const uint64_t rpn = raw & PTE_RPN_MASK;
    const uint64_t page_mask =
        leaf.page_size == 0 ? UINT64_MAX : leaf.page_size - 1;
    if (leaf.page_size == 0 || (rpn & page_mask) != 0) {
        addFinding(report, Severity::Error, FindingCode::LeafRpnMisaligned,
                   "RPN is not aligned to the leaf page-size mask", lpid, pid,
                   depth, rpn, entry_address, raw);
        report.back().expected = leaf.page_size;
        report.back().actual = rpn;
    }

    leaf.physical_base =
        leaf.page_size == 0 ? rpn : (rpn & ~page_mask);

    if (leaf.page_size != 0 &&
        leaf.physical_base > UINT64_MAX - (leaf.page_size - 1)) {
        addFinding(report, Severity::Error,
                   FindingCode::LeafPhysicalOverflow,
                   "RPN plus page size wraps the 64-bit physical address space",
                   lpid, pid, depth, leaf.physical_base, entry_address, raw);
    } else if (config.enforce_whitelist &&
               !whitelist.allows(leaf.physical_base, leaf.page_size)) {
        addFinding(report, Severity::Error,
                   FindingCode::LeafPhysicalOutOfWhitelist,
                   "leaf RPN/page range is outside the LPID physical whitelist",
                   lpid, pid, depth, leaf.physical_base, entry_address, raw);
        report.back().expected = leaf.page_size;
    }

    leaf.readable = (raw & (PTE_EAA_READ | PTE_EAA_RW)) != 0;
    leaf.writable = (raw & PTE_EAA_RW) != 0;
    leaf.executable = (raw & PTE_EAA_EXECUTE) != 0;
    leaf.privileged = (raw & PTE_EAA_PRIV) != 0;

    if (config.enforce_wx && leaf.writable && leaf.executable) {
        addFinding(report, Severity::Error, FindingCode::WriteExecuteConflict,
                   "leaf entry simultaneously grants write and execute (W^X)",
                   lpid, pid, depth, leaf.physical_base, entry_address, raw);
    }

    if (config.reject_reserved_sw &&
        (raw & (PTE_SW0 | PTE_SW1)) != 0) {
        addFinding(report, Severity::Error, FindingCode::ReservedSwBitsSet,
                   "leaf entry sets reserved SW bits", lpid, pid, depth,
                   leaf.physical_base, entry_address, raw);
    }

    return leaf;
}

class TreeScanner {
public:
    TreeScanner(const AuditConfig& config, const MemorySource& memory,
                const PhysicalWhitelist& whitelist, Report& report,
                uint64_t lpid, uint32_t pid)
        : config_(config),
          memory_(memory),
          whitelist_(whitelist),
          report_(report),
          lpid_(lpid),
          pid_(pid) {}

    void scanRoot(const RootDescriptor& root) {
        if (!validateRootGeometry(root, config_, whitelist_, report_, lpid_,
                                  pid_)) {
            return;
        }
        std::unordered_set<uint64_t> active_bases;
        scanTable(root.root_address, root.rpds, 0, root.rpds,
                  root.address_bits, active_bases);
    }

private:
    void scanTable(uint64_t base, uint8_t nls, uint32_t depth,
                   uint32_t consumed_bits, uint32_t address_bits,
                   std::unordered_set<uint64_t>& active_bases) {
        if (depth >= config_.max_tree_depth) {
            addFinding(report_, Severity::Error, FindingCode::DepthLimitExceeded,
                       "table depth exceeds configured Radix tree levels", lpid_,
                       pid_, depth, base);
            return;
        }

        const uint64_t entry_count = tableEntryCount(nls);
        if (entry_count > config_.max_table_entries) {
            addFinding(report_, Severity::Error, FindingCode::TableTooLarge,
                       "directory table exceeds the offline scan budget", lpid_,
                       pid_, depth, base);
            report_.back().actual = entry_count;
            return;
        }

        active_bases.insert(base);

        for (uint64_t index = 0; index < entry_count; ++index) {
            if (visited_entries_ >= config_.max_visited_entries) {
                addFinding(report_, Severity::Error, FindingCode::TableTooLarge,
                           "visited Radix entries exceed the offline scan budget",
                           lpid_, pid_, depth, base);
                break;
            }
            ++visited_entries_;

            const uint64_t entry_offset = index * 8U;
            if (base > UINT64_MAX - entry_offset) {
                addFinding(report_, Severity::Error, FindingCode::AddressWrap,
                           "directory entry address wraps 64-bit physical space",
                           lpid_, pid_, depth, base);
                break;
            }
            const uint64_t entry_address = base + entry_offset;

            uint8_t entry_bytes[8]{};
            if (!memory_.read(entry_address, entry_bytes, sizeof(entry_bytes))) {
                addFinding(report_, Severity::Error, FindingCode::EntryReadFailed,
                           "failed to read big-endian Radix table entry", lpid_,
                           pid_, depth, base, entry_address);
                continue;
            }

            const uint64_t raw = endian::load_be64(entry_bytes);
            if ((raw & PTE_VALID) == 0) {
                continue;
            }

            if ((raw & PTE_LEAF) == 0) {
                DirectoryCheck directory = checkDirectoryEntry(
                    raw, depth, consumed_bits, address_bits, config_,
                    whitelist_, report_, lpid_, pid_, active_bases);
                if (directory.follow) {
                    scanTable(directory.base, directory.nls, depth + 1,
                              consumed_bits + directory.nls, address_bits,
                              active_bases);
                }
            } else {
                checkLeafEntry(raw, depth, consumed_bits, address_bits, config_,
                               whitelist_, report_, lpid_, pid_,
                               entry_address);
            }
        }

        active_bases.erase(base);
    }

    const AuditConfig& config_;
    const MemorySource& memory_;
    const PhysicalWhitelist& whitelist_;
    Report& report_;
    uint64_t lpid_;
    uint32_t pid_;
    uint64_t visited_entries_ = 0;
};

bool loadPatbEntry(const AuditConfig& config, const MemorySource& memory,
                   uint64_t patb_base, uint64_t lpid, PatbEntry& entry,
                   Report& report) {
    if (lpid > UINT64_MAX / 16U || patb_base > UINT64_MAX - lpid * 16U) {
        addFinding(report, Severity::Error, FindingCode::AddressWrap,
                   "PATB LPID entry address wraps 64-bit physical space", lpid,
                   0);
        return false;
    }

    const uint64_t entry_address = patb_base + lpid * 16U;
    uint8_t bytes[16]{};
    if (!memory.read(entry_address, bytes, sizeof(bytes))) {
        addFinding(report, Severity::Error, FindingCode::PatbReadFailed,
                   "failed to read 16-byte PATB entry", lpid, 0, 0,
                   patb_base, entry_address);
        return false;
    }

    entry = parsePatbEntry(bytes, config.table_format);
    return true;
}

bool loadPrtbEntry(const AuditConfig& config, const MemorySource& memory,
                  const PatbEntry& patb, uint32_t pid, PrtbEntry& entry,
                  Report& report) {
    const uint64_t entry_offset = static_cast<uint64_t>(pid) * 16U;
    if (patb.prtb_base > UINT64_MAX - entry_offset) {
        addFinding(report, Severity::Error, FindingCode::AddressWrap,
                   "PRTB PID entry address wraps 64-bit physical space",
                   patb.root.hr, pid);
        return false;
    }

    const uint64_t entry_address = patb.prtb_base + entry_offset;
    uint8_t bytes[16]{};
    if (!memory.read(entry_address, bytes, sizeof(bytes))) {
        addFinding(report, Severity::Error, FindingCode::PrtbReadFailed,
                   "failed to read 16-byte PRTB entry", patb.prtb_base, pid,
                   0, patb.prtb_base, entry_address);
        return false;
    }

    entry = parsePrtbEntry(bytes, pid, config.table_format);
    return true;
}

void appendReport(Report& destination, Report source) {
    destination.insert(destination.end(),
                       std::make_move_iterator(source.begin()),
                       std::make_move_iterator(source.end()));
}

}  // namespace

RadixAuditor::RadixAuditor(AuditConfig config) : config_(std::move(config)) {}

Report RadixAuditor::auditRootDescriptor(
    const RootDescriptor& root, uint64_t lpid, uint32_t pid,
    const MemorySource& memory, const PhysicalWhitelist& whitelist) const {
    Report report;
    TreeScanner scanner(config_, memory, whitelist, report, lpid, pid);
    scanner.scanRoot(root);
    return report;
}

Report RadixAuditor::auditPatbEntry(
    uint64_t lpid, const PatbEntry& patb, const MemorySource& memory,
    const PhysicalWhitelist& whitelist) const {
    Report report;

    if (config_.require_hr && patb.root.hr == 0) {
        addFinding(report, Severity::Error, FindingCode::PatbFieldInvalid,
                   "PATB DW0 HR flag is not set for Radix partition", lpid);
    }

    const uint64_t defined_dw1_bits =
        PATE1_PRTB_MASK | PATE1_PRTS_MASK | PATE1_GR;
    if ((patb.dw1 & ~defined_dw1_bits) != 0) {
        addFinding(report, Severity::Error, FindingCode::PatbFieldInvalid,
                   "PATB DW1 contains undefined/reserved bits", lpid, 0, 0,
                   patb.prtb_base, 0, patb.dw1);
    }

    if (patb.prts > PRTS_MAX_ENCODING || patb.prtb_size == 0) {
        addFinding(report, Severity::Error, FindingCode::PrtsEncodingInvalid,
                   "PRTS encoding is outside the architected 0..24 range", lpid,
                   0, 0, patb.prtb_base, 0, patb.dw1);
        report.back().actual = patb.prts;
    } else if (config_.enforce_whitelist &&
               !whitelist.allows(patb.prtb_base, patb.prtb_size)) {
        addFinding(report, Severity::Error,
                   FindingCode::PrtbPointerOutOfWhitelist,
                   "PRTB range is outside the LPID granted physical memory",
                   lpid, 0, 0, patb.prtb_base, 0, patb.dw1);
        report.back().expected = patb.prtb_size;
    }

    TreeScanner scanner(config_, memory, whitelist, report, lpid, 0);
    scanner.scanRoot(patb.root);
    return report;
}

Report RadixAuditor::auditPrtbEntry(
    uint64_t lpid, uint32_t pid, const PrtbEntry& prtb,
    const MemorySource& memory, const PhysicalWhitelist& whitelist) const {
    Report report;

    if (config_.reject_prtb_second_dword && prtb.dw1 != 0) {
        addFinding(report, Severity::Warning,
                   FindingCode::PrtbSecondDwordReserved,
                   "PRTB entry second doubleword is nonzero", lpid, pid, 0,
                   prtb.root.root_address, 0, prtb.dw1);
    }

    TreeScanner scanner(config_, memory, whitelist, report, lpid, pid);
    scanner.scanRoot(prtb.root);
    return report;
}

Report RadixAuditor::auditPid(uint64_t lpid, uint64_t patb_base, uint32_t pid,
                             const MemorySource& memory,
                             const PhysicalWhitelist& whitelist) const {
    Report report;
    PatbEntry patb;
    if (!loadPatbEntry(config_, memory, patb_base, lpid, patb, report)) {
        return report;
    }

    appendReport(report, auditPatbEntry(lpid, patb, memory, whitelist));

    if (patb.prts > PRTS_MAX_ENCODING || patb.prtb_size == 0) {
        return report;
    }

    const uint64_t entry_count = prtbEntryCount(patb.prts);
    if (static_cast<uint64_t>(pid) >= entry_count) {
        addFinding(report, Severity::Error, FindingCode::PidOutsidePrtb,
                   "PID index is outside the encoded PRTB table size", lpid,
                   pid, 0, patb.prtb_base);
        report.back().expected = entry_count;
        report.back().actual = pid;
        return report;
    }

    if (config_.enforce_whitelist &&
        !whitelist.allows(patb.prtb_base, patb.prtb_size)) {
        return report;
    }

    PrtbEntry prtb;
    if (!loadPrtbEntry(config_, memory, patb, pid, prtb, report)) {
        return report;
    }

    appendReport(report, auditPrtbEntry(lpid, pid, prtb, memory, whitelist));
    return report;
}

Report RadixAuditor::auditPartition(
    uint64_t lpid, uint64_t patb_base, const MemorySource& memory,
    const PhysicalWhitelist& whitelist) const {
    Report report;
    PatbEntry patb;
    if (!loadPatbEntry(config_, memory, patb_base, lpid, patb, report)) {
        return report;
    }

    appendReport(report, auditPatbEntry(lpid, patb, memory, whitelist));

    if (patb.prts > PRTS_MAX_ENCODING || patb.prtb_size == 0) {
        return report;
    }

    const uint64_t entry_count = prtbEntryCount(patb.prts);
    const uint64_t scan_count =
        std::min(entry_count, static_cast<uint64_t>(config_.max_prtb_entries_scan));
    if (entry_count > scan_count) {
        addFinding(report, Severity::Error, FindingCode::TableTooLarge,
                   "PRTB PID scan was truncated by the configured budget",
                   lpid);
        report.back().expected = entry_count;
        report.back().actual = scan_count;
    }

    for (uint64_t pid = 0; pid < scan_count; ++pid) {
        PrtbEntry prtb;
        if (!loadPrtbEntry(config_, memory, patb,
                           static_cast<uint32_t>(pid), prtb, report)) {
            continue;
        }
        if (prtb.dw0 == 0) {
            continue;
        }
        appendReport(report,
                     auditPrtbEntry(lpid, static_cast<uint32_t>(pid), prtb,
                                    memory, whitelist));
    }

    return report;
}

TranslationResult RadixAuditor::translatePid(
    uint64_t lpid, uint64_t patb_base, uint32_t pid,
    uint64_t virtual_address, const MemorySource& memory,
    const PhysicalWhitelist& whitelist) const {
    TranslationResult result;
    result.virtual_address = virtual_address;

    PatbEntry patb;
    Report load_report;
    if (!loadPatbEntry(config_, memory, patb_base, lpid, patb, load_report)) {
        result.status = TranslationStatus::InvalidConfiguration;
        appendReport(result.findings, std::move(load_report));
        return result;
    }

    appendReport(result.findings,
                 auditPatbEntry(lpid, patb, memory, whitelist));

    if (patb.prts > PRTS_MAX_ENCODING || patb.prtb_size == 0) {
        result.status = TranslationStatus::InvalidConfiguration;
        return result;
    }

    if (static_cast<uint64_t>(pid) >= prtbEntryCount(patb.prts)) {
        addFinding(result.findings, Severity::Error, FindingCode::PidOutsidePrtb,
                   "PID index is outside the encoded PRTB table size", lpid, pid);
        result.status = TranslationStatus::InvalidConfiguration;
        return result;
    }

    PrtbEntry prtb;
    Report prtb_load_report;
    if (!loadPrtbEntry(config_, memory, patb, pid, prtb, prtb_load_report)) {
        result.status = TranslationStatus::InvalidConfiguration;
        appendReport(result.findings, std::move(prtb_load_report));
        return result;
    }

    TranslationResult translated = translateRoot(
        prtb.root, virtual_address, memory, whitelist, lpid, pid);
    result.steps = std::move(translated.steps);
    result.physical_address = translated.physical_address;
    result.page_size = translated.page_size;
    result.page_shift = translated.page_shift;
    result.readable = translated.readable;
    result.writable = translated.writable;
    result.executable = translated.executable;
    result.privileged = translated.privileged;
    result.status = translated.status;
    appendReport(result.findings, std::move(translated.findings));

    if (hasErrors(result.findings)) {
        result.status = TranslationStatus::InvalidConfiguration;
    }
    return result;
}

TranslationResult RadixAuditor::translateRoot(
    const RootDescriptor& root, uint64_t virtual_address,
    const MemorySource& memory, const PhysicalWhitelist& whitelist,
    uint64_t lpid, uint32_t pid) const {
    TranslationResult result;
    result.virtual_address = virtual_address;

    if (!validateRootGeometry(root, config_, whitelist, result.findings, lpid,
                              pid)) {
        result.status = TranslationStatus::InvalidConfiguration;
        return result;
    }

    std::unordered_set<uint64_t> active_bases;
    uint8_t nls = root.rpds;
    uint64_t table_base = root.root_address;
    uint32_t consumed_bits = 0;

    for (uint32_t depth = 0; depth < config_.max_tree_depth; ++depth) {
        active_bases.insert(table_base);
        consumed_bits += nls;

        if (nls < 5 || nls > root.address_bits) {
            addFinding(result.findings, Severity::Error,
                       FindingCode::DirectoryNlsExceedsAddressBits,
                       "current Radix table NLS is invalid", lpid, pid, depth,
                       table_base);
            result.status = TranslationStatus::InvalidConfiguration;
            return result;
        }

        const uint32_t shift = root.address_bits - nls;
        const uint64_t index_mask = tableEntryCount(nls) - 1U;
        const uint64_t index = (virtual_address >> shift) & index_mask;
        const uint64_t entry_offset = index * 8U;

        if (table_base > UINT64_MAX - entry_offset) {
            addFinding(result.findings, Severity::Error,
                       FindingCode::AddressWrap,
                       "translated entry address wraps 64-bit physical space",
                       lpid, pid, depth, table_base);
            result.status = TranslationStatus::InvalidConfiguration;
            return result;
        }

        const uint64_t entry_address = table_base + entry_offset;
        uint8_t entry_bytes[8]{};
        if (!memory.read(entry_address, entry_bytes, sizeof(entry_bytes))) {
            addFinding(result.findings, Severity::Error,
                       FindingCode::EntryReadFailed,
                       "failed to read translated Radix entry", lpid, pid, depth,
                       table_base, entry_address);
            result.status = TranslationStatus::InvalidConfiguration;
            return result;
        }

        const uint64_t raw = endian::load_be64(entry_bytes);
        result.steps.push_back(TranslationStep{
            depth, table_base, index, entry_address, raw, nls});

        if ((raw & PTE_VALID) == 0) {
            result.status = TranslationStatus::NotMapped;
            return result;
        }

        if ((raw & PTE_LEAF) != 0) {
            LeafCheck leaf = checkLeafEntry(
                raw, depth, consumed_bits, root.address_bits, config_,
                whitelist, result.findings, lpid, pid, entry_address);
            result.page_shift = leaf.page_shift;
            result.page_size = leaf.page_size;
            result.readable = leaf.readable;
            result.writable = leaf.writable;
            result.executable = leaf.executable;
            result.privileged = leaf.privileged;
            result.physical_address =
                leaf.physical_base | (virtual_address & (leaf.page_size - 1));
            result.status = hasErrors(result.findings)
                                ? TranslationStatus::InvalidConfiguration
                                : TranslationStatus::Translated;
            return result;
        }

        DirectoryCheck directory = checkDirectoryEntry(
            raw, depth, consumed_bits, root.address_bits, config_, whitelist,
            result.findings, lpid, pid, active_bases);
        if (!directory.follow) {
            result.status = TranslationStatus::InvalidConfiguration;
            return result;
        }

        nls = directory.nls;
        table_base = directory.base;
    }

    addFinding(result.findings, Severity::Error, FindingCode::DepthLimitExceeded,
               "translation did not reach a leaf within four Radix levels", lpid,
               pid, config_.max_tree_depth);
    result.status = TranslationStatus::InvalidConfiguration;
    return result;
}

}  // namespace radix_audit
