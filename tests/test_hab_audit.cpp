#include "hab_audit/hab_audit.hpp"
#include "image_factory.hpp"

#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void expect_true(bool condition, const char* expression, const char* file,
                 int line) {
  if (!condition) {
    std::cerr << "CHECK FAILED: " << expression << " at " << file << ':'
              << line << '\n';
    ++g_failures;
  }
}

void print_findings(const habaudit::AuditReport& report) {
  for (const habaudit::Finding& finding : report.findings) {
    std::cerr << "  [" << static_cast<int>(finding.severity) << "] "
              << finding.code << ": " << finding.message
              << " (offset=" << finding.image_offset
              << ", address=0x" << std::hex << finding.physical_address
              << std::dec << ")\n";
  }
}

#define EXPECT_TRUE(condition) \
  expect_true(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define EXPECT_EQ(actual, expected)                                        \
  do {                                                                     \
    const auto actual_value = (actual);                                    \
    const auto expected_value = (expected);                                \
    if (!(actual_value == expected_value)) {                               \
      std::cerr << "CHECK FAILED: " #actual " == " #expected " at "       \
                << __FILE__ << ':' << __LINE__ << " (" << actual_value      \
                << " != " << expected_value << ")\n";                      \
      ++g_failures;                                                       \
    }                                                                      \
  } while (0)

bool audit_accepted(const habaudit_test::BuiltImage& built,
                    const habaudit_test::FixtureConfig& config) {
  habaudit::Policy policy = habaudit_test::make_test_policy(built, config);
  habaudit::AuditReport report = habaudit::audit_image(built.image, policy);
  if (!report.accepted) {
    std::cerr << "Unexpected audit rejection:\n";
    print_findings(report);
  }
  return report.accepted;
}

void test_sha256_known_answer() {
  const std::vector<std::uint8_t> abc = {'a', 'b', 'c'};
  const auto digest = habaudit::sha256(abc);
  EXPECT_EQ(habaudit::to_hex(digest),
            std::string("ba7816bf8f01cfea414140de5dae2223b00"
                        "361a396177a9cb410ff61f20015ad"));
  const auto empty_digest = habaudit::sha256(std::vector<std::uint8_t>{});
  EXPECT_EQ(habaudit::to_hex(empty_digest),
            std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca"
                        "495991b7852b855"));

  std::array<std::uint8_t, 32> other{};
  other[0] = digest[0] ^ 1;
  EXPECT_TRUE(habaudit::constant_time_equal(digest, digest));
  EXPECT_TRUE(!habaudit::constant_time_equal(digest, other));
}

void test_compliant_image_accepts() {
  habaudit_test::FixtureConfig config;
  habaudit_test::BuiltImage built = habaudit_test::build_fixture(config);
  habaudit::Policy policy = habaudit_test::make_test_policy(built, config);
  habaudit::AuditReport report = habaudit::audit_image(built.image, policy);

  if (!report.accepted) {
    std::cerr << "Compliant fixture was rejected:\n";
    print_findings(report);
  }
  EXPECT_TRUE(report.accepted);
  EXPECT_EQ(report.ivt.tag, habaudit::IVT_TAG);
  EXPECT_EQ(report.ivt.header_length, habaudit::IVT_HEADER_LENGTH);
  EXPECT_TRUE(report.ivt.version >= 0x40 && report.ivt.version <= 0x43);
  EXPECT_EQ(report.ivt.self, habaudit_test::kPhysicalBase);
  EXPECT_TRUE(report.has_boot_data);
  EXPECT_EQ(report.boot_data.start, habaudit_test::kPhysicalBase);
  EXPECT_EQ(report.boot_data.length, habaudit_test::kImageSize);

  EXPECT_TRUE(report.has_dcd);
  EXPECT_EQ(report.dcd.writes.size(), 1u);
  EXPECT_EQ(report.dcd.checks.size(), 1u);
  EXPECT_EQ(report.dcd.commands.size(), 3u);
  EXPECT_EQ(report.dcd.writes.front().width, 4u);
  EXPECT_EQ(report.dcd.writes.front().address, 0x020E0004u);

  EXPECT_TRUE(report.has_csf);
  EXPECT_EQ(report.csf.srk_tables.size(), 1u);
  EXPECT_TRUE(habaudit::constant_time_equal(
      report.srk_digest, built.srk_hash));
  EXPECT_TRUE(report.srk_hash_matches);
  EXPECT_EQ(report.csf.authenticate_data.size(), 1u);
  EXPECT_EQ(report.csf.authenticate_data.front().blocks.size(), 2u);
  EXPECT_TRUE(report.coverage.complete);
  EXPECT_EQ(report.coverage.gaps.size(), 0u);
  EXPECT_TRUE(report.signature_verified);
}

