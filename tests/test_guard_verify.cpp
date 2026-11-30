// test_guard_verify.cpp
//
// Dependency-free unit tests for the PE32+ CFG/XFG verification library.
// A synthetic image builder generates every fixture in memory; each attack
// scenario mutates one aspect of a known-good image.

#include <cstdio>
#include <string>
#include <vector>

#include "pe_guard_verify.hpp"
#include "pe_builder.hpp"

namespace {

int g_checks = 0;
int g_failures = 0;
std::string g_current_case;

void check(bool condition, const char* expression) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("  [FAIL] %s\n", expression);
    }
}

#define CHECK(expr) check((expr), #expr)

void begin_case(const char* name) {
    g_current_case = name;
    std::printf("[ RUN  ] %s\n", name);
}

bool contains_code(const peguard::VerifyReport& report,
                   peguard::IssueCode code) {
    for (const peguard::Issue& issue : report.issues) {
        if (issue.code == code) {
            return true;
        }
    }
    return false;
}

bool contains_error_at_rva(const peguard::VerifyReport& report,
                           peguard::IssueCode code, std::uint32_t rva) {
    for (const peguard::Issue& issue : report.issues) {
        if (issue.code == code && issue.rva == rva &&
            issue.severity == peguard::IssueSeverity::kError) {
            return true;
        }
    }
    return false;
}

using pegtest::PeBuilder;

void test_compliant_image() {
    begin_case("compliant PE32+ CFG image");
    PeBuilder builder;
    peguard::VerifyReport report =
        peguard::verify_pe32_guard(builder.bytes());
    CHECK(report.valid);
    CHECK(report.issues.empty());
    CHECK(report.guard_flags != 0u);
    CHECK(report.cf_function_table.present);
    CHECK(report.cf_function_table.entry_count == 3u);
    CHECK(report.long_jump_table.present);
    CHECK(report.eh_continuation_table.present);
    CHECK(report.sections.size() == 3u);
}

void test_input_validation() {
    begin_case("truncated and malformed inputs");
    std::vector<std::uint8_t> tiny = {0x4Du, 0x5Au};
    peguard::VerifyReport tiny_report =
        peguard::verify_pe32_guard(tiny);
    CHECK(!tiny_report.valid);
    CHECK(contains_code(tiny_report, peguard::IssueCode::kInputTooSmall));

    std::vector<std::uint8_t> empty;
    peguard::VerifyReport empty_report =
        peguard::verify_pe32_guard(empty);
    CHECK(!empty_report.valid);
    CHECK(contains_code(empty_report, peguard::IssueCode::kInputTooSmall));

    PeBuilder builder;
    builder.put_u16_file(0u, 0x0000u);
    peguard::VerifyReport bad_mz =
        peguard::verify_pe32_guard(builder.bytes());
    CHECK(contains_code(bad_mz,
                        peguard::IssueCode::kInvalidDosSignature));

    PeBuilder pe_builder;
    pe_builder.put_u32_file(sizeof(pegtest::DosHeader), 0xDEADBEEFu);
    peguard::VerifyReport bad_pe =
        peguard::verify_pe32_guard(pe_builder.bytes());
    CHECK(contains_code(bad_pe,
                        peguard::IssueCode::kInvalidPeSignature));
}

void test_dll_characteristics() {
    begin_case("DllCharacteristics mitigation bits");
    PeBuilder builder;
    builder.optional_header().dll_characteristics =
        static_cast<std::uint16_t>(
            peguard::kImageDllCharacteristicDynamicBase |
            peguard::kImageDllCharacteristicNxCompat);
    builder.flush_optional_header();
    peguard::VerifyReport report =
        peguard::verify_pe32_guard(builder.bytes());
    CHECK(contains_code(report, peguard::IssueCode::kMissingGuardCf));
    CHECK(contains_code(report,
                        peguard::IssueCode::kMissingHighEntropyVa));

    PeBuilder nx_builder;
    std::uint16_t without_nx =
        static_cast<std::uint16_t>(
            nx_builder.optional_header().dll_characteristics &
            static_cast<std::uint16_t>(
                ~peguard::kImageDllCharacteristicNxCompat));
    nx_builder.optional_header().dll_characteristics = without_nx;
    nx_builder.flush_optional_header();
    peguard::VerifyReport nx_report =
        peguard::verify_pe32_guard(nx_builder.bytes());
    CHECK(contains_code(nx_report, peguard::IssueCode::kMissingNxCompat));
}

