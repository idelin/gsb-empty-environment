#include "iso9660scan/iso9660_scan.hpp"

#include "sample_scenarios.hpp"
#include "test_util.hpp"

using namespace iso9660scan;
using namespace iso9660test;

namespace {

ScanResult scan_scenario(const std::vector<std::uint8_t>& image) {
    ScanResult result = scan_bytes(image);
    CHECK(result.scanned);
    CHECK(!result.has_rule(rule::kInternalError));
    return result;
}

const Finding* require_rule(const ScanResult& result, const std::string& rule_id) {
    const Finding* finding = testutil::find_rule(result, rule_id);
    if (finding == nullptr) {
        throw testfw::TestFailure("expected rule " + rule_id + " but got:\n" +
                                   result.report_text());
    }
    return finding;
}

}  // namespace

TEST_CASE(ce_cycle_is_detected_and_localized) {
    const std::vector<std::uint8_t> image = make_ce_cycle_image();
    ScanResult result = scan_scenario(image);

    const Finding* cycle = require_rule(result, rule::kCeCycle);
    CHECK_EQ(result.count_rule(rule::kCeCycle), 1u);
    CHECK(result.ce_windows_expanded >= 2u);
    CHECK(!cycle->locations.empty());
    bool has_offset_location = false;
    for (const SourceLocation& location : cycle->locations) {
        if (location.has_offset && location.image_offset > 0) has_offset_location = true;
    }
    CHECK(has_offset_location);
    const std::string* hops = testutil::evidence_value(*cycle, "ce_hops");
    CHECK(hops != nullptr);
    CHECK(result.has_severity_at_least(Severity::Critical));
}

TEST_CASE(ce_out_of_bounds_window_is_detected) {
    const std::vector<std::uint8_t> image = make_ce_oob_image();
    ScanResult result = scan_scenario(image);

    const Finding* oob = require_rule(result, rule::kCeOob);
    const std::string* end = testutil::evidence_value(*oob, "byte_end");
    const std::string* image_size = testutil::evidence_value(*oob, "image_size");
    CHECK(end != nullptr);
    CHECK(image_size != nullptr);
    CHECK(oob->locations.front().has_offset);
}

TEST_CASE(cl_loop_cycle_is_detected) {
    const std::vector<std::uint8_t> image = make_cl_loop_image();
    ScanResult result = scan_scenario(image);

    const Finding* cycle = require_rule(result, rule::kRelocCycle);
    CHECK_EQ(result.count_rule(rule::kRelocCycle), 1u);
    CHECK_EQ(result.count_rule(rule::kDirGraphCycle), 0u);
    const std::string* uses_cl = testutil::evidence_value(*cycle, "uses_CL");
    CHECK(uses_cl != nullptr && *uses_cl == "true");
    CHECK_EQ(result.directories_visited, 3u);  // each cyclic node expanded once
    CHECK(result.has_severity_at_least(Severity::Critical));
}

TEST_CASE(pl_pointer_loop_is_detected) {
    const std::vector<std::uint8_t> image = make_pl_loop_image();
    ScanResult result = scan_scenario(image);

    const Finding* cycle = require_rule(result, rule::kRelocCycle);
    const std::string* uses_pl = testutil::evidence_value(*cycle, "uses_PL");
    CHECK(uses_pl != nullptr && *uses_pl == "true");
    CHECK_EQ(result.count_rule(rule::kDirGraphCycle), 0u);
}

TEST_CASE(sector_overlap_alias_is_detected) {
    const std::vector<std::uint8_t> image = make_overlap_image();
    ScanResult result = scan_scenario(image);

    CHECK(result.count_rule(rule::kSectorOverlap) >= 2u);
    const Finding* overlap = require_rule(result, rule::kSectorOverlap);
    CHECK(overlap->locations.size() >= 2u);
    const std::string* range = testutil::evidence_value(*overlap, "overlap_sectors");
    CHECK(range != nullptr);
    CHECK(result.has_severity_at_least(Severity::High));
}

