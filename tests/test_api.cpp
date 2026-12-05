#include "iso9660scan/iso9660_scan.hpp"

#include "sample_scenarios.hpp"
#include "test_util.hpp"

using namespace iso9660scan;
using namespace iso9660test;

TEST_CASE(json_and_text_reports_contain_rules_and_locations) {
    const std::vector<std::uint8_t> image = make_ce_cycle_image();
    ScanResult result = scan_bytes(image);

    const std::string json = result.to_json();
    CHECK(json.find("\"rule\": \"ISO9660-CE-CYCLE\"") != std::string::npos);
    CHECK(json.find("\"severity\": \"CRITICAL\"") != std::string::npos);
    CHECK(json.find("\"image_offset\"") != std::string::npos);

    const std::string report = result.report_text();
    CHECK(report.find("ISO9660-CE-CYCLE") != std::string::npos);
    CHECK(report.find("CRITICAL") != std::string::npos);
    CHECK(report.find("offset=0x") != std::string::npos);
}

TEST_CASE(ce_hop_budget_is_enforced) {
    const std::vector<std::uint8_t> image = make_ce_cycle_image();
    ScanOptions options;
    options.max_ce_hops = 1;
    ScanResult result = scan_bytes(image, options);
    CHECK(result.scanned);
    CHECK(result.truncated_by_budget);
    CHECK(result.has_rule(rule::kScanBudget));
}

TEST_CASE(disabling_overlap_and_ce_follow_changes_analysis) {
    const std::vector<std::uint8_t> overlap = make_overlap_image();
    ScanOptions no_overlap;
    no_overlap.analyze_sector_overlap = false;
    ScanResult result = scan_bytes(overlap, no_overlap);
    CHECK_EQ(result.count_rule(rule::kSectorOverlap), 0u);
    // Malformed-stream findings from the padded overlap sample remain.
    CHECK(result.scanned);

    const std::vector<std::uint8_t> ce = make_ce_cycle_image();
    ScanOptions no_ce;
    no_ce.follow_ce_continuation = false;
    ScanResult ce_result = scan_bytes(ce, no_ce);
    CHECK_EQ(ce_result.count_rule(rule::kCeCycle), 0u);
    CHECK_EQ(ce_result.ce_windows_expanded, 0u);
}

TEST_CASE(severity_helpers_behave) {
    CHECK(std::string(severity_name(Severity::Critical)) == "CRITICAL");
    CHECK(std::string(severity_name(Severity::Info)) == "INFO");

    ScanResult result;
    CHECK(result.clean());
    result.findings.emplace_back(rule::kCeCycle, Severity::Critical, "x");
    CHECK(!result.clean());
    CHECK(result.has_severity_at_least(Severity::High));
    CHECK_EQ(result.count_severity(Severity::Critical), 1u);
}
