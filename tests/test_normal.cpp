#include "iso9660scan/iso9660_scan.hpp"

#include "sample_scenarios.hpp"
#include "test_util.hpp"

using namespace iso9660scan;
using namespace iso9660test;

TEST_CASE(normal_image_is_clean_and_parses_pvd_svd) {
    const std::vector<std::uint8_t> image = make_normal_image();
    ScanResult result = scan_bytes(image);

    CHECK(result.scanned);
    CHECK(result.iso9660_detected);
    CHECK_EQ(result.volumes.size(), 2u);
    CHECK_EQ(result.volumes[0].type_code, 1);
    CHECK_EQ(result.volumes[1].type_code, 2);
    CHECK_EQ(result.volumes[0].volume_id, "TESTVOL");
    CHECK_EQ(result.volumes[1].volume_id, "TESTVOL-SVD");
    CHECK_EQ(result.sector_size, 2048u);

    // Coverage: PVD+SVD each parse L/M path tables; tree + CE chain expanded.
    CHECK_EQ(result.path_table_records, 8u);  // PVD + SVD each parse L and M tables
    CHECK_EQ(result.directory_records_parsed, 9u);
    CHECK_EQ(result.susp_entries_parsed, 7u);
    CHECK_EQ(result.ce_entries_found, 2u);
    CHECK_EQ(result.ce_windows_expanded, 2u);
    CHECK_EQ(result.nm_entries_found, 2u);
    CHECK_EQ(result.sl_entries_found, 1u);
    CHECK_EQ(result.cl_entries_found, 0u);
    CHECK_EQ(result.pl_entries_found, 0u);
    CHECK_EQ(result.re_entries_found, 0u);
    CHECK(result.directories_visited >= 2u);
    CHECK(!result.truncated_by_budget);

    testutil::require_clean(result);

    const std::string json = result.to_json();
    CHECK(json.find("\"iso9660_detected\": true") != std::string::npos);
    const std::string report = result.report_text();
    CHECK(report.find("ISO 9660 / Rock Ridge static scan report") != std::string::npos);
}

TEST_CASE(scan_buffer_pointer_and_file_entrypoints) {
    const std::vector<std::uint8_t> image = make_normal_image();
    ScanResult by_pointer = scan_buffer(image.data(), image.size());
    testutil::require_clean(by_pointer);

    const std::string path = testutil::temp_path("iso9660_scan_normal.iso");
    testutil::write_file(path, image);
    ScanResult from_file = scan_file(path);
    CHECK(from_file.scanned);
    testutil::require_clean(from_file);

    ScanResult missing = scan_file(testutil::temp_path("does-not-exist-iso9660.bin"));
    CHECK(!missing.scanned);
    CHECK(missing.has_rule(rule::kFileReadError));
}