TEST_CASE(nm_nul_injection_is_localized_exactly) {
    const std::vector<std::uint8_t> image = make_nm_attacks_image();
    ScanResult result = scan_scenario(image);

    const Finding* nul = require_rule(result, rule::kNmNulInjection);
    CHECK(result.count_rule(rule::kNmNulInjection) >= 1u);
    CHECK(nul->severity == Severity::Critical);

    const std::vector<std::uint8_t> needle = {'e', 'v', 'i', 'l', 0x00, '.', 't', 'x', 't'};
    const auto it = std::search(image.begin(), image.end(), needle.begin(), needle.end());
    CHECK(it != image.end());
    const std::size_t nul_offset = static_cast<std::size_t>(it - image.begin()) + 4;
    bool exact = false;
    for (const Finding& finding : result.findings) {
        if (finding.rule == rule::kNmNulInjection && !finding.locations.empty() &&
            finding.locations[0].has_offset &&
            finding.locations[0].image_offset == nul_offset) {
            exact = true;
        }
    }
    CHECK(exact);

    require_rule(result, rule::kNmPathEscape);
    CHECK(result.count_rule(rule::kNmPathEscape) == 1u);
}

TEST_CASE(sl_parent_escape_is_detected_with_depth) {
    const std::vector<std::uint8_t> image = make_sl_escape_image();
    ScanResult result = scan_scenario(image);

    const Finding* escape = require_rule(result, rule::kSlPathEscape);
    CHECK_EQ(result.count_rule(rule::kSlPathEscape), 1u);
    const std::string* extra = testutil::evidence_value(*escape, "extra_parent_steps");
    CHECK(extra != nullptr && *extra == "2");
    const std::string* target = testutil::evidence_value(*escape, "target");
    CHECK(target != nullptr && target->find("etc/passwd") != std::string::npos);
    CHECK(escape->locations.front().has_offset);
}

TEST_CASE(sl_nul_injection_is_localized_exactly) {
    const std::vector<std::uint8_t> image = make_sl_nul_image();
    ScanResult result = scan_scenario(image);

    const Finding* nul = require_rule(result, rule::kSlNulInjection);
    CHECK(nul->severity == Severity::Critical);
    const std::vector<std::uint8_t> needle = {'a', 'b', 'c', 0x00, 'd', 'e', 'f'};
    const auto it = std::search(image.begin(), image.end(), needle.begin(), needle.end());
    CHECK(it != image.end());
    const std::size_t nul_offset = static_cast<std::size_t>(it - image.begin()) + 3;
    CHECK(!nul->locations.empty());
    CHECK(nul->locations[0].has_offset);
    CHECK_EQ(nul->locations[0].image_offset, static_cast<std::uint64_t>(nul_offset));
}

TEST_CASE(sl_component_length_overrun_is_bounded) {
    const std::vector<std::uint8_t> image = make_sl_component_oob_image();
    ScanResult result = scan_scenario(image);
    const Finding* malformed = require_rule(result, rule::kSuspMalformed);
    CHECK(malformed->severity >= Severity::Medium);
}

TEST_CASE(endian_disguise_fields_are_reported) {
    const std::vector<std::uint8_t> image = make_endian_disguise_image();
    ScanResult result = scan_scenario(image);

    CHECK(result.count_rule(rule::kEndianMismatch) >= 4u);
    const Finding* mismatch = require_rule(result, rule::kEndianMismatch);
    const std::string* field = testutil::evidence_value(*mismatch, "field");
    CHECK(field != nullptr);
    // The scanner still completed and used the LE interpretation safely.
    CHECK(result.directory_records_parsed >= 3u);
}

TEST_CASE(integer_overflow_and_extent_oob_are_reported) {
    const std::vector<std::uint8_t> image = make_integer_overflow_image();
    ScanResult result = scan_scenario(image);

    require_rule(result, rule::kIntegerOverflow);
    require_rule(result, rule::kExtentOob);
    const Finding* overflow = testutil::find_rule(result, rule::kIntegerOverflow);
    const std::string* wrap = testutil::evidence_value(*overflow, "u32_sector_wrap");
    CHECK(wrap != nullptr && *wrap == "true");
}
