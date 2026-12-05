#include "iso9660scan/iso9660_scan.hpp"

#include "sample_scenarios.hpp"
#include "test_util.hpp"

using namespace iso9660scan;
using namespace iso9660test;

TEST_CASE(benign_relocation_cl_pl_re_is_not_a_cycle) {
    const std::vector<std::uint8_t> image = make_reloc_benign_image();
    ScanResult result = scan_bytes(image);
    CHECK(result.scanned);
    CHECK_EQ(result.cl_entries_found, 1u);
    CHECK_EQ(result.pl_entries_found, 1u);
    CHECK_EQ(result.re_entries_found, 1u);
    CHECK_EQ(result.count_rule(rule::kRelocCycle), 0u);
    CHECK_EQ(result.count_rule(rule::kDirGraphCycle), 0u);
    CHECK_EQ(result.count_rule(rule::kSectorOverlap), 0u);
    testutil::require_clean(result);
}

TEST_CASE(relocation_sample_reports_coverage_counters) {
    const std::vector<std::uint8_t> image = make_reloc_benign_image();
    ScanResult result = scan_bytes(image);
    // Root (32) and relocated directory (70) are both visited once.
    CHECK_EQ(result.directories_visited, 2u);
    CHECK_EQ(result.directory_records_parsed, 6u);
    CHECK_EQ(result.susp_entries_parsed, 4u);
}
