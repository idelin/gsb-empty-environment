#include "test_framework.hpp"
#include "samples.hpp"

#include "udif_guard/udif_guard.hpp"

#include <cstdint>
#include <string>

using namespace udif_guard;
using namespace dmgtest;

namespace {

bool report_has_code_name(const AuditReport& report,
                         const std::string& code_name) {
    for (const Finding& finding : report.findings) {
        if (finding_code_name(finding.code) == code_name) return true;
    }
    return false;
}

}  // namespace

TEST_CASE(catalog_all_samples_match_expected_verdict_and_code) {
    const auto& catalog = sample_catalog();
    for (const SampleDef& def : catalog) {
        const std::string name(def.file);
        const std::string sample_name = name.substr(0, name.size() - 4);
        Bytes image = build_sample(sample_name);
        CHECK(!image.empty() || std::string(def.file) == "mal_tiny.dmg");

        AuditOptions options = options_profile(def.profile);
        AuditReport report = audit_image(image, options);

        const bool expect_safe = std::string(def.expectation) == "safe";
        if (report.safe != expect_safe) {
            std::printf("sample %s: expected safe=%d got safe=%d\n", def.file,
                        expect_safe ? 1 : 0, report.safe ? 1 : 0);
            for (const Finding& f : report.findings) {
                std::printf("    [%s] %s: %s\n", severity_name(f.severity),
                            finding_code_name(f.code), f.message.c_str());
            }
        }
        CHECK_EQ(report.safe, expect_safe);

        if (std::string(def.required_code) != "-") {
            CHECK(report_has_code_name(report, def.required_code));
        }
    }
}

TEST_CASE(valid_basic_report_structure_and_tight_budgets) {
    Bytes image = build_valid_basic();
    AuditOptions options = options_profile("tight");
    AuditReport report = audit_image(image, options);

    CHECK(report.safe);
    CHECK_EQ(report.tables.size(), 1u);
    CHECK_EQ(report.sector_bound, 44ULL);
    CHECK(std::string(report.sector_bound_source) == "koly");
    CHECK(report.total_expanded_bytes == 22528ULL);
    CHECK(report.total_compressed_bytes == 2432ULL);
    CHECK(report.total_expansion_ratio > 9.0);
    CHECK(report.total_expansion_ratio < 10.0);
    CHECK(report.error_count() == 0u);
    CHECK(report.summary().find("SAFE") != std::string::npos);

    const std::string text = report_to_text(report);
    CHECK(text.find("UDIF-GUARD AUDIT REPORT") != std::string::npos);
    const std::string json = report_to_json(report);
    CHECK(json.find("\"safe\": true") != std::string::npos);
    CHECK(json.find("\"code\"") == std::string::npos);
}

TEST_CASE(valid_multi_table_adjacent_ranges_do_not_overlap) {
    Bytes image = build_valid_multi_table();
    AuditReport report = audit_image(image, options_profile("tight"));
    CHECK(report.safe);
    CHECK_EQ(report.tables.size(), 2u);
    CHECK(!report.has(FindingCode::SectorIntervalOverlap));
    CHECK(!report.has(FindingCode::PhysicalAliasReuse));
    CHECK_EQ(report.sector_bound, 80ULL);
}

TEST_CASE(budget_options_are_enforced_per_chunk_and_total) {
    // One chunk with ratio 60 (60 sectors * 512 / 512 compressed bytes).
    // It passes a per-block budget of 200 but violates a total budget of 50.
    ImageBuilder builder;
    builder.add_pattern_payload(512, 0x01);
    const std::vector<ChunkSpec> chunks = {
        {kChunkZlib, 0, 60, 0, 512},
    };
    builder.add_mish(build_mish(chunks, 0, 60));
    builder.sector_count = 60;
    Bytes image = builder.build();

    AuditOptions permissive;
    permissive.max_block_expansion_ratio = 100000.0;
    permissive.max_total_expansion_ratio = 100000.0;
    CHECK(audit_image(image, permissive).safe);

    AuditOptions block_only;
    block_only.max_block_expansion_ratio = 200.0;
    block_only.max_total_expansion_ratio = 100000.0;
    AuditReport block_report = audit_image(image, block_only);
    CHECK(block_report.safe);

    AuditOptions total_tight;
    total_tight.max_block_expansion_ratio = 200.0;
    total_tight.max_total_expansion_ratio = 50.0;
    AuditReport total_report = audit_image(image, total_tight);
    CHECK(!total_report.safe);
    CHECK(!total_report.has(FindingCode::BlockExpansionRatioExceeded));
    CHECK(total_report.has(FindingCode::TotalExpansionRatioExceeded));

    AuditOptions block_tight;
    block_tight.max_block_expansion_ratio = 50.0;
    block_tight.max_total_expansion_ratio = 100000.0;
    AuditReport block_bomb = audit_image(image, block_tight);
    CHECK(!block_bomb.safe);
    CHECK(block_bomb.has(FindingCode::BlockExpansionRatioExceeded));
}