void test_signature_gap_injection_rejected() {
  habaudit_test::FixtureConfig config;
  config.inject_coverage_gap = true;
  habaudit_test::BuiltImage built = habaudit_test::build_fixture(config);
  habaudit::Policy policy = habaudit_test::make_test_policy(built, config);
  habaudit::AuditReport report = habaudit::audit_image(built.image, policy);

  EXPECT_TRUE(!report.accepted);
  EXPECT_TRUE(habaudit_test::has_finding_code(report,
                                              "COVERAGE_UNSIGNED_GAP"));
  EXPECT_EQ(report.coverage.gaps.size(), 1u);
  EXPECT_EQ(report.coverage.gaps.front().file_offset,
            built.coverage_gap_offset);
  EXPECT_EQ(report.coverage.gaps.front().length,
            built.coverage_gap_length);
  EXPECT_TRUE(report.signature_verified);
}

void test_dcd_out_of_bounds_write_rejected() {
  habaudit_test::FixtureConfig config;
  config.include_ocotp_write = true;
  habaudit_test::BuiltImage built = habaudit_test::build_fixture(config);
  habaudit::Policy policy = habaudit_test::make_test_policy(built, config);
  habaudit::AuditReport report = habaudit::audit_image(built.image, policy);

  EXPECT_TRUE(!report.accepted);
  EXPECT_TRUE(habaudit_test::has_finding_code(
      report, "DCD_WRITE_OUTSIDE_WHITELIST"));
  EXPECT_TRUE(habaudit_test::has_finding_code(
      report, "DCD_SENSITIVE_CONTROLLER"));

  bool found_ocotp_write = false;
  for (const habaudit::DcdWriteInfo& write : report.dcd.writes) {
    if (write.address == 0x021BC000u && write.width == 4u) {
      found_ocotp_write = true;
    }
  }
  EXPECT_TRUE(found_ocotp_write);
}

void test_dcd_alignment_rejected() {
  habaudit_test::FixtureConfig config;
  config.dcd_misaligned = true;
  habaudit_test::BuiltImage built = habaudit_test::build_fixture(config);
  habaudit::Policy policy = habaudit_test::make_test_policy(built, config);
  habaudit::AuditReport report = habaudit::audit_image(built.image, policy);

  EXPECT_TRUE(!report.accepted);
  EXPECT_TRUE(habaudit_test::has_finding_code(report,
                                              "DCD_ALIGNMENT_INVALID"));
  EXPECT_TRUE(report.signature_verified);
}

void test_revoked_srk_rejected() {
  habaudit_test::FixtureConfig config;
  habaudit_test::BuiltImage built = habaudit_test::build_fixture(config);
  habaudit::Policy policy = habaudit_test::make_test_policy(built, config);
  policy.revoked_srk_indices.push_back(0);

  habaudit::AuditReport report = habaudit::audit_image(built.image, policy);
  EXPECT_TRUE(!report.accepted);
  EXPECT_TRUE(habaudit_test::has_finding_code(report,
                                              "SRK_INDEX_REVOKED"));
  EXPECT_TRUE(report.srk_hash_matches);
}

void test_closed_unlock_rejected() {
  habaudit_test::FixtureConfig config;
  config.closed_lifecycle = true;
  config.include_unlock = true;
  habaudit_test::BuiltImage built = habaudit_test::build_fixture(config);
  habaudit::Policy policy = habaudit_test::make_test_policy(built, config);
  habaudit::AuditReport report = habaudit::audit_image(built.image, policy);

  EXPECT_TRUE(!report.accepted);
  EXPECT_TRUE(habaudit_test::has_finding_code(
      report, "CSF_UNLOCK_IN_CLOSED"));
  EXPECT_EQ(report.csf.unlock_offsets.size(), 1u);
}

void test_closed_clean_image_accepted() {
  habaudit_test::FixtureConfig config;
  config.closed_lifecycle = true;
  habaudit_test::BuiltImage built = habaudit_test::build_fixture(config);
  EXPECT_TRUE(audit_accepted(built, config));
}

void test_open_unlock_is_only_informational() {
  habaudit_test::FixtureConfig config;
  config.include_unlock = true;
  habaudit_test::BuiltImage built = habaudit_test::build_fixture(config);
  habaudit::Policy policy = habaudit_test::make_test_policy(built, config);
  habaudit::AuditReport report = habaudit::audit_image(built.image, policy);

  EXPECT_TRUE(report.accepted);
  EXPECT_EQ(report.csf.unlock_offsets.size(), 1u);
  EXPECT_TRUE(habaudit_test::has_finding_code(report,
                                              "CSF_UNLOCK_IN_OPEN"));
}