void test_section_overlap() {
    begin_case("section virtual/raw overlap detection");
    PeBuilder builder;
    builder.section_header(1u).virtual_address =
        pegtest::kTextVa + 0x100u;
    peguard::VerifyReport report =
        peguard::verify_pe32_guard(builder.bytes());
    CHECK(contains_code(report,
                        peguard::IssueCode::kSectionVirtualOverlap));

    PeBuilder raw_builder;
    raw_builder.section_header(2u).pointer_to_raw_data =
        pegtest::kRdataRaw + 0x100u;
    peguard::VerifyReport raw_report =
        peguard::verify_pe32_guard(raw_builder.bytes());
    CHECK(contains_code(raw_report,
                        peguard::IssueCode::kSectionRawOverlap));
}

void test_load_config_truncation() {
    begin_case("load config truncation and forged pointers");
    PeBuilder truncated;
    truncated.optional_header()
        .data_directory[peguard::kDirEntryLoadConfig]
        .size = 0x40u;
    truncated.flush_optional_header();
    peguard::VerifyReport truncated_report =
        peguard::verify_pe32_guard(truncated.bytes());
    CHECK(contains_code(truncated_report,
                        peguard::IssueCode::kLoadConfigTruncated));

    PeBuilder missing;
    missing.optional_header()
        .data_directory[peguard::kDirEntryLoadConfig] = {0u, 0u};
    missing.flush_optional_header();
    peguard::VerifyReport missing_report =
        peguard::verify_pe32_guard(missing.bytes());
    CHECK(contains_code(missing_report,
                        peguard::IssueCode::kLoadConfigMissing));

    PeBuilder forged;
    forged.load_config().guard_cf_function_table =
        0x7FFF00000000ull;
    forged.flush_load_config();
    peguard::VerifyReport forged_report =
        peguard::verify_pe32_guard(forged.bytes());
    CHECK(contains_code(forged_report,
                        peguard::IssueCode::kVaOutsideImage));
}

void test_guard_flags_mismatch() {
    begin_case("GuardFlags/table consistency");
    PeBuilder builder;
    std::uint32_t flags = builder.load_config().guard_flags;
    flags &= ~peguard::kImageGuardCfFunctionTablePresent;
    builder.set_guard_flags(flags);
    peguard::VerifyReport report =
        peguard::verify_pe32_guard(builder.bytes());
    CHECK(contains_code(report,
                        peguard::IssueCode::kMissingGuardFunctionTable));

    PeBuilder no_instrument;
    std::uint32_t other = no_instrument.load_config().guard_flags;
    other &= ~peguard::kImageGuardCfInstrumented;
    no_instrument.set_guard_flags(other);
    peguard::VerifyReport instrument_report =
        peguard::verify_pe32_guard(no_instrument.bytes());
    CHECK(contains_code(instrument_report,
                        peguard::IssueCode::kMissingGuardInstrumented));

    PeBuilder dangling;
    std::uint32_t cleared =
        dangling.load_config().guard_flags &
        ~peguard::kImageGuardEhContinuationTablePresent;
    dangling.set_guard_flags(cleared);
    peguard::VerifyReport dangling_report =
        peguard::verify_pe32_guard(dangling.bytes());
    CHECK(contains_code(dangling_report,
                        peguard::IssueCode::kGuardFlagsMismatch));
}

