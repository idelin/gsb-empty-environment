#include "oat_audit/oat_audit.hpp"

#include "oat_fixture.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void Check(bool condition, const std::string& description) {
  if (!condition) {
    std::cerr << "FAIL: " << description << '\n';
    ++g_failures;
  }
}

[[nodiscard]] bool HasIssue(const oat_audit::AuditReport& report,
                            oat_audit::ErrorCode code) {
  return std::any_of(
      report.issues.begin(), report.issues.end(),
      [code](const oat_audit::AuditIssue& issue) {
        return issue.code == code;
      });
}

void PrintReport(const char* test_name,
                 const oat_audit::AuditReport& report) {
  std::cerr << test_name << " failed with " << report.issues.size()
            << " issue(s):\n";
  for (const auto& issue : report.issues) {
    std::cerr << "  " << oat_audit::ErrorCodeName(issue.code)
              << "@0x" << std::hex << issue.file_offset << std::dec << ": "
              << issue.detail << '\n';
  }
}

void ExpectOk(const char* test_name,
              const oat_audit::AuditReport& report) {
  if (!report.ok()) {
    PrintReport(test_name, report);
  }
  Check(report.ok(), std::string(test_name) + " must pass");
}

void ExpectIssue(const char* test_name,
                 const oat_audit::AuditReport& report,
                 oat_audit::ErrorCode code) {
  if (!HasIssue(report, code)) {
    PrintReport(test_name, report);
  }
  Check(HasIssue(report, code),
        std::string(test_name) + " must report " +
            oat_audit::ErrorCodeName(code));
}

void TestHashPrimitives() {
  const std::string sample = "abc";
  const auto bytes = reinterpret_cast<const std::uint8_t*>(sample.data());
  const auto digest = oat_audit::Sha1(bytes, sample.size());
  Check(digest.Hex() == "a9993e364706816aba3e25717850c26c9cd0d89d",
        "SHA-1 known vector");
  const std::string digits = "123456789";
  Check(oat_audit::Adler32(
            reinterpret_cast<const std::uint8_t*>(digits.data()),
            digits.size()) == 0x091e01deU,
        "Adler-32 known vector");
}

void TestValidDualDexOat() {
  const oat_test::Fixture fixture =
      oat_test::BuildFixture(oat_test::FixtureConfig{});
  const auto report = oat_audit::AuditOat(fixture.image);
  ExpectOk("valid dual-DEX OAT", report);
  Check(report.declared_dex_file_count == 2U,
        "valid fixture declares two DEX files");
  Check(report.checked_dex_files == 2U,
        "both embedded DEX files are traversed");
  Check(report.checked_oat_classes == 2U,
        "both OatClass records are traversed");
  Check(report.checked_compiled_methods == 2U,
        "both compiled methods are checked");
}

void TestAllAndNoneCompiledClassTypes() {
  oat_test::FixtureConfig config;
  config.dexes[0].class_type = 0U;
  config.dexes[1].class_type = 2U;
  const oat_test::Fixture fixture = oat_test::BuildFixture(config);
  const auto report = oat_audit::AuditOat(fixture.image);
  ExpectOk("all/none compiled OatClass types", report);
  Check(report.checked_compiled_methods == 1U,
        "only the all-compiled class contributes a method pointer");
}

void TestOatHeaderAdlerMutation() {
  oat_test::Fixture fixture =
      oat_test::BuildFixture(oat_test::FixtureConfig{});
  fixture.image[static_cast<std::size_t>(oat_test::kOatHeaderOffset + 60U)] ^=
      0x01U;
  const auto report = oat_audit::AuditOat(fixture.image);
  ExpectIssue("OatHeader checksum mutation", report,
              oat_audit::ErrorCode::kOatChecksumMismatch);
}

void TestOverlappingDexRanges() {
  oat_test::FixtureConfig config;
  config.dexes[0].dex_size = 0x300U;
  const oat_test::Fixture fixture = oat_test::BuildFixture(config);
  const auto report = oat_audit::AuditOat(fixture.image);
  ExpectIssue("overlapping embedded DEX", report,
              oat_audit::ErrorCode::kOverlappingDexFiles);
}

void TestDuplicateKey() {
  oat_test::FixtureConfig config;
  config.duplicate_compiler_filter = true;
  const oat_test::Fixture fixture = oat_test::BuildFixture(config);
  const auto report = oat_audit::AuditOat(fixture.image);
  ExpectIssue("duplicate key_value_store key", report,
              oat_audit::ErrorCode::kDuplicateKey);
}

void TestCompilerFilterDowngrade() {
  oat_test::FixtureConfig config;
  config.compiler_filter = "assume-verified";
  const oat_test::Fixture fixture = oat_test::BuildFixture(config);
  const auto report = oat_audit::AuditOat(fixture.image);
  ExpectIssue("assume-verified compiler filter", report,
              oat_audit::ErrorCode::kRejectedCompilerFilter);
}

void TestInvalidClassStatus() {
  oat_test::FixtureConfig config;
  config.dexes[0].class_status = 99U;
  const oat_test::Fixture fixture = oat_test::BuildFixture(config);
  const auto report = oat_audit::AuditOat(fixture.image);
  ExpectIssue("invalid OatClass status", report,
              oat_audit::ErrorCode::kInvalidClassStatus);
}

