#include "pdfsec/pdfsec.hpp"
#include "pdf_fixture.hpp"
#include "test_framework.hpp"
#include "test_helpers.hpp"

#include <cstdlib>
#include <fstream>
#include <string>

using namespace pdfsec;
using namespace pdfsec_test;

PDFSEC_TEST(verify_pdf_file_roundtrip) {
  FixtureInfo fixture = build_fixture(Scenario::Single);

  std::string directory;
  if (const char* tmp = std::getenv("TMPDIR"); tmp != nullptr) {
    directory = tmp;
    if (!directory.empty() && directory.back() != '/') directory += '/';
  }
  const std::string path = directory + "pdfsec_unit_sample.pdf";
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    CHECK(output.good());
    output.write(reinterpret_cast<const char*>(fixture.bytes.data()),
                 static_cast<std::streamsize>(fixture.bytes.size()));
  }

  Report report = verify_pdf_file(path, accept_all_options());
  if (!report.ok()) {
    std::printf("%s\n", report.summary().c_str());
  }
  CHECK(report.ok());
  CHECK_EQ(report.signatures.size(), 1U);
}

PDFSEC_TEST(finding_code_names_and_summary) {
  CHECK(std::string(finding_code_name(FindingCode::PrevChainCycle)) ==
        "PrevChainCycle");
  CHECK(std::string(severity_name(Severity::Critical)) == "CRITICAL");

  FixtureInfo fixture = build_fixture(Scenario::Single);
  std::vector<std::uint8_t> attacked =
      attack_br_first_offset_nonzero(fixture);
  Report report = verify_pdf(attacked.data(), attacked.size());
  const std::string summary = report.summary();
  CHECK(summary.find("REJECT") != std::string::npos);
  CHECK(summary.find("ByteRangeStartNotZero") != std::string::npos);

  Report good = verify_pdf(fixture.bytes.data(), fixture.bytes.size());
  CHECK(good.summary().find("PASS") != std::string::npos);
}