void test_bad_srk_hash_rejected() {
  habaudit_test::FixtureConfig config;
  habaudit_test::BuiltImage built = habaudit_test::build_fixture(config);
  habaudit::Policy policy = habaudit_test::make_test_policy(built, config);
  policy.srk_hash[0] ^= 0x01u;

  habaudit::AuditReport report = habaudit::audit_image(built.image, policy);
  EXPECT_TRUE(!report.accepted);
  EXPECT_TRUE(habaudit_test::has_finding_code(report, "SRK_HASH_MISMATCH"));
  EXPECT_TRUE(!report.srk_hash_matches);
}

void test_forged_srk_index_rejected() {
  habaudit_test::FixtureConfig config;
  config.selected_srk_index = 4;
  habaudit_test::BuiltImage built = habaudit_test::build_fixture(config);
  habaudit::Policy policy = habaudit_test::make_test_policy(built, config);
  habaudit::AuditReport report = habaudit::audit_image(built.image, policy);

  EXPECT_TRUE(!report.accepted);
  EXPECT_TRUE(habaudit_test::has_finding_code(report,
                                              "SRK_INDEX_OUT_OF_RANGE"));
}

void test_tampered_payload_signature_rejected() {
  habaudit_test::FixtureConfig config;
  habaudit_test::BuiltImage built = habaudit_test::build_fixture(config);
  std::vector<std::uint8_t> tampered = built.image;
  tampered[100] ^= 0x01u;

  habaudit::Policy policy = habaudit_test::make_test_policy(built, config);
  habaudit::AuditReport report = habaudit::audit_image(tampered, policy);
  EXPECT_TRUE(!report.accepted);
  EXPECT_TRUE(habaudit_test::has_finding_code(
      report, "SIGNATURE_VERIFICATION_FAILED"));
  EXPECT_TRUE(!report.signature_verified);
}

void test_corrupt_embedded_signature_rejected() {
  habaudit_test::FixtureConfig config;
  config.corrupt_signature = true;
  habaudit_test::BuiltImage built = habaudit_test::build_fixture(config);
  EXPECT_TRUE(!audit_accepted(built, config));

  habaudit::Policy policy = habaudit_test::make_test_policy(built, config);
  habaudit::AuditReport report = habaudit::audit_image(built.image, policy);
  EXPECT_TRUE(habaudit_test::has_finding_code(
      report, "SIGNATURE_VERIFICATION_FAILED"));
}

void test_truncated_ivt_rejected() {
  const std::vector<std::uint8_t> truncated(16, 0);
  habaudit::Policy policy;
  policy.require_signature_verifier = false;
  habaudit::AuditReport report = habaudit::audit_image(truncated, policy);
  EXPECT_TRUE(!report.accepted);
  EXPECT_TRUE(habaudit_test::has_finding_code(report, "IVT_TRUNCATED"));
}

using TestFunction = void (*)();

struct TestCase {
  const char* name;
  TestFunction function;
};

}  // namespace

int main() {
  const TestCase tests[] = {
      {"sha256_known_answer", test_sha256_known_answer},
      {"compliant_image_accepts", test_compliant_image_accepts},
      {"signature_gap_injection_rejected",
       test_signature_gap_injection_rejected},
      {"dcd_out_of_bounds_write_rejected",
       test_dcd_out_of_bounds_write_rejected},
      {"dcd_alignment_rejected", test_dcd_alignment_rejected},
      {"revoked_srk_rejected", test_revoked_srk_rejected},
      {"closed_unlock_rejected", test_closed_unlock_rejected},
      {"closed_clean_image_accepted", test_closed_clean_image_accepted},
      {"open_unlock_is_only_informational",
       test_open_unlock_is_only_informational},
      {"bad_srk_hash_rejected", test_bad_srk_hash_rejected},
      {"forged_srk_index_rejected", test_forged_srk_index_rejected},
      {"tampered_payload_signature_rejected",
       test_tampered_payload_signature_rejected},
      {"corrupt_embedded_signature_rejected",
       test_corrupt_embedded_signature_rejected},
      {"truncated_ivt_rejected", test_truncated_ivt_rejected},
  };

  for (const TestCase& test : tests) {
    const int before = g_failures;
    std::cout << "[ RUN      ] " << test.name << '\n';
    test.function();
    if (g_failures == before) {
      std::cout << "[       OK ] " << test.name << '\n';
    } else {
      std::cout << "[  FAILED  ] " << test.name << '\n';
    }
  }

  if (g_failures != 0) {
    std::cerr << g_failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "All " << sizeof(tests) / sizeof(tests[0])
            << " HABv4 audit test groups passed\n";
  return 0;
}
