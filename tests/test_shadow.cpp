#include "pdfsec/pdfsec.hpp"
#include "pdf_fixture.hpp"
#include "test_framework.hpp"
#include "test_helpers.hpp"

#include <cstdio>

using namespace pdfsec;
using namespace pdfsec_test;

namespace {

Report verify_attack(const std::vector<std::uint8_t>& bytes) {
  // Even an "accept everything" PKCS#7 callback must not rescue a structural
  // shadow attack: the library gate rejects it before/independent of crypto.
  return verify_pdf(bytes.data(), bytes.size(), accept_all_options());
}

void print_on_failure(const Report& report) {
  if (!report.ok()) std::printf("%s\n", report.summary().c_str());
}

}  // namespace

PDFSEC_TEST(shadow_overwrite_pages_tree_rejected) {
  FixtureInfo fixture = build_fixture(Scenario::Single);
  std::vector<std::uint8_t> attack = append_pages_overwrite(fixture);

  Report report = verify_attack(attack);
  print_on_failure(report);

  CHECK(!report.ok());
  CHECK(report.has_code(FindingCode::ShadowPagesOverwritten));
}

PDFSEC_TEST(shadow_overwrite_root_catalog_rejected) {
  FixtureInfo fixture = build_fixture(Scenario::Single);
  std::vector<std::uint8_t> attack = append_root_overwrite(fixture);

  Report report = verify_attack(attack);
  print_on_failure(report);

  CHECK(!report.ok());
  CHECK(report.has_code(FindingCode::ShadowRootChanged));
}

PDFSEC_TEST(shadow_overwrite_page_contents_stream_rejected) {
  FixtureInfo fixture = build_fixture(Scenario::Single);
  std::vector<std::uint8_t> attack = append_contents_overwrite(fixture);

  Report report = verify_attack(attack);
  print_on_failure(report);

  CHECK(!report.ok());
  CHECK(report.has_code(FindingCode::ShadowPageContentsOverwritten));
}

PDFSEC_TEST(shadow_overwrite_form_xobject_rejected) {
  FixtureInfo fixture = build_fixture(Scenario::Single);
  std::vector<std::uint8_t> attack = append_xobject_overwrite(fixture);

  Report report = verify_attack(attack);
  print_on_failure(report);

  CHECK(!report.ok());
  CHECK(report.has_code(FindingCode::ShadowXObjectOverwritten));
}

PDFSEC_TEST(shadow_tamper_acroform_amount_field_rejected) {
  FixtureInfo fixture = build_fixture(Scenario::Single);
  std::vector<std::uint8_t> attack = append_amount_field_tamper(fixture);

  Report report = verify_attack(attack);
  print_on_failure(report);

  CHECK(!report.ok());
  CHECK(report.has_code(FindingCode::ShadowFieldOverwritten));
}

PDFSEC_TEST(shadow_hide_annotation_layer_rejected) {
  FixtureInfo fixture = build_fixture(Scenario::Single);
  std::vector<std::uint8_t> attack = append_hide_annotation(fixture);

  Report report = verify_attack(attack);
  print_on_failure(report);

  CHECK(!report.ok());
  CHECK(report.has_code(FindingCode::ShadowAnnotIllegalAddition));
  CHECK(report.has_code(FindingCode::ShadowUnexpectedObjectAddition));
}

PDFSEC_TEST(shadow_attacks_also_blocked_after_double_sign) {
  // The second signature does not shield later shadow revisions: an attack
  // appended after the double-sign state must still be audited against the
  // earliest signed snapshot.
  FixtureInfo fixture = build_fixture(Scenario::Double);
  std::vector<std::uint8_t> attack = append_contents_overwrite(fixture);

  Report report = verify_attack(attack);
  print_on_failure(report);

  CHECK(!report.ok());
  CHECK(report.has_code(FindingCode::ShadowPageContentsOverwritten));
}

PDFSEC_TEST(legitimate_second_signature_remainspass_with_shadow_audit) {
  // Control case: the compliant double-sign file exercises exactly the
  // whitelisted page/AcroForm append operations and must stay green.
  FixtureInfo fixture = build_fixture(Scenario::Double);
  Report report = verify_attack(fixture.bytes);
  print_on_failure(report);

  CHECK(report.ok());
  CHECK_EQ(report.findings.size(), 0U);
}
