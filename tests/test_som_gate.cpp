// Self-contained deterministic test suite for somgate (no external framework).
// Builds a canonical SOM fixture, mutates it into each attack class and
// asserts deterministic rejection codes. Also exercises the C ABI, a
// random/mutation fuzz pass (memory safety under sanitizers) and the CLI.

#include "somgate/som_gate.hpp"
#include "somgate/som_gate_c.h"
#include "som_fixture.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <sys/wait.h>
#endif

#ifndef SOMGATE_CLI_PATH
#define SOMGATE_CLI_PATH "somgate"
#endif

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                            \
    do {                                                                             \
        ++g_checks;                                                                  \
        if (!(condition)) {                                                          \
            ++g_failures;                                                            \
            std::cerr << "CHECK failed at " << __FILE__ << ":" << __LINE__           \
                      << " : " << #condition << "\n";                               \
        }                                                                            \
    } while (0)

using somgate_test::Fixture;
using somgate_test::build_fixture;
using somgate_test::put_be32;
using namespace somgate::layout;

bool has_code(const somgate::AuditReport& report, const std::string& code) {
    for (const somgate::Finding& finding : report.findings) {
        if (finding.code == code) {
            return true;
        }
    }
    return false;
}

const somgate::Finding* find_code(const somgate::AuditReport& report,
                                  const std::string& code) {
    for (const somgate::Finding& finding : report.findings) {
        if (finding.code == code) {
            return &finding;
        }
    }
    return nullptr;
}

somgate::AuditReport audit_image(std::vector<std::uint8_t>& image,
                                 const somgate::AuditOptions& options = {}) {
    return somgate::audit_memory(image.data(), image.size(), options);
}

void test_valid_fixture_accepted() {
    Fixture fixture = build_fixture();
    somgate::AuditReport report = audit_image(fixture.image);
    CHECK(report.accepted());
    if (!report.accepted()) {
        std::cerr << report.to_json() << "\n";
    }
    CHECK(report.summary.recognized);
    CHECK(report.summary.space_total == 1);
    CHECK(report.summary.subspace_total == 2);
    CHECK(report.summary.symbol_total == 2);
    CHECK(report.summary.fixup_total == 2);
    CHECK(report.critical_count() == 0);
    const std::string json = report.to_json();
    CHECK(json.find("\"verdict\":\"ACCEPT\"") != std::string::npos);
    CHECK(report.to_line().find("ACCEPT") == 0);
}

void test_empty_and_truncated_rejected() {
    std::vector<std::uint8_t> empty;
    somgate::AuditReport empty_report = somgate::audit_memory(nullptr, 0);
    CHECK(empty_report.rejected());
    CHECK(has_code(empty_report, "SOM_E_EMPTY_INPUT"));

    std::vector<std::uint8_t> tiny(32, 0xAB);
    somgate::AuditReport tiny_report = audit_image(tiny);
    CHECK(tiny_report.rejected());
    CHECK(has_code(tiny_report, "SOM_E_HEADER_TRUNCATED"));

    Fixture fixture = build_fixture();
    fixture.image.resize(40);
    somgate::AuditReport truncated = audit_image(fixture.image);
    CHECK(truncated.rejected());
    CHECK(has_code(truncated, "SOM_E_HEADER_TRUNCATED"));
}

void test_bad_identity_rejected() {
    Fixture fixture = build_fixture();
    somgate_test::put_be16(fixture.image, HDR_A_MAGIC, 0x1234);
    somgate::AuditReport report = audit_image(fixture.image);
    CHECK(report.rejected());
    CHECK(has_code(report, "SOM_E_BAD_MAGIC"));

    Fixture other = build_fixture();
    somgate_test::put_be16(other.image, HDR_SYSTEM_ID, 0x0001);
    somgate::AuditReport sid_report = audit_image(other.image);
    CHECK(sid_report.rejected());
    CHECK(has_code(sid_report, "SOM_E_BAD_SYSTEM_ID"));

    somgate::AuditOptions lenient;
    lenient.require_known_identity = false;
    Fixture valid = build_fixture();
    CHECK(audit_image(valid.image, lenient).accepted());
}