void TestUnverifiedClassStatus() {
  oat_test::FixtureConfig config;
  config.dexes[0].class_status = 4U;
  const oat_test::Fixture fixture = oat_test::BuildFixture(config);
  const auto report = oat_audit::AuditOat(fixture.image);
  ExpectIssue("unverified OatClass status", report,
              oat_audit::ErrorCode::kInvalidClassStatus);
}

void TestCodeOffsetIntoReadOnlyData() {
  oat_test::FixtureConfig config;
  config.dexes[0].code_offsets[0] = 0x100U;
  const oat_test::Fixture fixture = oat_test::BuildFixture(config);
  const auto report = oat_audit::AuditOat(fixture.image);
  ExpectIssue("compiled code offset into oatdata", report,
              oat_audit::ErrorCode::kInvalidCodeOffset);
}

void TestCodeOffsetMisalignment() {
  oat_test::FixtureConfig config;
  config.dexes[0].code_offsets[0] = 0x2002U;
  const oat_test::Fixture fixture = oat_test::BuildFixture(config);
  const auto report = oat_audit::AuditOat(fixture.image);
  ExpectIssue("compiled code offset target alignment", report,
              oat_audit::ErrorCode::kInvalidCodeAlignment);
}

void TestRwxTextSegment() {
  oat_test::FixtureConfig config;
  config.writable_text_section = true;
  config.writable_text_segment = true;
  const oat_test::Fixture fixture = oat_test::BuildFixture(config);
  const auto report = oat_audit::AuditOat(fixture.image);
  ExpectIssue("oatexec writable RWX segment", report,
              oat_audit::ErrorCode::kInvalidSectionPermissions);
}

void TestDexHashTamper() {
  oat_test::Fixture fixture =
      oat_test::BuildFixture(oat_test::FixtureConfig{});
  fixture.image[static_cast<std::size_t>(oat_test::kDexBase0 + 0xe0U)] ^= 0x5aU;
  const auto report = oat_audit::AuditOat(fixture.image);
  ExpectIssue("DEX Adler-32 tamper", report,
              oat_audit::ErrorCode::kDexAdler32Mismatch);
  ExpectIssue("DEX SHA-1 tamper", report,
              oat_audit::ErrorCode::kDexSha1Mismatch);
}

void TestPathTraversal() {
  oat_test::FixtureConfig config;
  config.dexes[0].location = "../classes.dex";
  const oat_test::Fixture fixture = oat_test::BuildFixture(config);
  const auto report = oat_audit::AuditOat(fixture.image);
  ExpectIssue("DEX location parent traversal", report,
              oat_audit::ErrorCode::kInvalidDexLocation);
}

void TestMalformedBounds() {
  oat_test::Fixture key_store_fixture =
      oat_test::BuildFixture(oat_test::FixtureConfig{});
  oat_test::WriteU32(key_store_fixture.image,
                     oat_test::kOatHeaderOffset + 72U, 0xffffffffU);
  const auto key_store_report =
      oat_audit::AuditOat(key_store_fixture.image);
  ExpectIssue("oversized key_value_store", key_store_report,
              oat_audit::ErrorCode::kInvalidKeyValueStore);

  oat_test::Fixture table_fixture =
      oat_test::BuildFixture(oat_test::FixtureConfig{});
  oat_test::WriteU32(table_fixture.image,
                     oat_test::kOatHeaderOffset + 24U, 0xffffffffU);
  const auto table_report =
      oat_audit::AuditOat(table_fixture.image);
  ExpectIssue("overflowing OatDexFile table", table_report,
              oat_audit::ErrorCode::kInvalidOatDexFilesOffset);
}

void TestTruncationSafety() {
  const oat_test::Fixture fixture =
      oat_test::BuildFixture(oat_test::FixtureConfig{});
  const std::vector<std::size_t> sizes{
      0U,     1U,     63U,    64U,    0x100U, 0x1000U,
      0x1030U, 0x104cU, 0x1100U, 0x3000U, 0x3fffU,
      static_cast<std::size_t>(oat_test::kFileSize - 1U)};
  for (const std::size_t size : sizes) {
    const auto report = oat_audit::AuditOat(fixture.image.data(), size);
    Check(!report.ok(), "truncated OAT image must not be accepted");
  }
}

}  // namespace

int main() {
  TestHashPrimitives();
  TestValidDualDexOat();
  TestAllAndNoneCompiledClassTypes();
  TestOatHeaderAdlerMutation();
  TestOverlappingDexRanges();
  TestDuplicateKey();
  TestCompilerFilterDowngrade();
  TestInvalidClassStatus();
  TestUnverifiedClassStatus();
  TestCodeOffsetIntoReadOnlyData();
  TestCodeOffsetMisalignment();
  TestRwxTextSegment();
  TestDexHashTamper();
  TestPathTraversal();
  TestMalformedBounds();
  TestTruncationSafety();

  if (g_failures != 0) {
    std::cerr << g_failures << " check(s) failed\n";
    return EXIT_FAILURE;
  }
  std::cout << "all OAT audit tests passed\n";
  return EXIT_SUCCESS;
}
