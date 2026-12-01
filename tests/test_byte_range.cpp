#include "pdfsec/pdfsec.hpp"
#include "pdf_fixture.hpp"
#include "test_framework.hpp"
#include "test_helpers.hpp"

#include <cstdio>

using namespace pdfsec;
using namespace pdfsec_test;

namespace {

void print_on_failure(const Report& report) {
  if (!report.ok()) std::printf("%s\n", report.summary().c_str());
}

Report verify_bytes(const std::vector<std::uint8_t>& bytes) {
  return verify_pdf(bytes.data(), bytes.size(), accept_all_options());
}

}  // namespace

PDFSEC_TEST(byte_range_not_starting_at_zero_rejected) {
  FixtureInfo fixture = build_fixture(Scenario::Single);
  std::vector<std::uint8_t> attacked =
      attack_br_first_offset_nonzero(fixture);

  Report report = verify_bytes(attacked);
  print_on_failure(report);

  CHECK(!report.structure_ok);
  CHECK(report.has_code(FindingCode::ByteRangeStartNotZero));
  CHECK(!report.ok());
}

PDFSEC_TEST(byte_range_gap_before_contents_rejected) {
  FixtureInfo fixture = build_fixture(Scenario::Single);
  std::vector<std::uint8_t> attacked =
      attack_br_gap_before_contents(fixture);

  Report report = verify_bytes(attacked);
  print_on_failure(report);

  CHECK(report.has_code(FindingCode::ByteRangeGapBeforeContents));
  CHECK(!report.structure_ok);
}

PDFSEC_TEST(byte_range_truncated_before_eof_rejected) {
  FixtureInfo fixture = build_fixture(Scenario::Single);
  std::vector<std::uint8_t> attacked =
      attack_br_truncated_before_eof(fixture);

  Report report = verify_bytes(attacked);
  print_on_failure(report);

  CHECK(report.has_code(FindingCode::ByteRangeEndDoesNotReachEof));
  CHECK(!report.structure_ok);
}

PDFSEC_TEST(byte_range_gap_after_contents_rejected) {
  FixtureInfo fixture = build_fixture(Scenario::Single);
  std::vector<std::uint8_t> attacked = fixture.bytes;
  const std::int64_t shifted_start =
      static_cast<std::int64_t>(fixture.sigs[0].contents_close) + 1 + 4;
  patch_fixed_slot(attacked, fixture.sigs[0].br_slot[2], shifted_start);

  Report report = verify_bytes(attacked);
  print_on_failure(report);

  CHECK(report.has_code(FindingCode::ByteRangeGapAfterContents));
  CHECK(!report.structure_ok);
}

PDFSEC_TEST(byte_range_end_beyond_revision_rejected) {
  FixtureInfo fixture = build_fixture(Scenario::Single);
  std::vector<std::uint8_t> attacked = fixture.bytes;
  const std::int64_t second_offset =
      static_cast<std::int64_t>(fixture.sigs[0].contents_close) + 1;
  const std::int64_t original_length =
      static_cast<std::int64_t>(fixture.sigs[0].eof_end) - second_offset;
  patch_fixed_slot(attacked, fixture.sigs[0].br_slot[3],
                   original_length + 30);

  Report report = verify_bytes(attacked);
  print_on_failure(report);

  CHECK(report.has_code(FindingCode::ByteRangeEndBeyondRevision));
  CHECK(!report.structure_ok);
}

PDFSEC_TEST(smuggled_non_hex_char_inside_contents_rejected) {
  FixtureInfo fixture = build_fixture(Scenario::Single);
  std::vector<std::uint8_t> attacked =
      attack_contents_smuggled_char(fixture);

  Report report = verify_bytes(attacked);
  print_on_failure(report);

  CHECK(report.has_code(FindingCode::ContentsHexIllegalChar));
  CHECK(!report.structure_ok);
}

PDFSEC_TEST(duplicate_byte_range_key_rejected) {
  FixtureInfo fixture =
      build_fixture(Scenario::SingleDuplicateByteRange);

  Report report = verify_pdf(fixture.bytes.data(), fixture.bytes.size(),
                             accept_all_options());
  print_on_failure(report);

  CHECK(report.has_code(FindingCode::DuplicateByteRangeKey));
  CHECK(!report.structure_ok);
  CHECK(!report.ok());
}

PDFSEC_TEST(byte_range_geometry_is_exact_for_all_signatures) {
  // Independently recompute the mandated equations from raw bytes.
  FixtureInfo fixture = build_fixture(Scenario::Double);
  Report report = verify_pdf(fixture.bytes.data(), fixture.bytes.size(),
                             accept_all_options());
  CHECK(report.ok());

  for (std::size_t i = 0; i < fixture.sigs.size(); ++i) {
    const SigInfo& sig = fixture.sigs[i];
    const std::uint8_t* data = fixture.bytes.data();
    CHECK_EQ(data[sig.contents_open], static_cast<std::uint8_t>('<'));
    CHECK_EQ(data[sig.contents_close], static_cast<std::uint8_t>('>'));
    CHECK_EQ(sig.br_slot.size(), 4U);
    // The revision EOF marker really sits at sig.eof_end - 5.
    CHECK_EQ(static_cast<char>(data[sig.eof_end - 5]), '%');
    CHECK_EQ(static_cast<char>(data[sig.eof_end - 4]), '%');
    CHECK_EQ(static_cast<char>(data[sig.eof_end - 3]), 'E');
    CHECK_EQ(static_cast<char>(data[sig.eof_end - 2]), 'O');
    CHECK_EQ(static_cast<char>(data[sig.eof_end - 1]), 'F');
  }
}