void test_illegal_string_indices() {
    {
        Fixture fixture = build_fixture();
        put_be32(fixture.image, fixture.layout.spaces + SP_NAME, 0xFFFFFFu);
        somgate::AuditReport report = audit_image(fixture.image);
        CHECK(report.rejected());
        CHECK(has_code(report, "SOM_E_STRING_INDEX_OOB"));
        const somgate::Finding* finding = find_code(report, "SOM_E_STRING_INDEX_OOB");
        CHECK(finding != nullptr);
        if (finding) {
            CHECK(finding->index == 0);
        }
    }
    {
        Fixture fixture = build_fixture();
        put_be32(fixture.image, fixture.layout.symbols + SYM_NAME, 0xFFFF0000u);
        somgate::AuditReport report = audit_image(fixture.image);
        CHECK(report.rejected());
        CHECK(has_code(report, "SOM_E_STRING_INDEX_OOB"));
        const somgate::Finding* finding = find_code(report, "SOM_E_STRING_INDEX_OOB");
        CHECK(finding != nullptr && finding->index == 0);
    }
    {
        // Destroy the NUL terminator of the last space string.
        Fixture fixture = build_fixture();
        const std::size_t terminator =
            fixture.layout.space_strings + fixture.layout.space_string_size - 1;
        fixture.image[terminator] = 'X';
        somgate::AuditReport report = audit_image(fixture.image);
        CHECK(report.rejected());
        CHECK(has_code(report, "SOM_E_STRING_NOT_TERMINATED"));
    }
}

void test_space_interval_overlap() {
    {
        // Subspace virtual-address intervals overlap inside space 0.
        Fixture fixture = build_fixture();
        const std::size_t second_subspace =
            fixture.layout.subspaces + 1 * SUBSPACE_RECORD_SIZE;
        put_be32(fixture.image, second_subspace + SS_START, 0x00001080u);
        somgate::AuditReport report = audit_image(fixture.image);
        CHECK(report.rejected());
        CHECK(has_code(report, "SOM_E_SUBSPACE_ADDR_OVERLAP"));
    }
    {
        // Two space records claim overlapping slices of the subspace dict.
        somgate_test::BuildConfig overlap_config;
        overlap_config.overlapping_space_slices = true;
        Fixture fixture = build_fixture(overlap_config);
        somgate::AuditReport report = audit_image(fixture.image);
        CHECK(report.rejected());
        CHECK(has_code(report, "SOM_E_SPACE_SLICE_OVERLAP"));
    }
    {
        // Space subspace slice runs past subspace_total.
        Fixture fixture = build_fixture();
        put_be32(fixture.image, fixture.layout.spaces + SP_SUB_INDEX, 1u);
        put_be32(fixture.image, fixture.layout.spaces + SP_SUB_QUANTITY, 2u);
        somgate::AuditReport report = audit_image(fixture.image);
        CHECK(report.rejected());
        CHECK(has_code(report, "SOM_E_SPACE_SUBSPACE_SLICE_OOB"));
    }
}

void test_relocation_targets() {
    {
        // Fixup target offset beyond its subspace length.
        Fixture fixture = build_fixture();
        put_be32(fixture.image, fixture.layout.fixups + FX_SUBSPACE_OFFSET,
                 0xFFFFu);
        somgate::AuditReport report = audit_image(fixture.image);
        CHECK(report.rejected());
        CHECK(has_code(report, "SOM_E_RELOC_TARGET_OOB"));
        const somgate::Finding* finding =
            find_code(report, "SOM_E_RELOC_TARGET_OOB");
        CHECK(finding != nullptr && finding->index == 0);
    }
    {
        // Fixup references a symbol index beyond symbol_total.
        Fixture fixture = build_fixture();
        put_be32(fixture.image, fixture.layout.fixups + FX_SYMBOL_ONE, 0x0100u);
        somgate::AuditReport report = audit_image(fixture.image);
        CHECK(report.rejected());
        CHECK(has_code(report, "SOM_E_RELOC_SYMBOL_OOB"));
    }
    {
        // Subspace fixup slice beyond fixup_total.
        Fixture fixture = build_fixture();
        const std::size_t first_subspace = fixture.layout.subspaces;
        put_be32(fixture.image, first_subspace + SS_FIX_INDEX, 0u);
        put_be32(fixture.image, first_subspace + SS_FIX_QUANTITY, 9u);
        somgate::AuditReport report = audit_image(fixture.image);
        CHECK(report.rejected());
        CHECK(has_code(report, "SOM_E_FIXUP_SLICE_OOB"));
    }
}

