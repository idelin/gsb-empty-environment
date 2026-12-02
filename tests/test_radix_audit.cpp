#include "radix_audit/radix_audit.hpp"

#include <cstdint>
#include <iostream>
#include <string>

using namespace radix_audit;
using namespace radix_audit::ppc_radix;

namespace {

int g_failures = 0;

void checkCondition(bool condition, const char* expression, const char* file,
                    int line) {
    if (!condition) {
        ++g_failures;
        std::cerr << "CHECK failed: " << expression << " at " << file << ":"
                  << line << '\n';
    }
}

#define CHECK(condition) \
    checkCondition(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

bool reportContains(const Report& report, FindingCode code) {
    for (const Finding& finding : report) {
        if (finding.code == code) {
            return true;
        }
    }
    return false;
}

void printReport(const Report& report) {
    for (const Finding& finding : report) {
        std::cerr << "  [" << severityName(finding.severity) << "] "
                  << findingCodeName(finding.code) << ": " << finding.message
                  << '\n';
    }
}

constexpr uint64_t kPatbBase = UINT64_C(0x00010000);
constexpr uint64_t kPrtbBase = UINT64_C(0x00020000);
constexpr uint64_t kRootTable = UINT64_C(0x10000000);
constexpr uint64_t kLevel1Table = UINT64_C(0x20000000);
constexpr uint64_t kLevel2Table = UINT64_C(0x30000000);
constexpr uint64_t kLevel3Table = UINT64_C(0x40000000);
constexpr uint64_t kTargetPage = UINT64_C(0x50000000);
constexpr uint64_t kGuestMemorySize = UINT64_C(0x80000000);
constexpr uint64_t kLegalVa = UINT64_C(0x0000000000000ABC);
constexpr uint32_t kLpid = 7;
constexpr uint32_t kPid = 42;

uint64_t patbEntryAddress(uint32_t lpid) {
    return kPatbBase + static_cast<uint64_t>(lpid) * 16U;
}

uint64_t prtbEntryAddress(uint32_t pid) {
    return kPrtbBase + static_cast<uint64_t>(pid) * 16U;
}

void writeDirectoryEntry(MemorySnapshot& memory, uint64_t table_base,
                         uint64_t index, uint64_t child_base, uint8_t nls) {
    const uint64_t raw =
        PTE_VALID | (child_base & PDE_NLB_MASK) | static_cast<uint64_t>(nls);
    CHECK(memory.writeBe64(table_base + index * 8U, raw));
}

void writeLeafEntry(MemorySnapshot& memory, uint64_t table_base,
                    uint64_t index, uint64_t rpn, bool writable,
                    bool executable, uint64_t extra_bits = 0) {
    uint64_t raw = PTE_VALID | PTE_LEAF | (rpn & PTE_RPN_MASK) | extra_bits;
    if (writable) {
        raw |= PTE_EAA_RW;
    }
    if (executable) {
        raw |= PTE_EAA_EXECUTE;
    }
    CHECK(memory.writeBe64(table_base + index * 8U, raw));
}

PhysicalWhitelist guestWhitelist() {
    return PhysicalWhitelist({PhysicalRange{0, kGuestMemorySize, "guest-ram"}});
}

uint64_t encodeRootDw0ForFormat(uint64_t root_address, bool hr,
                                 PatbFormat format) {
    if (format == PatbFormat::Compact44) {
        return encodeCompact44RootDw0(root_address, 21, 13, hr);
    }
    return encodePowerIsaRootDw0(root_address, 13, 52, hr);
}

void buildLegalSnapshot(MemorySnapshot& memory,
                         PatbFormat format = PatbFormat::PowerIsa30Packed) {
    memory.addZeroRegion(kPatbBase, 0x1000);
    memory.addZeroRegion(kPrtbBase, 0x1000);
    memory.addZeroRegion(kRootTable, 1U << 16);
    memory.addZeroRegion(kLevel1Table, 1U << 12);
    memory.addZeroRegion(kLevel2Table, 1U << 12);
    memory.addZeroRegion(kLevel3Table, 1U << 12);
    memory.addZeroRegion(kTargetPage, 1U << 12);

    const uint64_t patb_dw0 =
        encodeRootDw0ForFormat(kRootTable, true, format);
    const uint64_t patb_dw1 = encodePatbDw1(kPrtbBase, 0, true);
    CHECK(memory.writeBe64(patbEntryAddress(kLpid), patb_dw0));
    CHECK(memory.writeBe64(patbEntryAddress(kLpid) + 8U, patb_dw1));

    const uint64_t prtb_dw0 =
        encodeRootDw0ForFormat(kRootTable, false, format);
    CHECK(memory.writeBe64(prtbEntryAddress(kPid), prtb_dw0));
    CHECK(memory.writeBe64(prtbEntryAddress(kPid) + 8U, 0));

    writeDirectoryEntry(memory, kRootTable, 0, kLevel1Table, 9);
    writeDirectoryEntry(memory, kLevel1Table, 0, kLevel2Table, 9);
    writeDirectoryEntry(memory, kLevel2Table, 0, kLevel3Table, 9);
    writeLeafEntry(memory, kLevel3Table, 0, kTargetPage, true, false);
}

void testEndianAndPatbPrtbDecoding() {
    std::array<uint8_t, 16> patb_bytes{};
    const uint64_t patb_dw0 =
        encodePowerIsaRootDw0(kRootTable, 13, 52, true);
    const uint64_t patb_dw1 = encodePatbDw1(kPrtbBase, 0, true);
    endian::store_be64(patb_bytes.data(), patb_dw0);
    endian::store_be64(patb_bytes.data() + 8, patb_dw1);

    const PatbEntry patb = parsePatbEntry(patb_bytes);
    CHECK(patb.dw0 == patb_dw0);
    CHECK(patb.dw1 == patb_dw1);
    CHECK(patb.root.hr == 1);
    CHECK(patb.root.rts_code == 21);
    CHECK(patb.root.address_bits == 52);
    CHECK(patb.root.rpds == 13);
    CHECK(patb.root.root_address == kRootTable);
    CHECK(patb.prtb_base == kPrtbBase);
    CHECK(patb.prts == 0);
    CHECK(patb.prtb_size == 4096);
    CHECK(prtbEntryCount(patb.prts) == 256);
    CHECK(patb.guest_radix);

    std::array<uint8_t, 16> prtb_bytes{};
    const uint64_t prtb_dw0 =
        encodePowerIsaRootDw0(kRootTable, 13, 52, false);
    endian::store_be64(prtb_bytes.data(), prtb_dw0);
    endian::store_be64(prtb_bytes.data() + 8, 0);
    const PrtbEntry prtb = parsePrtbEntry(prtb_bytes, kPid);
    CHECK(prtb.pid == kPid);
    CHECK(prtb.root.address_bits == 52);
    CHECK(prtb.root.rpds == 13);
    CHECK(prtb.root.root_address == kRootTable);

    std::array<uint8_t, 16> compact_bytes{};
    const uint64_t compact_dw0 =
        encodeCompact44RootDw0(kRootTable, 21, 13, true);
    endian::store_be64(compact_bytes.data(), compact_dw0);
    const PatbEntry compact =
        parsePatbEntry(compact_bytes, PatbFormat::Compact44);
    CHECK(compact.root.format == PatbFormat::Compact44);
    CHECK(compact.root.hr == 1);
    CHECK(compact.root.rts_code == 21);
    CHECK(compact.root.address_bits == 52);
    CHECK(compact.root.rpds == 13);
    CHECK(compact.root.root_address == kRootTable);
}

void testLegalFourLevelTranslation() {
    MemorySnapshot memory;
    buildLegalSnapshot(memory);
    const PhysicalWhitelist whitelist = guestWhitelist();
    RadixAuditor auditor;

    const TranslationResult translation =
        auditor.translatePid(kLpid, kPatbBase, kPid, kLegalVa, memory,
                             whitelist);
    if (translation.status != TranslationStatus::Translated) {
        std::cerr << "Legal translation failed:\n";
        printReport(translation.findings);
    }
    CHECK(translation.status == TranslationStatus::Translated);
    CHECK(translation.page_shift == 12);
    CHECK(translation.page_size == 4096);
    CHECK(translation.physical_address == kTargetPage + 0xABCU);
    CHECK(translation.writable);
    CHECK(!translation.executable);
    CHECK(translation.steps.size() == 4U);
    CHECK(translation.steps[0].level == 0);
    CHECK(translation.steps[3].raw_entry & PTE_LEAF);
    CHECK(!hasErrors(translation.findings));

    const Report pid_report =
        auditor.auditPid(kLpid, kPatbBase, kPid, memory, whitelist);
    if (hasErrors(pid_report)) {
        std::cerr << "auditPid reported errors:\n";
        printReport(pid_report);
    }
    CHECK(!hasErrors(pid_report));

    const Report partition_report =
        auditor.auditPartition(kLpid, kPatbBase, memory, whitelist);
    if (hasErrors(partition_report)) {
        std::cerr << "auditPartition reported errors:\n";
        printReport(partition_report);
    }
    CHECK(!hasErrors(partition_report));
}

void testCompact44LayoutEndToEnd() {
    MemorySnapshot memory;
    buildLegalSnapshot(memory, PatbFormat::Compact44);
    const PhysicalWhitelist whitelist = guestWhitelist();

    AuditConfig config;
    config.table_format = PatbFormat::Compact44;
    RadixAuditor auditor(config);

    const TranslationResult translation =
        auditor.translatePid(kLpid, kPatbBase, kPid, kLegalVa, memory,
                             whitelist);
    if (translation.status != TranslationStatus::Translated) {
        std::cerr << "Compact44 translation failed:\n";
        printReport(translation.findings);
    }
    CHECK(translation.status == TranslationStatus::Translated);
    CHECK(translation.physical_address == kTargetPage + 0xABCU);

    const Report report =
        auditor.auditPid(kLpid, kPatbBase, kPid, memory, whitelist);
    if (hasErrors(report)) {
        std::cerr << "Compact44 audit failed:\n";
        printReport(report);
    }
    CHECK(!hasErrors(report));
}

Report runNlsCase(uint8_t child_nls) {
    constexpr uint64_t root_base = UINT64_C(0x00100000);
    constexpr uint64_t child_base = UINT64_C(0x40000000);
    MemorySnapshot memory;
    memory.addZeroRegion(root_base, 256);

    const uint64_t raw =
        PTE_VALID | (child_base & PDE_NLB_MASK) | static_cast<uint64_t>(child_nls);
    CHECK(memory.writeBe64(root_base, raw));

    RootDescriptor root;
    root.format = PatbFormat::Compact44;
    root.address_bits = 31;
    root.rpds = 5;
    root.root_address = root_base;

    PhysicalWhitelist whitelist(
        {PhysicalRange{0, UINT64_C(1) << 36, "large-guest"}});
    RadixAuditor auditor;
    return auditor.auditRootDescriptor(root, 1, 0, memory, whitelist);
}

void testNlsBitWidthBounds() {
    const Report too_small = runNlsCase(4);
    CHECK(reportContains(too_small, FindingCode::DirectoryNlsTooSmall));
    CHECK(hasErrors(too_small));

    const Report too_large = runNlsCase(27);
    CHECK(reportContains(too_large,
                         FindingCode::DirectoryNlsExceedsAddressBits));
    CHECK(hasErrors(too_large));
}

void testUnalignedDirectoryPointer() {
    constexpr uint64_t root_base = UINT64_C(0x10000000);
    constexpr uint64_t bad_child_base = UINT64_C(0x20000100);
    MemorySnapshot memory;
    memory.addZeroRegion(root_base, 4096);

    const uint64_t raw = PTE_VALID |
                         (bad_child_base & PDE_NLB_MASK) |
                         static_cast<uint64_t>(9);
    CHECK(memory.writeBe64(root_base, raw));

    RootDescriptor root;
    root.address_bits = 52;
    root.rpds = 9;
    root.root_address = root_base;

    PhysicalWhitelist whitelist(
        {PhysicalRange{0, UINT64_C(1) << 32, "guest"}});
    RadixAuditor auditor;
    const Report report =
        auditor.auditRootDescriptor(root, 3, 0, memory, whitelist);
    CHECK(reportContains(report, FindingCode::DirectoryPointerMisaligned));
    CHECK(hasErrors(report));
}

void testCrossLpidPhysicalBoundary() {
    MemorySnapshot memory;
    buildLegalSnapshot(memory);
    writeLeafEntry(memory, kLevel3Table, 0, UINT64_C(0x100000000), true, false);

    const PhysicalWhitelist whitelist = guestWhitelist();
    RadixAuditor auditor;
    const TranslationResult translation =
        auditor.translatePid(kLpid, kPatbBase, kPid, kLegalVa, memory,
                             whitelist);
    CHECK(translation.status == TranslationStatus::InvalidConfiguration);
    CHECK(reportContains(translation.findings,
                         FindingCode::LeafPhysicalOutOfWhitelist));

    const Report pid_report =
        auditor.auditPid(kLpid, kPatbBase, kPid, memory, whitelist);
    CHECK(reportContains(pid_report,
                          FindingCode::LeafPhysicalOutOfWhitelist));

    MemorySnapshot host_prtb_memory;
    host_prtb_memory.addZeroRegion(kPatbBase, 0x1000);
    host_prtb_memory.addZeroRegion(0, 0x10000);
    const uint64_t host_patb_dw0 =
        encodePowerIsaRootDw0(0, 13, 52, true);
    const uint64_t host_patb_dw1 =
        encodePatbDw1(UINT64_C(0xF0000000), 0, true);
    CHECK(host_prtb_memory.writeBe64(patbEntryAddress(9), host_patb_dw0));
    CHECK(host_prtb_memory.writeBe64(patbEntryAddress(9) + 8U, host_patb_dw1));

    const Report host_prtb_report =
        auditor.auditPid(9, kPatbBase, 1, host_prtb_memory, whitelist);
    CHECK(reportContains(host_prtb_report,
                         FindingCode::PrtbPointerOutOfWhitelist));
}

void testPageTableCycle() {
    constexpr uint64_t cycle_a = UINT64_C(0x70000000);
    constexpr uint64_t cycle_b = UINT64_C(0x70000100);
    MemorySnapshot memory;
    memory.addZeroRegion(cycle_a, 256);
    memory.addZeroRegion(cycle_b, 256);
    writeDirectoryEntry(memory, cycle_a, 0, cycle_b, 5);
    writeDirectoryEntry(memory, cycle_b, 0, cycle_a, 5);

    RootDescriptor root;
    root.address_bits = 32;
    root.rpds = 5;
    root.root_address = cycle_a;

    PhysicalWhitelist whitelist(
        {PhysicalRange{cycle_a, 0x1000, "cycle-lpid-memory"}});
    RadixAuditor auditor;
    const Report report =
        auditor.auditRootDescriptor(root, 11, 0, memory, whitelist);
    if (!reportContains(report, FindingCode::PointerCycle)) {
        printReport(report);
    }
    CHECK(reportContains(report, FindingCode::PointerCycle));
    CHECK(hasErrors(report));
}

void testWxAndReservedSwSwitch() {
    constexpr uint64_t table_base = UINT64_C(0x10000000);
    MemorySnapshot memory;
    memory.addZeroRegion(table_base, 4096);

    const uint64_t wx_raw =
        PTE_VALID | PTE_LEAF | PTE_EAA_RW | PTE_EAA_EXECUTE;
    CHECK(memory.writeBe64(table_base, wx_raw));

    RootDescriptor root;
    root.address_bits = 52;
    root.rpds = 9;
    root.root_address = table_base;
    PhysicalWhitelist whitelist(
        {PhysicalRange{0, UINT64_C(1) << 44, "large-page"}});

    AuditConfig strict_config;
    RadixAuditor strict_auditor(strict_config);
    const Report strict_report =
        strict_auditor.auditRootDescriptor(root, 5, 0, memory, whitelist);
    CHECK(reportContains(strict_report, FindingCode::WriteExecuteConflict));

    AuditConfig relaxed_config = strict_config;
    relaxed_config.enforce_wx = false;
    RadixAuditor relaxed_auditor(relaxed_config);
    const Report relaxed_report =
        relaxed_auditor.auditRootDescriptor(root, 5, 0, memory, whitelist);
    CHECK(!hasErrors(relaxed_report));

    const uint64_t sw_raw =
        PTE_VALID | PTE_LEAF | PTE_EAA_READ | PTE_SW1;
    CHECK(memory.writeBe64(table_base, sw_raw));
    const Report sw_report =
        strict_auditor.auditRootDescriptor(root, 5, 0, memory, whitelist);
    CHECK(reportContains(sw_report, FindingCode::ReservedSwBitsSet));

    AuditConfig sw_allowed_config = strict_config;
    sw_allowed_config.reject_reserved_sw = false;
    RadixAuditor sw_allowed_auditor(sw_allowed_config);
    const Report sw_allowed_report =
        sw_allowed_auditor.auditRootDescriptor(root, 5, 0, memory, whitelist);
    CHECK(!hasErrors(sw_allowed_report));
}

void testTlbieCoverage() {
    tlbie::InvalidationTransaction covered;
    covered.partition_revocation = true;
    covered.affected.push_back(
        tlbie::AffectedRange{7, 42, false, {0x1000, 0x2FFF}, false});
    covered.affected.push_back(
        tlbie::AffectedRange{7, 43, false, {0x3000, 0x3FFF}, false});
    covered.operations.push_back(tlbie::TlbieOperation{
        7, 42, false, false, true, {0x1000, 0x1FFF}, false, 12});
    covered.operations.push_back(tlbie::TlbieOperation{
        7, 42, false, false, true, {0x2000, 0x2FFF}, false, 12});
    covered.operations.push_back(tlbie::TlbieOperation{
        7, 43, false, false, true, {0x3000, 0x3FFF}, false, 12});

    const tlbie::CoverageReport covered_report =
        tlbie::verifyCoverage(covered);
    if (!covered_report.covered) {
        printReport(covered_report.findings);
    }
    CHECK(covered_report.covered);
    CHECK(covered_report.gaps.empty());

    tlbie::InvalidationTransaction partition_wide;
    partition_wide.partition_revocation = true;
    partition_wide.affected.push_back(
        tlbie::AffectedRange{7, 0, true, {0, UINT64_MAX}, true});
    partition_wide.operations.push_back(tlbie::TlbieOperation{
        7, 0, false, true, true, {0, UINT64_MAX}, true, 12});
    const tlbie::CoverageReport wide_report =
        tlbie::verifyCoverage(partition_wide);
    CHECK(wide_report.covered);

    tlbie::InvalidationTransaction partial;
    partial.affected.push_back(
        tlbie::AffectedRange{7, 42, false, {0x1000, 0x3FFF}, false});
    partial.operations.push_back(tlbie::TlbieOperation{
        7, 42, false, false, true, {0x1000, 0x1FFF}, false, 12});
    const tlbie::CoverageReport partial_report =
        tlbie::verifyCoverage(partial);
    CHECK(!partial_report.covered);
    CHECK(reportContains(partial_report.findings,
                         FindingCode::TlbieCoverageGap));
    CHECK(partial_report.gaps.size() == 1U);
    CHECK(partial_report.gaps[0].missing.first == 0x2000);
    CHECK(partial_report.gaps[0].missing.last == 0x3FFF);

    tlbie::InvalidationTransaction wrong_context;
    wrong_context.affected.push_back(
        tlbie::AffectedRange{9, 1, false, {0x1000, 0x1FFF}, false});
    wrong_context.operations.push_back(tlbie::TlbieOperation{
        7, 1, false, false, true, {0x1000, 0x1FFF}, false, 12});
    const tlbie::CoverageReport context_report =
        tlbie::verifyCoverage(wrong_context);
    CHECK(!context_report.covered);
    CHECK(reportContains(context_report.findings,
                         FindingCode::TlbieMissingContext));

    tlbie::InvalidationTransaction local_only;
    local_only.partition_revocation = true;
    local_only.affected.push_back(
        tlbie::AffectedRange{7, 0, true, {0, UINT64_MAX}, true});
    local_only.operations.push_back(tlbie::TlbieOperation{
        7, 0, false, true, false, {0, UINT64_MAX}, true, 12});
    const tlbie::CoverageReport local_report =
        tlbie::verifyCoverage(local_only);
    CHECK(!local_report.covered);
    CHECK(reportContains(local_report.findings,
                         FindingCode::TlbieLocalInvalidation));
}

}  // namespace

int main() {
    testEndianAndPatbPrtbDecoding();
    testLegalFourLevelTranslation();
    testCompact44LayoutEndToEnd();
    testNlsBitWidthBounds();
    testUnalignedDirectoryPointer();
    testCrossLpidPhysicalBoundary();
    testPageTableCycle();
    testWxAndReservedSwSwitch();
    testTlbieCoverage();

    if (g_failures == 0) {
        std::cout << "All Radix audit tests passed\n";
        return 0;
    }
    std::cerr << g_failures << " Radix audit check(s) failed\n";
    return 1;
}