void test_forged_stride() {
    begin_case("forged XFG stride hides a target in padding");
    // Claim an 8-byte stride (nibble 1) while smuggling an in-image RVA into
    // the type-hash padding of the first element.
    PeBuilder builder;
    builder.set_gfids({pegtest::kFunc1Rva, pegtest::kFunc2Rva}, 4u);
    builder.put_u32(pegtest::kGfidsRva + 4u, pegtest::kFunc3Rva);
    std::uint32_t flags = builder.load_config().guard_flags;
    flags |= (1u << peguard::kImageGuardCfFunctionTableSizeShift);
    builder.set_guard_flags(flags);

    peguard::VerifyReport report =
        peguard::verify_pe32_guard(builder.bytes());
    CHECK(contains_error_at_rva(
        report, peguard::IssueCode::kHiddenTargetInStridePadding,
        pegtest::kFunc3Rva));
    CHECK(report.cf_function_table.element_stride == 8u);

    // An illegal nibble (15) must be rejected outright.
    PeBuilder illegal;
    std::uint32_t illegal_flags = illegal.load_config().guard_flags;
    illegal_flags |= (0xFu
                      << peguard::kImageGuardCfFunctionTableSizeShift);
    illegal.set_guard_flags(illegal_flags);
    peguard::VerifyReport illegal_report =
        peguard::verify_pe32_guard(illegal.bytes());
    CHECK(contains_code(illegal_report,
                        peguard::IssueCode::kInvalidGuardStride));
}

void test_xfg_legitimate_layout() {
    begin_case("legitimate XFG 12-byte entries pass");
    PeBuilder builder;
    builder.set_xfg_gfids({
        {pegtest::kFunc1Rva, 0x1111111122222222ull},
        {pegtest::kFunc2Rva, 0x3333333344444444ull},
        {pegtest::kFunc3Rva, 0x5555555566666666ull},
    });
    std::uint32_t flags = builder.load_config().guard_flags;
    flags |= (2u << peguard::kImageGuardCfFunctionTableSizeShift);
    flags |= peguard::kImageGuardXfgEnabled;
    builder.set_guard_flags(flags);
    peguard::VerifyReport report =
        peguard::verify_pe32_guard(builder.bytes());
    CHECK(report.valid);
    CHECK(report.xfg_enabled);
    CHECK(report.cf_function_table.element_stride == 12u);
}

void test_unsorted_and_duplicate_rva() {
    begin_case("GFIDS unsorted and duplicate RVAs");
    PeBuilder unsorted;
    unsorted.set_gfids({pegtest::kFunc2Rva, pegtest::kFunc1Rva,
                        pegtest::kFunc3Rva});
    peguard::VerifyReport unsorted_report =
        peguard::verify_pe32_guard(unsorted.bytes());
    CHECK(contains_code(unsorted_report,
                        peguard::IssueCode::kGuardRvaUnsorted));

    PeBuilder duplicate;
    duplicate.set_gfids({pegtest::kFunc1Rva, pegtest::kFunc1Rva,
                         pegtest::kFunc3Rva});
    peguard::VerifyReport duplicate_report =
        peguard::verify_pe32_guard(duplicate.bytes());
    CHECK(contains_code(duplicate_report,
                        peguard::IssueCode::kGuardRvaDuplicate));
}

void test_target_in_writable_section() {
    begin_case("guard target inside the writable .data section");
    PeBuilder builder;
    builder.set_gfids({pegtest::kFunc1Rva, pegtest::kFunc3Rva,
                       pegtest::kWritableTargetRva});
    peguard::VerifyReport report =
        peguard::verify_pe32_guard(builder.bytes());
    CHECK(contains_error_at_rva(
        report, peguard::IssueCode::kGuardTargetWritableSection,
        pegtest::kWritableTargetRva));

    PeBuilder hole;
    hole.set_gfids({pegtest::kFunc1Rva, 0x2E80u, pegtest::kFunc3Rva});
    peguard::VerifyReport hole_report =
        peguard::verify_pe32_guard(hole.bytes());
    CHECK(contains_error_at_rva(
        hole_report, peguard::IssueCode::kGuardTargetInSectionHole,
        0x2E80u));
}

void test_target_in_import_directory() {
    begin_case("guard target pointing into the import directory");
    PeBuilder builder;
    builder.set_gfids({pegtest::kFunc1Rva, pegtest::kFunc3Rva,
                       pegtest::kImportDirRva + 4u});
    peguard::VerifyReport report =
        peguard::verify_pe32_guard(builder.bytes());
    CHECK(contains_code(
        report, peguard::IssueCode::kGuardTargetInsideImportDirectory));
}