void test_integer_wraparound() {
    somgate::AuditOptions unlimited_counts;
    unlimited_counts.max_records_per_table = UINT64_MAX;

    {
        // count * stride product overflows 32-bit and the true range is OOB.
        Fixture fixture = build_fixture();
        put_be32(fixture.image, HDR_SPACE_TOTAL, 0x80000000u);
        somgate::AuditReport report = audit_image(fixture.image, unlimited_counts);
        CHECK(report.rejected());
        CHECK(has_code(report, "SOM_E_DIMENSION_OVERFLOW"));
        CHECK(has_code(report, "SOM_E_OFFSET_WRAP"));
    }
    {
        // Offset near 4GiB + small length wraps 32-bit addressing.
        Fixture fixture = build_fixture();
        put_be32(fixture.image, HDR_SPACE_LOC, 0xFFFFFFF0u);
        somgate::AuditReport report = audit_image(fixture.image);
        CHECK(report.rejected());
        CHECK(has_code(report, "SOM_E_OFFSET_WRAP"));
    }
    {
        // Per-subspace address interval crossing the 2^32 space limit.
        Fixture fixture = build_fixture();
        const std::size_t second_subspace =
            fixture.layout.subspaces + 1 * SUBSPACE_RECORD_SIZE;
        put_be32(fixture.image, second_subspace + SS_START, 0xFFFFF000u);
        put_be32(fixture.image, second_subspace + SS_LENGTH, 0x2000u);
        somgate::AuditReport report = audit_image(fixture.image);
        CHECK(report.rejected());
        CHECK(has_code(report, "SOM_E_SUBSPACE_ADDR_WRAP"));
    }
}

void test_region_offset_overlap() {
    Fixture fixture = build_fixture();
    // Point the symbol table at the space dictionary: declared regions overlap.
    put_be32(fixture.image, HDR_SYMBOL_LOC,
             static_cast<std::uint32_t>(fixture.layout.spaces));
    somgate::AuditReport report = audit_image(fixture.image);
    CHECK(report.rejected());
    CHECK(has_code(report, "SOM_E_REGION_OVERLAP"));
}

void test_c_abi() {
    Fixture valid = build_fixture();
    somgate_report_t* report =
        somgate_audit_memory(valid.image.data(), valid.image.size());
    CHECK(report != nullptr);
    CHECK(somgate_report_verdict(report) == SOMGATE_ACCEPT);
    char* json = somgate_report_json(report);
    CHECK(json != nullptr);
    CHECK(std::strstr(json, "\"verdict\":\"ACCEPT\"") != nullptr);
    CHECK(somgate_report_finding_count(report) == 0);
    somgate_free_string(json);
    somgate_report_free(report);

    Fixture attack = build_fixture();
    put_be32(attack.image, attack.layout.fixups + FX_SUBSPACE_OFFSET, 0xDEADu);
    report = somgate_audit_memory(attack.image.data(), attack.image.size());
    CHECK(report != nullptr);
    CHECK(somgate_report_verdict(report) == SOMGATE_REJECT);
    const int count = somgate_report_finding_count(report);
    CHECK(count > 0);
    bool found = false;
    for (int i = 0; i < count; ++i) {
        const char* code = somgate_report_code(report, i);
        if (code != nullptr && std::strcmp(code, "SOM_E_RELOC_TARGET_OOB") == 0) {
            found = true;
        }
    }
    CHECK(found);
    CHECK(somgate_report_code(report, count + 5) == nullptr);
    somgate_report_free(report);
    CHECK(std::string(somgate_version()) == "1.0.0");
    CHECK(somgate_audit_memory(nullptr, 0) != nullptr); // reports empty reject
    somgate_report_free(somgate_audit_memory(nullptr, 0));
}

