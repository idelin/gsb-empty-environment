#include "pdfsec/pdfsec.hpp"
#include "pdf_fixture.hpp"
#include "test_framework.hpp"
#include "test_helpers.hpp"

#include <cstdio>

using namespace pdfsec;
using namespace pdfsec_test;

namespace {

void print_report_on_failure(const Report& report) {
  if (!report.ok()) {
    std::printf("%s\n", report.summary().c_str());
  }
}

}  // namespace

PDFSEC_TEST(single_sign_compliant_pdf_passes) {
  FixtureInfo fixture = build_fixture(Scenario::Single);
  int callback_calls = 0;

  Report report = verify_pdf(fixture.bytes.data(), fixture.bytes.size(),
                             accept_all_options(&callback_calls));
  print_report_on_failure(report);

  CHECK(report.ok());
  CHECK(report.structure_ok);
  CHECK(report.crypto_ok);
  CHECK_EQ(report.revision_count, 2);
  CHECK_EQ(report.signatures.size(), 1U);
  CHECK_EQ(callback_calls, 1);
  CHECK_EQ(report.findings.size(), 0U);

  const SignatureRecord& signature = report.signatures[0];
  CHECK(signature.geometry_valid);
  CHECK(signature.crypto_checked);
  CHECK(signature.crypto_ok);
  CHECK_EQ(signature.revision, 1);
  CHECK_EQ(signature.signature_object, fixture.sig1_obj);
  CHECK_EQ(signature.field_object, fixture.widget1_obj);
  CHECK_EQ(signature.contents.size(), 256U);

  const SigInfo& expected = fixture.sigs[0];
  CHECK_EQ(signature.byte_range[0], 0);
  CHECK_EQ(static_cast<std::size_t>(signature.byte_range[1]),
           expected.contents_open);
  CHECK_EQ(static_cast<std::size_t>(signature.byte_range[2]),
           expected.contents_close + 1);
  CHECK_EQ(static_cast<std::size_t>(signature.byte_range[2] +
                                    signature.byte_range[3]),
           expected.eof_end);
}

PDFSEC_TEST(single_sign_structural_only_without_callback) {
  FixtureInfo fixture = build_fixture(Scenario::Single);

  Report report = verify_pdf(fixture.bytes.data(), fixture.bytes.size());
  print_report_on_failure(report);

  CHECK(report.structure_ok);
  CHECK(report.crypto_ok);  // crypto is optional unless required
  CHECK_EQ(report.signatures.size(), 1U);
  CHECK(!report.signatures[0].crypto_checked);
  CHECK(report.signatures[0].geometry_valid);
}

PDFSEC_TEST(crypto_required_without_callback_is_rejected) {
  FixtureInfo fixture = build_fixture(Scenario::Single);
  Options options;
  options.crypto_required = true;

  Report report = verify_pdf(fixture.bytes.data(), fixture.bytes.size(),
                             options);

  CHECK(!report.ok());
  CHECK(report.structure_ok);
  CHECK(!report.crypto_ok);
  CHECK(report.has_code(FindingCode::CryptoCallbackMissing));
}

PDFSEC_TEST(crypto_callback_failure_rejects) {
  FixtureInfo fixture = build_fixture(Scenario::Single);
  Report report = verify_pdf(fixture.bytes.data(), fixture.bytes.size(),
                             accept_all_options(nullptr, false));

  CHECK(report.structure_ok);
  CHECK(!report.crypto_ok);
  CHECK(!report.ok());
  CHECK(report.has_code(FindingCode::CryptoCallbackFailed));
}

PDFSEC_TEST(double_sign_incremental_pdf_passes) {
  FixtureInfo fixture = build_fixture(Scenario::Double);
  int callback_calls = 0;

  Report report = verify_pdf(fixture.bytes.data(), fixture.bytes.size(),
                             accept_all_options(&callback_calls));
  print_report_on_failure(report);

  CHECK(report.ok());
  CHECK_EQ(report.revision_count, 3);
  CHECK_EQ(report.signatures.size(), 2U);
  CHECK_EQ(callback_calls, 2);
  CHECK_EQ(report.findings.size(), 0U);

  for (std::size_t i = 0; i < report.signatures.size(); ++i) {
    const SignatureRecord& signature = report.signatures[i];
    const SigInfo& expected = fixture.sigs[i];
    CHECK(signature.geometry_valid);
    CHECK(signature.crypto_checked);
    CHECK(signature.crypto_ok);
    CHECK_EQ(signature.revision, expected.revision);
    CHECK_EQ(signature.signature_object, expected.sig_object);
    CHECK_EQ(static_cast<std::size_t>(signature.byte_range[2] +
                                      signature.byte_range[3]),
             expected.eof_end);
  }

  // The first signature must be anchored to the first signing revision's
  // %%EOF, not to the final file end after the second signature.
  CHECK_NE(report.signatures[0].revision_eof_end,
           report.signatures[1].revision_eof_end);
}

