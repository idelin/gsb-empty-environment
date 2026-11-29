// Self-contained unit tests for the APEI static security verifier.
#include <cstdio>
#include <string>
#include <vector>

#include "apei_audit/apei_audit.h"
#include "builders.hpp"

namespace {

using testbuild::Bytes;
using testbuild::EinjSpec;

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const std::string& name) {
    ++g_checks;
    if (condition) {
        std::printf("  [PASS] %s\n", name.c_str());
    } else {
        ++g_failures;
        std::printf("  [FAIL] %s\n", name.c_str());
    }
}

bool has(const apei::AuditResult& result, apei::FindingCode code) {
    return result.count(code) > 0;
}

apei::PlatformMap make_platform_map() {
    using apei::MemoryType;
    using apei::ProtectedKind;
    apei::PlatformMap map;
    map.memory = {
        {0x00000000ULL, 0x80000000ULL, MemoryType::Ram},
        {0x80000000ULL, 0x10000000ULL, MemoryType::Reserved},
        {0xC0000000ULL, 0x10000000ULL, MemoryType::AcpiNvs},
        {0xD0000000ULL, 0x08000000ULL, MemoryType::Reserved},
    };
    map.protected_regions = {
        {0xA0000000ULL, 0x00010000ULL, ProtectedKind::Smram, "SMRAM/TSEG"},
        {0xA1000000ULL, 0x00005000ULL, ProtectedKind::TpmCrb, "TPM CRB"},
        {0xA2000000ULL, 0x00001000ULL, ProtectedKind::SecureController,
         "Secure Controller MMIO"},
    };
    map.register_whitelist = {
        {apei::kGasSystemMemory, 0x80100000ULL, 0x1000ULL,
         "firmware error injection mailbox"},
        {apei::kGasSystemIo, 0x400ULL, 0x10ULL, "firmware debug IO port"},
    };
    return map;
}

constexpr std::uint64_t kBertRegion = 0xC1000000ULL;
constexpr std::uint32_t kBertLength = 0x1000U;
constexpr std::uint64_t kGhesRegion = 0xC2000000ULL;
constexpr std::uint32_t kGhesLength = 0x1000U;
constexpr std::uint64_t kGhesV2Region = 0xC3000000ULL;
constexpr std::uint32_t kGhesV2Length = 0x1000U;
constexpr std::uint64_t kWhitelistMailbox = 0x80100100ULL;

Bytes make_legal_bert() {
    return testbuild::make_bert(kBertLength, kBertRegion);
}

Bytes make_legal_hest() {
    return testbuild::make_hest_with_ghes(
        kGhesRegion, kGhesLength, kGhesV2Region, kGhesV2Length);
}

Bytes make_legal_einj() {
    std::vector<EinjSpec> entries = {
        {apei::kEinjActionBeginOperation, apei::kEinjReadRegister,
         apei::kGasSystemMemory, kWhitelistMailbox, 0},
        {apei::kEinjActionSetErrorType, apei::kEinjWriteRegisterValue,
         apei::kGasSystemMemory, kWhitelistMailbox,
         apei::kEinjErrProcessor},
        {apei::kEinjActionBeginOperation, apei::kEinjWriteRegister,
         apei::kGasSystemMemory, kWhitelistMailbox, 1},
    };
    return testbuild::make_einj(entries);
}

void test_legal_tables_pass() {
    std::printf("[test] legal BERT + HEST(GHES/GHESv2) + controlled EINJ\n");
    const apei::PlatformMap map = make_platform_map();
    const Bytes bert = make_legal_bert();
    const Bytes hest = make_legal_hest();
    const Bytes einj = make_legal_einj();

    check(apei::acpi_checksum(bert) == 0, "BERT checksum is valid");
    check(apei::acpi_checksum(hest) == 0, "HEST checksum is valid");
    check(apei::acpi_checksum(einj) == 0, "EINJ checksum is valid");

    check(apei::audit_bert(bert, map).ok(), "BERT audit passes");
    check(apei::audit_hest(hest, map).ok(), "HEST audit passes");
    check(apei::audit_einj(einj, map).ok(), "EINJ audit passes");

    apei::TableSet set;
    set.bert = bert;
    set.hest = hest;
    set.einj = einj;
    set.has_bert = set.has_hest = set.has_einj = true;
    const apei::AuditResult combined = apei::audit_apei(set, map);
    check(combined.ok(),
          "combined APEI audit passes with isolated NVS buffers");
}

void test_checksum_tampering() {
    std::printf("[test] byte tampering breaks the 8-bit checksum\n");
    const apei::PlatformMap map = make_platform_map();

    Bytes bert = make_legal_bert();
    bert[37] = static_cast<std::uint8_t>(bert[37] ^ 0xFFU);
    const apei::AuditResult bert_result = apei::audit_bert(bert, map);
    check(!bert_result.ok() &&
              has(bert_result, apei::FindingCode::ChecksumMismatch),
          "tampered BERT field triggers checksum mismatch");

    Bytes einj = make_legal_einj();
    einj.push_back(0xAB);
    const apei::AuditResult einj_result = apei::audit_einj(einj, map);
    check(has(einj_result, apei::FindingCode::ChecksumMismatch) &&
              has(einj_result, apei::FindingCode::HeaderLengthMismatch),
          "hidden trailing EINJ byte breaks checksum and length");
}