void test_fuzz_no_crash() {
    std::uint64_t seed = 0x9E3779B97F4A7C15ULL;
    auto next = [&seed]() -> std::uint64_t {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        return seed;
    };

    for (int iteration = 0; iteration < 300; ++iteration) {
        const std::size_t size = static_cast<std::size_t>(next() % 4096);
        std::vector<std::uint8_t> buffer(size);
        const int mode = static_cast<int>(next() % 3);
        for (std::size_t i = 0; i < size; ++i) {
            if (mode == 0) {
                buffer[i] = static_cast<std::uint8_t>(next() >> 33);
            } else if (mode == 1) {
                buffer[i] = 0;
            } else {
                buffer[i] = 0xFF;
            }
        }
        somgate::AuditReport report = somgate::audit_memory(buffer);
        CHECK(!report.verdict_token.empty());
        CHECK(report.rejected());
    }

    // Random byte mutations of a valid image must never crash the auditor.
    Fixture base = build_fixture();
    for (int iteration = 0; iteration < 200; ++iteration) {
        std::vector<std::uint8_t> mutated = base.image;
        const int flips = 1 + static_cast<int>(next() % 8);
        for (int f = 0; f < flips; ++f) {
            const std::size_t at =
                static_cast<std::size_t>(next() % mutated.size());
            mutated[at] = static_cast<std::uint8_t>(next() >> 40);
        }
        somgate::AuditReport report = somgate::audit_memory(mutated);
        CHECK(!report.verdict_token.empty());
    }
}

std::string read_file(const std::string& path) {
    std::ifstream stream(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(stream)),
                       std::istreambuf_iterator<char>());
}

int run_shell(const std::string& command) {
    return std::system(command.c_str());
}

void test_cli_end_to_end() {
    const std::string valid_path = "somgate_e2e_valid.som";
    const std::string attack_path = "somgate_e2e_attack.som";
    const std::string output_path = "somgate_e2e_output.json";

    {
        Fixture valid = build_fixture();
        std::ofstream out(valid_path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(valid.image.data()),
                  static_cast<std::streamsize>(valid.image.size()));
    }
    {
        Fixture attack = build_fixture();
        put_be32(attack.image, attack.layout.fixups + FX_SUBSPACE_OFFSET,
                 0x7777u);
        std::ofstream out(attack_path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(attack.image.data()),
                  static_cast<std::streamsize>(attack.image.size()));
    }

    const std::string cli = SOMGATE_CLI_PATH;
    int help_rc = run_shell("\"" + cli + "\" --help > /dev/null 2>&1");
#if defined(__unix__) || defined(__APPLE__)
    CHECK(WIFEXITED(help_rc) && WEXITSTATUS(help_rc) == 0);
#endif

    int valid_rc = run_shell("\"" + cli + "\" --json \"" + valid_path +
                             "\" > \"" + output_path + "\" 2>&1");
#if defined(__unix__) || defined(__APPLE__)
    CHECK(WIFEXITED(valid_rc) && WEXITSTATUS(valid_rc) == 0);
#endif
    const std::string valid_json = read_file(output_path);
    CHECK(valid_json.find("\"verdict\":\"ACCEPT\"") != std::string::npos);

    int attack_rc = run_shell("\"" + cli + "\" --json \"" + attack_path +
                              "\" > \"" + output_path + "\" 2>&1");
#if defined(__unix__) || defined(__APPLE__)
    CHECK(WIFEXITED(attack_rc) && WEXITSTATUS(attack_rc) == 1);
#endif
    const std::string attack_json = read_file(output_path);
    CHECK(attack_json.find("SOM_E_RELOC_TARGET_OOB") != std::string::npos);
    CHECK(attack_json.find("\"verdict\":\"REJECT\"") != std::string::npos);

    int noargs_rc = run_shell("\"" + cli + "\" > /dev/null 2>&1");
#if defined(__unix__) || defined(__APPLE__)
    CHECK(WIFEXITED(noargs_rc) && WEXITSTATUS(noargs_rc) == 2);
#endif

    std::remove(valid_path.c_str());
    std::remove(attack_path.c_str());
    std::remove(output_path.c_str());
}

} // namespace

int main() {
    test_valid_fixture_accepted();
    test_empty_and_truncated_rejected();
    test_bad_identity_rejected();
    test_illegal_string_indices();
    test_space_interval_overlap();
    test_relocation_targets();
    test_integer_wraparound();
    test_region_offset_overlap();
    test_c_abi();
    test_fuzz_no_crash();
    test_cli_end_to_end();

    std::cout << "somgate tests: " << g_checks << " checks, " << g_failures
              << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