void test_eh_continuation_out_of_bounds() {
    begin_case("EH continuation table out-of-bounds attack");
    PeBuilder builder;
    // Shrink rdata raw size so its tail (where the EH table lives) is no
    // longer backed by file bytes.
    builder.section_header(1u).size_of_raw_data = 0x280u;
    builder.load_config().guard_eh_continuation_table =
        pegtest::va_of(pegtest::kEhTableRva);
    builder.flush_load_config();
    peguard::VerifyReport report =
        peguard::verify_pe32_guard(builder.bytes());
    CHECK(contains_code(report,
                        peguard::IssueCode::kGuardTableOutOfBounds));

    PeBuilder rva_hole;
    rva_hole.set_eh_table({0x2E90u});
    peguard::VerifyReport hole_report =
        peguard::verify_pe32_guard(rva_hole.bytes());
    CHECK(contains_code(hole_report,
                        peguard::IssueCode::kGuardTargetInSectionHole));
}

void test_pdata_cross_check() {
    begin_case(".pdata RUNTIME_FUNCTION cross checking");
    PeBuilder builder;
    pegtest::RuntimeFunctionEntry hidden = {
        pegtest::kTextVa + 0x500u, pegtest::kTextVa + 0x540u, 0u};
    builder.set_pdata({
        pegtest::RuntimeFunctionEntry{pegtest::kFunc1Rva,
                                      pegtest::kFunc2Rva, 0u},
        hidden,
    });
    peguard::VerifyReport report =
        peguard::verify_pe32_guard(builder.bytes());
    CHECK(contains_error_at_rva(
        report, peguard::IssueCode::kPdataTargetNotInGuardTable,
        hidden.begin_rva));

    PeBuilder bad_size;
    bad_size.optional_header()
        .data_directory[peguard::kDirEntryException]
        .size = 10u;
    bad_size.flush_optional_header();
    peguard::VerifyReport size_report =
        peguard::verify_pe32_guard(bad_size.bytes());
    CHECK(contains_code(size_report,
                        peguard::IssueCode::kPdataSizeInvalid));

    // Relaxed policy downgrades the "not in GFIDS" requirement.
    PeBuilder relaxed_builder;
    relaxed_builder.set_pdata({
        pegtest::RuntimeFunctionEntry{pegtest::kFunc1Rva,
                                      pegtest::kFunc2Rva, 0u},
        hidden,
    });
    peguard::VerifyPolicy policy;
    policy.require_pdata_in_guard_table = false;
    peguard::VerifyReport relaxed_report =
        peguard::verify_pe32_guard(relaxed_builder.bytes(), policy);
    CHECK(!contains_code(relaxed_report,
                         peguard::IssueCode::kPdataTargetNotInGuardTable));
}

void test_export_cross_check() {
    begin_case("export targets cross checking");
    PeBuilder builder;
    std::uint32_t hidden_export = pegtest::kTextVa + 0x600u;
    builder.set_export_targets({pegtest::kFunc1Rva, hidden_export});
    peguard::VerifyReport report =
        peguard::verify_pe32_guard(builder.bytes());
    CHECK(contains_error_at_rva(
        report, peguard::IssueCode::kExportTargetNotInGuardTable,
        hidden_export));

    PeBuilder writable;
    writable.set_export_targets({pegtest::kWritableTargetRva});
    peguard::VerifyReport writable_report =
        peguard::verify_pe32_guard(writable.bytes());
    CHECK(contains_code(
        writable_report,
        peguard::IssueCode::kExportTargetNotExecutable));
}

