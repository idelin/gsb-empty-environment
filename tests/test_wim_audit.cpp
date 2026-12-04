// Unit tests for wim_audit.  Uses a small built-in check harness (the library
// itself is standard-library only; the test binary links the static lib).

#include "wim_audit/wim_audit.h"
#include "wim_sample_builder.hpp"

#include <cstdio>
#include <cstdint>
#include <string>
#include <vector>

#ifndef WIM_AUDIT_SAMPLE_DIR
#define WIM_AUDIT_SAMPLE_DIR ""
#endif

namespace {

int g_checks = 0;
int g_failures = 0;

#define WIM_CHECK(cond)                                                                 \
    do {                                                                                \
        ++g_checks;                                                                     \
        if (!(cond)) {                                                                  \
            ++g_failures;                                                               \
            std::printf("CHECK FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                               \
    } while (0)

#define WIM_CHECK_EQ(actual, expected)                                                  \
    do {                                                                                \
        auto wim_actual_ = (actual);                                                   \
        auto wim_expected_ = (expected);                                                \
        ++g_checks;                                                                     \
        if (!(wim_actual_ == wim_expected_)) {                                          \
            ++g_failures;                                                               \
            std::printf("CHECK EQ FAILED %s:%d: %s = %llu, expected %llu\n",            \
                        __FILE__, __LINE__, #actual,                                    \
                        static_cast<unsigned long long>(wim_actual_),                  \
                        static_cast<unsigned long long>(wim_expected_));                \
        }                                                                               \
    } while (0)

const wim_audit::Finding* expect_code(const wim_audit::AuditReport& report,
                                     wim_audit::Code code,
                                     std::uint64_t expected_offset) {
    const wim_audit::Finding* finding = report.find(code);
    WIM_CHECK(finding != nullptr);
    if (finding != nullptr) {
        WIM_CHECK_EQ(finding->offset, expected_offset);
        WIM_CHECK(finding->severity == wim_audit::Severity::Error);
    } else {
        std::printf("  (missing code %s; report:\n%s)\n",
                    wim_audit::code_to_string(code), report.to_text().c_str());
    }
    return finding;
}

void test_golden_rich_image_passes() {
    wim_sample::BuiltImage image = wim_sample::build_valid_rich();
    wim_audit::AuditReport report = wim_audit::audit_bytes(image.bytes);

    if (!report.valid || !report.findings.empty()) {
        std::printf("Golden rich image must be clean, got:\n%s\n",
                    report.to_text().c_str());
    }
    WIM_CHECK(report.valid);
    WIM_CHECK(report.findings.empty());
    WIM_CHECK_EQ(report.resources.size(), 3u);
    WIM_CHECK_EQ(report.directory_sections_parsed, 1u);
    WIM_CHECK_EQ(report.header.image_count, 1u);
    WIM_CHECK_EQ(report.header.chunk_size, 32768u);
    WIM_CHECK(report.header.rh_offset_table.present);
    WIM_CHECK(report.header.rh_xml_data.present);
    WIM_CHECK(report.header.rh_boot_metadata.present);
    WIM_CHECK(report.header.rh_integrity.present);
    WIM_CHECK(report.to_json().find("\"valid\": true") != std::string::npos);
    WIM_CHECK(report.to_text().find("SAFE") != std::string::npos);

    // Buffer-pointer entry point behaves identically.
    wim_audit::AuditReport via_ptr =
        wim_audit::audit_buffer(image.bytes.data(), image.bytes.size());
    WIM_CHECK(via_ptr.valid);
}

void test_golden_uncompressed_passes() {
    wim_sample::BuiltImage image = wim_sample::build_valid_uncompressed();
    wim_audit::AuditReport report = wim_audit::audit_bytes(image.bytes);
    if (!report.valid || !report.findings.empty()) {
        std::printf("Uncompressed golden image must be clean, got:\n%s\n",
                    report.to_text().c_str());
    }
    WIM_CHECK(report.valid);
    WIM_CHECK(report.findings.empty());
    WIM_CHECK_EQ(report.header.chunk_size, 0u);
    WIM_CHECK_EQ(report.resources.size(), 2u);
    WIM_CHECK_EQ(report.directory_sections_parsed, 1u);
}

void test_empty_and_garbage_inputs() {
    wim_audit::AuditReport empty = wim_audit::audit_buffer(nullptr, 0);
    WIM_CHECK(!empty.valid);
    WIM_CHECK(empty.has(wim_audit::Code::HeaderTruncated));
    WIM_CHECK_EQ(empty.find(wim_audit::Code::HeaderTruncated)->offset, 0ULL);

    std::vector<std::uint8_t> junk(64, 0xAB);
    wim_audit::AuditReport short_report = wim_audit::audit_bytes(junk);
    WIM_CHECK(!short_report.valid);
    WIM_CHECK(short_report.has(wim_audit::Code::HeaderTruncated));
    WIM_CHECK_EQ(short_report.find(wim_audit::Code::HeaderTruncated)->offset, 64ULL);

    std::vector<std::uint8_t> zeros(208, 0);
    wim_audit::AuditReport zero_header = wim_audit::audit_bytes(zeros);
    WIM_CHECK(!zero_header.valid);
    WIM_CHECK(zero_header.has(wim_audit::Code::BadMagic));
    WIM_CHECK(zero_header.has(wim_audit::Code::BadHeaderSize));
    // Must not crash or read out of bounds on a fully zero header.
    WIM_CHECK(!zero_header.findings.empty());
}

void test_bad_magic_offset() {
    wim_sample::BuiltImage image = wim_sample::mal_bad_magic();
    wim_audit::AuditReport report = wim_audit::audit_bytes(image.bytes);
    WIM_CHECK(!report.valid);
    expect_code(report, wim_audit::Code::BadMagic, 0);
}

void test_bad_header_size_offset() {
    wim_sample::BuiltImage image = wim_sample::mal_bad_header_size();
    wim_audit::AuditReport report = wim_audit::audit_bytes(image.bytes);
    WIM_CHECK(!report.valid);
    expect_code(report, wim_audit::Code::BadHeaderSize, 0x08);
}

void test_header_truncated_sample() {
    wim_sample::BuiltImage image = wim_sample::mal_header_truncated();
    wim_audit::AuditReport report = wim_audit::audit_bytes(image.bytes);
    WIM_CHECK(!report.valid);
    expect_code(report, wim_audit::Code::HeaderTruncated, 120);
}

void test_offset_size_wrap_lookup_entry() {
    wim_sample::BuiltImage image = wim_sample::mal_offset_wrap();
    wim_audit::AuditReport report = wim_audit::audit_bytes(image.bytes);
    WIM_CHECK(!report.valid);
    const std::uint64_t anchor = image.layout.entries[1].offset_field_off;
    const wim_audit::Finding* f =
        expect_code(report, wim_audit::Code::RangeWrap, anchor);
    WIM_CHECK(f != nullptr);
}

void test_offset_size_wrap_header_descriptor() {
    wim_sample::BuiltImage image = wim_sample::build_valid_rich();
    // rhXmlData descriptor lives at 0x48; its Offset field is at 0x50 and
    // its packed size/flags word at 0x48.
    wim_sample::put_u64_le(image.bytes, 0x50, 0xFFFFFFFF00000000ULL);
    wim_sample::put_u64_le(image.bytes, 0x48, 0x0000000100000000ULL);
    wim_audit::AuditReport report = wim_audit::audit_bytes(image.bytes);
    WIM_CHECK(!report.valid);
    expect_code(report, wim_audit::Code::RangeWrap, 0x50);
}

void test_range_truncated_offset() {
    wim_sample::BuiltImage image = wim_sample::mal_range_truncated();
    wim_audit::AuditReport report = wim_audit::audit_bytes(image.bytes);
    WIM_CHECK(!report.valid);
    expect_code(report, wim_audit::Code::RangeTruncated,
                image.layout.entries[2].size_field_off);
}

void test_region_overlap_alias_offset() {
    wim_sample::BuiltImage image = wim_sample::mal_overlap();
    wim_audit::AuditReport report = wim_audit::audit_bytes(image.bytes);
    WIM_CHECK(!report.valid);
    const wim_audit::Finding* f = expect_code(
        report, wim_audit::Code::RegionOverlap,
        image.layout.entries[2].offset_field_off);
    if (f != nullptr) {
        WIM_CHECK_EQ(f->related_offset, image.layout.entries[1].offset_field_off);
    }
}

void test_metadata_region_overlap() {
    wim_sample::BuiltImage image = wim_sample::build_valid_rich();
    // Point the plain resource 8 bytes into the metadata region.
    wim_sample::put_u64_le(image.bytes,
                           static_cast<std::size_t>(
                               image.layout.entries[2].offset_field_off),
                           image.layout.meta_phys + 8);
    wim_audit::AuditReport report = wim_audit::audit_bytes(image.bytes);
    WIM_CHECK(!report.valid);
    expect_code(report, wim_audit::Code::RegionOverlap,
                image.layout.entries[2].offset_field_off);
}

void test_chunk_regression_offset() {
    wim_sample::BuiltImage image = wim_sample::mal_chunk_regression();
    wim_audit::AuditReport report = wim_audit::audit_bytes(image.bytes);
    WIM_CHECK(!report.valid);
    expect_code(report, wim_audit::Code::ChunkOffsetRegression,
                image.layout.chunk_entry_file_offs[1]);
    WIM_CHECK(!report.has(wim_audit::Code::ChunkOffsetOutOfRange) ||
              report.count(wim_audit::Code::ChunkOffsetRegression) >= 1);
}

void test_chunk_offset_out_of_range() {
    wim_sample::BuiltImage image = wim_sample::mal_chunk_offset_oob();
    wim_audit::AuditReport report = wim_audit::audit_bytes(image.bytes);
    WIM_CHECK(!report.valid);
    expect_code(report, wim_audit::Code::ChunkOffsetOutOfRange,
                image.layout.chunk_entry_file_offs[2]);
}

void test_valid_chunk_table_has_no_chunk_findings() {
    wim_sample::BuiltImage image = wim_sample::build_valid_rich();
    wim_audit::AuditReport report = wim_audit::audit_bytes(image.bytes);
    WIM_CHECK(report.valid);
    WIM_CHECK(!report.has(wim_audit::Code::ChunkOffsetRegression));
    WIM_CHECK(!report.has(wim_audit::Code::ChunkOffsetOutOfRange));
    WIM_CHECK(!report.has(wim_audit::Code::ChunkTableTruncated));
    WIM_CHECK(!report.has(wim_audit::Code::DecompressionBomb));
    const wim_audit::ResourceInfo& chunk = report.resources[1];
    WIM_CHECK(chunk.compressed);
    WIM_CHECK_EQ(chunk.original_size, 70000ULL);
}

void test_decompression_bomb() {
    wim_sample::BuiltImage image = wim_sample::mal_decompression_bomb();
    wim_audit::AuditReport report = wim_audit::audit_bytes(image.bytes);
    WIM_CHECK(!report.valid);
    expect_code(report, wim_audit::Code::DecompressionBomb,
                image.layout.entries[1].original_size_field_off);
    // The absurd declared chunk count also cannot fit the tiny table.
    WIM_CHECK(report.has(wim_audit::Code::ChunkTableTruncated));
}

void test_directory_cycle_offset() {
    wim_sample::BuiltImage image = wim_sample::mal_dir_cycle();
    wim_audit::AuditReport report = wim_audit::audit_bytes(image.bytes);
    WIM_CHECK(!report.valid);
    const std::uint64_t windows_sec = image.layout.dir_sec_off.at("Windows");
    const std::uint64_t expected = image.layout.meta_phys + windows_sec + 0x10;
    expect_code(report, wim_audit::Code::DirectoryCycle, expected);
}

void test_directory_self_loop_offset() {
    wim_sample::BuiltImage image = wim_sample::mal_dir_self_loop();
    wim_audit::AuditReport report = wim_audit::audit_bytes(image.bytes);
    WIM_CHECK(!report.valid);
    const std::uint64_t pf_sec = image.layout.dir_sec_off.at("Program Files");
    const std::uint64_t expected = image.layout.meta_phys + pf_sec + 0x10;
    expect_code(report, wim_audit::Code::DirectoryCycle, expected);
}

void test_directory_subdir_out_of_bounds_offset() {
    wim_sample::BuiltImage image = wim_sample::mal_dir_subdir_oob();
    wim_audit::AuditReport report = wim_audit::audit_bytes(image.bytes);
    WIM_CHECK(!report.valid);
    const std::uint64_t windows_sec = image.layout.dir_sec_off.at("Windows");
    const std::uint64_t expected = image.layout.meta_phys + windows_sec + 0x10;
    expect_code(report, wim_audit::Code::DirectorySubdirOutOfBounds, expected);
}

void test_directory_bad_length_offset() {
    wim_sample::BuiltImage image = wim_sample::mal_dir_bad_length();
    wim_audit::AuditReport report = wim_audit::audit_bytes(image.bytes);
    WIM_CHECK(!report.valid);
    const std::uint64_t readme_sec = image.layout.dir_sec_off.at("readme.txt");
    const std::uint64_t expected = image.layout.meta_phys + readme_sec + 0x00;
    expect_code(report, wim_audit::Code::DirectoryEntryLength, expected);
}

void test_lookup_table_size_offset() {
    wim_sample::BuiltImage image = wim_sample::mal_lookup_table_size();
    wim_audit::AuditReport report = wim_audit::audit_bytes(image.bytes);
    WIM_CHECK(!report.valid);
    expect_code(report, wim_audit::Code::LookupTableSize, 0x30);
}

void test_policy_options() {
    wim_sample::BuiltImage image = wim_sample::build_valid_rich();

    wim_audit::AuditOptions strict_ratio;
    strict_ratio.max_expansion_ratio = 10;  // golden resource ratio ~23:1
    wim_audit::AuditReport ratio_report =
        wim_audit::audit_bytes(image.bytes, strict_ratio);
    WIM_CHECK(!ratio_report.valid);
    WIM_CHECK(ratio_report.has(wim_audit::Code::DecompressionBomb));

    wim_audit::AuditOptions no_dirs;
    no_dirs.check_directories = false;
    wim_audit::AuditReport no_dir_report =
        wim_audit::audit_bytes(image.bytes, no_dirs);
    WIM_CHECK(no_dir_report.valid);
    WIM_CHECK_EQ(no_dir_report.directory_sections_parsed, 0ULL);

    wim_audit::AuditOptions no_chunks;
    no_chunks.check_chunks = false;
    wim_audit::AuditReport no_chunk_report =
        wim_audit::audit_bytes(image.bytes, no_chunks);
    WIM_CHECK(no_chunk_report.valid);
}

struct SampleExpectation {
    const char* file;
    wim_audit::Code code;  // Code::None means the sample must be fully clean
};

void test_committed_sample_files() {
    const std::string dir = WIM_AUDIT_SAMPLE_DIR;
    if (dir.empty()) {
        std::printf("SKIP committed sample files (WIM_AUDIT_SAMPLE_DIR unset)\n");
        return;
    }

    const SampleExpectation expectations[] = {
        {"valid.wim", wim_audit::Code::None},
        {"valid_uncompressed.wim", wim_audit::Code::None},
        {"mal_bad_magic.wim", wim_audit::Code::BadMagic},
        {"mal_bad_header_size.wim", wim_audit::Code::BadHeaderSize},
        {"mal_header_truncated.wim", wim_audit::Code::HeaderTruncated},
        {"mal_offset_wrap.wim", wim_audit::Code::RangeWrap},
        {"mal_range_truncated.wim", wim_audit::Code::RangeTruncated},
        {"mal_overlap.wim", wim_audit::Code::RegionOverlap},
        {"mal_chunk_regression.wim", wim_audit::Code::ChunkOffsetRegression},
        {"mal_chunk_offset_oob.wim", wim_audit::Code::ChunkOffsetOutOfRange},
        {"mal_decompression_bomb.wim", wim_audit::Code::DecompressionBomb},
        {"mal_dir_cycle.wim", wim_audit::Code::DirectoryCycle},
        {"mal_dir_self_loop.wim", wim_audit::Code::DirectoryCycle},
        {"mal_dir_subdir_oob.wim", wim_audit::Code::DirectorySubdirOutOfBounds},
        {"mal_dir_bad_length.wim", wim_audit::Code::DirectoryEntryLength},
        {"mal_lookup_table_size.wim", wim_audit::Code::LookupTableSize},
    };

    for (const SampleExpectation& exp : expectations) {
        const std::string path = dir + "/" + exp.file;
        wim_audit::AuditReport report = wim_audit::audit_file(path);
        ++g_checks;
        if (exp.code == wim_audit::Code::None) {
            if (!report.valid || !report.findings.empty()) {
                ++g_failures;
                std::printf("SAMPLE %s must be clean, got:\n%s\n", exp.file,
                            report.to_text().c_str());
            } else {
                std::printf("sample OK (clean): %s\n", exp.file);
            }
        } else {
            if (!report.has(exp.code)) {
                ++g_failures;
                std::printf("SAMPLE %s expected code %s but report was:\n%s\n",
                            exp.file, wim_audit::code_to_string(exp.code),
                            report.to_text().c_str());
            } else {
                std::printf("sample OK (expected %s): %s\n",
                            wim_audit::code_to_string(exp.code), exp.file);
            }
        }
    }

    // A missing file must be reported as IoReadFailed, not crash.
    wim_audit::AuditReport missing =
        wim_audit::audit_file(dir + "/does_not_exist.wim");
    WIM_CHECK(!missing.valid);
    WIM_CHECK(missing.has(wim_audit::Code::IoReadFailed));
}

using TestFn = void (*)();

struct TestCase {
    const char* name;
    TestFn fn;
};

}  // namespace

int main() {
    const TestCase tests[] = {
        {"golden_rich_image_passes", test_golden_rich_image_passes},
        {"golden_uncompressed_passes", test_golden_uncompressed_passes},
        {"empty_and_garbage_inputs", test_empty_and_garbage_inputs},
        {"bad_magic_offset", test_bad_magic_offset},
        {"bad_header_size_offset", test_bad_header_size_offset},
        {"header_truncated_sample", test_header_truncated_sample},
        {"offset_size_wrap_lookup_entry", test_offset_size_wrap_lookup_entry},
        {"offset_size_wrap_header_descriptor",
         test_offset_size_wrap_header_descriptor},
        {"range_truncated_offset", test_range_truncated_offset},
        {"region_overlap_alias_offset", test_region_overlap_alias_offset},
        {"metadata_region_overlap", test_metadata_region_overlap},
        {"chunk_regression_offset", test_chunk_regression_offset},
        {"chunk_offset_out_of_range", test_chunk_offset_out_of_range},
        {"valid_chunk_table_geometry", test_valid_chunk_table_has_no_chunk_findings},
        {"decompression_bomb", test_decompression_bomb},
        {"directory_cycle_offset", test_directory_cycle_offset},
        {"directory_self_loop_offset", test_directory_self_loop_offset},
        {"directory_subdir_out_of_bounds", test_directory_subdir_out_of_bounds_offset},
        {"directory_bad_length_offset", test_directory_bad_length_offset},
        {"lookup_table_size_offset", test_lookup_table_size_offset},
        {"policy_options", test_policy_options},
        {"committed_sample_files", test_committed_sample_files},
    };

    for (const TestCase& test : tests) {
        std::printf("== %s ==\n", test.name);
        test.fn();
    }

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