PDFSEC_TEST(double_sign_plus_dss_additive_revision_passes) {
  FixtureInfo fixture = build_fixture(Scenario::DoubleDss);
  int callback_calls = 0;

  Report report = verify_pdf(fixture.bytes.data(), fixture.bytes.size(),
                             accept_all_options(&callback_calls));
  print_report_on_failure(report);

  CHECK(report.ok());
  CHECK_EQ(report.revision_count, 4);
  CHECK_EQ(report.signatures.size(), 2U);
  CHECK_EQ(callback_calls, 2);
  CHECK(!report.has_code(FindingCode::ShadowRootChanged));
  CHECK(!report.has_code(FindingCode::ShadowUnexpectedObjectAddition));
}

PDFSEC_TEST(xref_stream_revision_parses_and_passes) {
  FixtureInfo fixture = build_fixture(Scenario::SingleXrefStream);
  int callback_calls = 0;

  Report report = verify_pdf(fixture.bytes.data(), fixture.bytes.size(),
                             accept_all_options(&callback_calls));
  print_report_on_failure(report);

  CHECK(report.ok());
  CHECK_EQ(report.revision_count, 2);
  CHECK_EQ(report.signatures.size(), 1U);
  CHECK_EQ(callback_calls, 1);
  CHECK(report.signatures[0].geometry_valid);
  CHECK(!report.has_code(FindingCode::XrefStreamInvalid));
  CHECK(!report.has_code(FindingCode::StartxrefTargetInvalid));
  CHECK(!report.has_code(FindingCode::PrevChainDisconnected));
}

PDFSEC_TEST(document_timestamp_revision_is_whitelisted) {
  FixtureInfo fixture = build_fixture(Scenario::SinglePlusTimestamp);
  int callback_calls = 0;

  Report report = verify_pdf(fixture.bytes.data(), fixture.bytes.size(),
                             accept_all_options(&callback_calls));
  print_report_on_failure(report);

  CHECK(report.ok());
  CHECK_EQ(report.revision_count, 3);
  CHECK_EQ(report.signatures.size(), 2U);
  CHECK_EQ(callback_calls, 2);
  CHECK(report.signatures[1].geometry_valid);
  CHECK(!report.has_code(FindingCode::ShadowUnexpectedObjectAddition));
  CHECK(!report.has_code(FindingCode::ShadowAnnotIllegalAddition));
}

PDFSEC_TEST(prev_chain_cycle_is_rejected) {
  FixtureInfo fixture = build_fixture(Scenario::Double);
  std::vector<std::uint8_t> attacked = attack_prev_cycle(fixture);

  Report report = verify_pdf(attacked.data(), attacked.size(),
                             accept_all_options());
  print_report_on_failure(report);

  CHECK(!report.structure_ok);
  CHECK(report.has_code(FindingCode::PrevChainCycle));
  CHECK(!report.ok());
}

PDFSEC_TEST(startxref_out_of_bounds_is_rejected) {
  FixtureInfo fixture = build_fixture(Scenario::Single);
  std::vector<std::uint8_t> attacked =
      attack_startxref_out_of_bounds(fixture);

  Report report = verify_pdf(attacked.data(), attacked.size());
  print_report_on_failure(report);

  CHECK(report.has_code(FindingCode::StartxrefOutOfBounds));
  CHECK(!report.structure_ok);
}

PDFSEC_TEST(missing_eof_marker_is_rejected) {
  FixtureInfo fixture = build_fixture(Scenario::Single);
  // Keep only the file header and the first objects: no %%EOF survives.
  const std::size_t prefix_length = 256;
  CHECK(fixture.bytes.size() > prefix_length);
  std::vector<std::uint8_t> truncated(fixture.bytes.begin(),
                                      fixture.bytes.begin() +
                                          static_cast<std::ptrdiff_t>(
                                              prefix_length));
  Report report = verify_pdf(truncated.data(), truncated.size());

  CHECK(!report.structure_ok);
  CHECK(report.has_code(FindingCode::MissingEofMarker) ||
        report.has_code(FindingCode::StartxrefNotFound));
}

PDFSEC_TEST(non_pdf_input_is_rejected) {
  const char garbage[] = "this is not a pdf document at all";
  Report report = verify_pdf(reinterpret_cast<const std::uint8_t*>(garbage),
                             sizeof(garbage) - 1);
  CHECK(report.has_code(FindingCode::NotPdf));
  CHECK(!report.ok());

  Report empty = verify_pdf(nullptr, 0);
  CHECK(empty.has_code(FindingCode::NotPdf));
}

PDFSEC_TEST(nonexistent_file_is_rejected) {
  Report report = verify_pdf_file(
      "/nonexistent/pdfsec-does-not-exist-"
      "0123456789abcdef.pdf");
  CHECK(report.has_code(FindingCode::NotPdf));
  CHECK(!report.ok());
}