void test_export_suppression_confusion() {
    begin_case("export suppression flag/table confusion");
    PeBuilder builder;
    std::uint32_t flags = builder.load_config().guard_flags;
    flags |= peguard::kImageGuardCfEnableExportSuppression;
    builder.set_guard_flags(flags);
    peguard::VerifyReport report =
        peguard::verify_pe32_guard(builder.bytes());
    CHECK(contains_code(
        report,
        peguard::IssueCode::kExportSuppressionFlagConflict));

    PeBuilder with_table;
    std::uint32_t table_flags = with_table.load_config().guard_flags;
    table_flags |=
        peguard::kImageGuardCfExportSuppressionInfoPresent |
        peguard::kImageGuardCfEnableExportSuppression;
    with_table.set_guard_flags(table_flags);
    with_table.load_config().guard_cf_suppressed_export_table =
        pegtest::va_of(pegtest::kRdataVa + 0x700u);
    with_table.flush_load_config();
    peguard::VerifyReport good_report =
        peguard::verify_pe32_guard(with_table.bytes());
    CHECK(!contains_code(
        good_report,
        peguard::IssueCode::kExportSuppressionFlagConflict));

    PeBuilder forged;
    std::uint32_t forged_flags =
        forged.load_config().guard_flags |
        peguard::kImageGuardCfExportSuppressionInfoPresent;
    forged.set_guard_flags(forged_flags);
    forged.load_config().guard_cf_suppressed_export_table =
        0x7FFF00000000ull;
    forged.flush_load_config();
    peguard::VerifyReport forged_report =
        peguard::verify_pe32_guard(forged.bytes());
    CHECK(contains_code(
        forged_report,
        peguard::IssueCode::kExportSuppressionTableInvalid));
}

void test_long_jump_table_attacks() {
    begin_case("long jump table validation");
    PeBuilder builder;
    builder.set_long_jump({pegtest::kWritableTargetRva});
    peguard::VerifyReport report =
        peguard::verify_pe32_guard(builder.bytes());
    CHECK(contains_error_at_rva(
        report, peguard::IssueCode::kGuardTargetWritableSection,
        pegtest::kWritableTargetRva));

    PeBuilder duplicate;
    duplicate.set_long_jump({pegtest::kFunc2Rva, pegtest::kFunc2Rva});
    peguard::VerifyReport duplicate_report =
        peguard::verify_pe32_guard(duplicate.bytes());
    CHECK(contains_code(duplicate_report,
                        peguard::IssueCode::kGuardRvaDuplicate));
}

void test_entry_point() {
    begin_case("entry point section validation");
    PeBuilder builder;
    builder.optional_header().address_of_entry_point =
        pegtest::kWritableTargetRva;
    builder.flush_optional_header();
    peguard::VerifyReport report =
        peguard::verify_pe32_guard(builder.bytes());
    CHECK(contains_code(
        report, peguard::IssueCode::kAddressOfEntryPointInvalid));
}

void test_rva_mapping() {
    begin_case("RVA to file offset mapping attacks");
    PeBuilder builder;
    // A GFIDS entry pointing beyond SizeOfImage lands in no section.
    builder.set_gfids({pegtest::kFunc1Rva, 0x5000u, pegtest::kFunc3Rva});
    peguard::VerifyReport report =
        peguard::verify_pe32_guard(builder.bytes());
    CHECK(contains_error_at_rva(
        report, peguard::IssueCode::kGuardTargetInSectionHole, 0x5000u));

    PeBuilder table_gone;
    table_gone.section_header(1u).size_of_raw_data = 0x200u;
    table_gone.load_config().guard_cf_function_table =
        pegtest::va_of(pegtest::kGfidsRva);
    table_gone.flush_load_config();
    peguard::VerifyReport gone_report =
        peguard::verify_pe32_guard(table_gone.bytes());
    CHECK(contains_code(gone_report,
                        peguard::IssueCode::kGuardTableOutOfBounds));
}

}  // namespace

int main() {
    test_compliant_image();
    test_input_validation();
    test_dll_characteristics();
    test_section_overlap();
    test_load_config_truncation();
    test_guard_flags_mismatch();
    test_forged_stride();
    test_xfg_legitimate_layout();
    test_unsorted_and_duplicate_rva();
    test_target_in_writable_section();
    test_target_in_import_directory();
    test_eh_continuation_out_of_bounds();
    test_pdata_cross_check();
    test_export_cross_check();
    test_export_suppression_confusion();
    test_long_jump_table_attacks();
    test_entry_point();
    test_rva_mapping();

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