void test_einj_unauthorized_writes() {
    std::printf("[test] EINJ writes to RAM/SMRAM/hole are blocked\n");
    const apei::PlatformMap map = make_platform_map();

    std::vector<EinjSpec> ram_attack = {
        {apei::kEinjActionBeginOperation,
         apei::kEinjWriteRegisterValue, apei::kGasSystemMemory,
         0x100000ULL, 0xDEADBEEFULL},
    };
    const apei::AuditResult ram_result =
        apei::audit_einj(testbuild::make_einj(ram_attack), map);
    check(has(ram_result, apei::FindingCode::EinjWriteToRam),
          "WRITE_REGISTER_VALUE into E820_RAM is blocked");

    std::vector<EinjSpec> smram_attack = {
        {apei::kEinjActionBeginOperation, apei::kEinjWriteRegister,
         apei::kGasSystemMemory, 0xA0001000ULL, 1},
    };
    const apei::AuditResult smram_result =
        apei::audit_einj(testbuild::make_einj(smram_attack), map);
    check(has(smram_result, apei::FindingCode::EinjWriteToProtected),
          "WRITE_REGISTER into SMRAM is blocked");

    std::vector<EinjSpec> hole_attack = {
        {apei::kEinjActionBeginOperation, apei::kEinjWriteRegister,
         apei::kGasSystemMemory, 0xB0000000ULL, 1},
    };
    const apei::AuditResult hole_result =
        apei::audit_einj(testbuild::make_einj(hole_attack), map);
    check(has(hole_result, apei::FindingCode::EinjWriteToUnmapped),
          "write into an unmapped physical hole is blocked");
}

void test_einj_production_policy() {
    std::printf("[test] production no-injection policy blocks privileged EINJ\n");
    const apei::PlatformMap map = make_platform_map();

    std::vector<EinjSpec> privileged = {
        {apei::kEinjActionExecuteOperation, apei::kEinjWriteRegister,
         apei::kGasSystemMemory, kWhitelistMailbox, 1},
    };
    const Bytes privileged_table = testbuild::make_einj(privileged);
    const apei::AuditResult blocked =
        apei::audit_einj(privileged_table, map);
    check(has(blocked, apei::FindingCode::EinjPrivilegedAction),
          "EXECUTE_OPERATION is blocked under the default policy");

    std::vector<EinjSpec> dangerous_type = {
        {apei::kEinjActionSetErrorType, apei::kEinjWriteRegisterValue,
         apei::kGasSystemMemory, kWhitelistMailbox,
         apei::kEinjErrMemory | apei::kEinjErrPcie},
    };
    const apei::AuditResult type_result =
        apei::audit_einj(testbuild::make_einj(dangerous_type), map);
    check(has(type_result, apei::FindingCode::EinjBlockedErrorType),
          "high-risk memory/PCIe error type is blocked");

    apei::AuditPolicy permissive;
    permissive.allow_error_injection = true;
    permissive.allow_privileged_actions = true;
    permissive.blocked_error_type_mask = 0;
    check(apei::audit_einj(privileged_table, map, permissive).ok(),
          "explicitly authorized injection policy allows the action");
}

void test_bert_region_isolation() {
    std::printf("[test] BERT region must stay out of RAM and be isolated\n");
    const apei::PlatformMap map = make_platform_map();

    const Bytes ram_bert = testbuild::make_bert(0x1000U, 0x200000ULL);
    check(has(apei::audit_bert(ram_bert, map),
              apei::FindingCode::BufferInRam),
          "BERT region in ordinary RAM is blocked");

    const Bytes smram_bert = testbuild::make_bert(0x1000U, 0xA0000000ULL);
    check(has(apei::audit_bert(smram_bert, map),
              apei::FindingCode::BufferInProtectedRegion),
          "BERT region overlapping SMRAM is blocked");

    const Bytes overlap_bert =
        testbuild::make_bert(kGhesLength, kGhesRegion);
    const Bytes hest = make_legal_hest();
    apei::TableSet set;
    set.bert = overlap_bert;
    set.hest = hest;
    set.has_bert = set.has_hest = true;
    check(has(apei::audit_apei(set, map),
              apei::FindingCode::BuffersOverlap),
          "BERT/GHES overlapping error buffers are blocked");
}