TEST_CASE(absolute_expanded_bytes_cap_is_enforced) {
    Bytes image = build_sample("mal_sector_exceeds_koly");
    AuditOptions options;
    options.max_total_expanded_bytes = 1024;
    AuditReport report = audit_image(image, options);
    CHECK(!report.safe);
    CHECK(report.has(FindingCode::TotalExpandedBytesCapExceeded));
}

TEST_CASE(sector_overlap_pair_is_reported_once_per_pair) {
    Bytes image = build_sample("mal_sector_overlap");
    AuditReport report = audit_image(image);
    const auto matches = report.find_all(FindingCode::SectorIntervalOverlap);
    CHECK_EQ(matches.size(), 1u);
    CHECK(!report.has(FindingCode::PhysicalAliasReuse));
}

TEST_CASE(physical_alias_pair_is_reported) {
    Bytes image = build_sample("mal_physical_alias");
    AuditReport report = audit_image(image);
    const auto matches = report.find_all(FindingCode::PhysicalAliasReuse);
    CHECK_EQ(matches.size(), 1u);
    CHECK(report.has(FindingCode::PhysicalAliasReuse));
}

TEST_CASE(sector_count_override_replaces_trailer_bound) {
    // mal_sector_exceeds_koly has koly.SectorCount=32 and a chunk ending 64.
    // Forcing the bound to 128 makes the sector-limit check pass (the chunk
    // still stays inside its own table span).
    Bytes image = build_sample("mal_sector_exceeds_koly");
    AuditOptions options;
    options.sector_count_override = 128;
    AuditReport report = audit_image(image, options);
    CHECK(!report.has(FindingCode::SectorExceedsKolyLimit));
    CHECK_EQ(std::string(report.sector_bound_source), std::string("options"));
}

TEST_CASE(strict_unknown_types_can_downgrade_to_warning) {
    Bytes image = build_sample("mal_unknown_type");

    AuditOptions strict;
    strict.strict_unknown_types = true;
    AuditReport strict_report = audit_image(image, strict);
    CHECK(!strict_report.safe);
    const Finding* error_finding =
        strict_report.find(FindingCode::UnknownChunkType);
    CHECK(error_finding != nullptr);
    CHECK_EQ(error_finding->severity, Severity::Error);

    AuditOptions lenient;
    lenient.strict_unknown_types = false;
    AuditReport lenient_report = audit_image(image, lenient);
    CHECK(lenient_report.safe);
    const Finding* warning_finding =
        lenient_report.find(FindingCode::UnknownChunkType);
    CHECK(warning_finding != nullptr);
    CHECK_EQ(warning_finding->severity, Severity::Warning);
}

TEST_CASE(derived_sector_bound_used_when_koly_field_zero) {
    // Build a valid image but zero the contracted SectorCount slot.
    Bytes image = build_valid_basic();
    patch_koly64(image, kKolyOffReserved1, 0);
    AuditReport report = audit_image(image, options_profile("tight"));
    CHECK(report.safe);
    CHECK(report.sector_bound_valid);
    CHECK_EQ(std::string(report.sector_bound_source), std::string("derived"));
    CHECK_EQ(report.sector_bound, 44ULL);
}

TEST_CASE(json_report_escapes_and_lists_findings) {
    Bytes image = build_sample("mal_koly_bad_magic");
    AuditReport report = audit_image(image);
    const std::string json = report_to_json(report);
    CHECK(json.find("\"safe\": false") != std::string::npos);
    CHECK(json.find("koly_bad_magic") != std::string::npos);
    CHECK(json.find("\"findings\"") != std::string::npos);
}