void test_hest_descriptor_truncation() {
    std::printf("[test] truncated HEST descriptors are rejected\n");
    const apei::PlatformMap map = make_platform_map();

    Bytes truncated = make_legal_hest();
    truncated.resize(truncated.size() - 16U);
    const apei::AuditResult truncated_result =
        apei::audit_hest(truncated, map);
    check(has(truncated_result, apei::FindingCode::HeaderLengthMismatch) ||
              has(truncated_result,
                  apei::FindingCode::HestDescriptorTruncated),
          "truncated HEST descriptor body is rejected");

    Bytes overrun = make_legal_hest();
    testbuild::put_u16(overrun, apei::kHestHeaderSize + 2, 0x200);
    testbuild::fix_checksum(overrun);
    check(has(apei::audit_hest(overrun, map),
              apei::FindingCode::HestDescriptorTruncated),
          "descriptor Length overrunning the table is rejected");
}

void test_generic_error_status_block() {
    std::printf("[test] Generic Error Status Block anti-wrap checks\n");
    constexpr std::uint64_t kRegion = 0x100ULL;

    const Bytes valid = testbuild::make_gesb(64, 32, 40, 3);
    check(apei::audit_generic_error_status_block(valid, kRegion).ok(),
          "valid non-overlapping GESB passes");

    const Bytes overlap = testbuild::make_gesb(32, 16, 40, 2);
    check(has(apei::audit_generic_error_status_block(overlap, kRegion),
              apei::FindingCode::GesbRawDataOverlap),
          "RawDataOffset inside the regular data area is blocked");

    const Bytes wrap = testbuild::make_gesb(64, 0xFFFFFFFFU, 40, 1);
    check(has(apei::audit_generic_error_status_block(wrap, kRegion),
              apei::FindingCode::GesbRawDataOverflow),
          "RawDataOffset + RawDataLength 32/64-bit wrap is blocked");

    const Bytes data_overflow = testbuild::make_gesb(0, 0, 0x200, 1);
    check(has(
              apei::audit_generic_error_status_block(data_overflow, kRegion),
              apei::FindingCode::GesbDataLengthOverflow),
          "20 + DataLength exceeding the region is blocked");

    const Bytes bad_severity = testbuild::make_gesb(64, 16, 32, 4);
    check(has(
              apei::audit_generic_error_status_block(bad_severity, kRegion),
              apei::FindingCode::GesbInvalidSeverity),
          "ErrorSeverity above 3 is blocked");
}

void test_gas_validation() {
    std::printf("[test] GAS alignment and address-space boundary checks\n");
    const apei::PlatformMap map = make_platform_map();

    // Misaligned SystemMemory register (32-bit access on a 1-byte boundary).
    std::vector<EinjSpec> misaligned = {
        {apei::kEinjActionBeginOperation, apei::kEinjWriteRegister,
         apei::kGasSystemMemory, kWhitelistMailbox + 1U, 1},
    };
    const apei::AuditResult misalign_result =
        apei::audit_einj(testbuild::make_einj(misaligned), map);
    check(has(misalign_result, apei::FindingCode::GasMisaligned),
          "naturally-aligned GAS requirement is enforced");

    // I/O access escaping the 16-bit I/O space.
    std::vector<EinjSpec> io_escape = {
        {apei::kEinjActionBeginOperation, apei::kEinjWriteRegister,
         apei::kGasSystemIo, 0xFFFF8ULL, 1},
    };
    const apei::AuditResult io_result =
        apei::audit_einj(testbuild::make_einj(io_escape), map);
    check(has(io_result, apei::FindingCode::GasOutsideAddressSpace),
          "GAS access outside the I/O space boundary is blocked");
}

void test_einj40_and_reserved_fields() {
    std::printf("[test] ACPI 6.x 40-byte EINJ entries and reserved fields\n");
    const apei::PlatformMap map = make_platform_map();
    apei::AuditPolicy policy40;
    policy40.einj_entry_size = 40;

    std::vector<EinjSpec> entries = {
        {apei::kEinjActionBeginOperation, apei::kEinjWriteRegister,
         apei::kGasSystemMemory, kWhitelistMailbox, 1},
    };
    const Bytes legal40 = testbuild::make_einj40(entries);
    check(apei::audit_einj(legal40, map, policy40).ok(),
          "40-byte EINJ entries with explicit Mask are accepted");

    // A 32-byte-entry table must fail the length equation under policy 40.
    const Bytes legal32 = testbuild::make_einj(entries);
    check(has(apei::audit_einj(legal32, map, policy40),
              apei::FindingCode::EinjLengthMismatch),
          "entry-size/table-length mismatch is rejected");

    Bytes dirty = testbuild::make_einj(entries);
    dirty[45] = 0x01;  // header Reserved[3]
    testbuild::fix_checksum(dirty);
    check(has(apei::audit_einj(dirty, map),
              apei::FindingCode::InvalidReservedField),
          "non-zero EINJ header Reserved bytes are rejected");
}

}  // namespace

int main() {
    test_legal_tables_pass();
    test_checksum_tampering();
    test_einj_unauthorized_writes();
    test_einj_production_policy();
    test_bert_region_isolation();
    test_hest_descriptor_truncation();
    test_generic_error_status_block();
    test_gas_validation();
    test_einj40_and_reserved_fields();

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
