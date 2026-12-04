#include "erofs_guard/erofs_guard.hpp"
#include "erofs_fixture.hpp"

#include <cstdint>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_check_count = 0;
int g_failure_count = 0;

#define EROFS_CHECK(condition)                                                                   \
    do {                                                                                         \
        ++g_check_count;                                                                         \
        if (!(condition)) {                                                                      \
            ++g_failure_count;                                                                   \
            std::cerr << "CHECK failed: " << #condition << " at " << __FILE__ << ':'             \
                      << __LINE__ << '\n';                                                        \
        }                                                                                        \
    } while (0)

#define EROFS_CHECK_EQ(actual, expected)                                                         \
    do {                                                                                         \
        auto erofs_actual_ = (actual);                                                           \
        auto erofs_expected_ = (expected);                                                        \
        ++g_check_count;                                                                         \
        if (!(erofs_actual_ == erofs_expected_)) {                                               \
            ++g_failure_count;                                                                   \
            std::cerr << "CHECK_EQ failed: " << #actual << " == " << #expected << " at "        \
                      << __FILE__ << ':' << __LINE__ << " actual=" << erofs_actual_              \
                      << " expected=" << erofs_expected_ << '\n';                                 \
        }                                                                                        \
    } while (0)

#define RUN_TEST(function)                                                                       \
    do {                                                                                         \
        std::cout << "[ RUN      ] " << #function << '\n';                                        \
        function();                                                                              \
        std::cout << "[     DONE ] " << #function << '\n';                                      \
    } while (0)

using erofs_guard::FindingCode;
using erofs_guard::ScanOptions;
using erofs_guard::ScanReport;
using erofs_guard::scan_bytes;
using erofs_guard_test::build_compressed_out_of_range_image;
using erofs_guard_test::build_crc_tampered_image;
using erofs_guard_test::build_deep_chain_image;
using erofs_guard_test::build_directory_cycle_image;
using erofs_guard_test::build_directory_hardlink_image;
using erofs_guard_test::build_compression_bomb_image;
using erofs_guard_test::build_invalid_algorithm_image;
using erofs_guard_test::build_invalid_block_bits_image;
using erofs_guard_test::build_meta_block_out_of_range_image;
using erofs_guard_test::build_non_monotonic_nameoff_image;
using erofs_guard_test::build_path_traversal_image;
using erofs_guard_test::build_valid_image;
using erofs_guard_test::put_u32;
using erofs_guard_test::seal_superblock_checksum;

void print_report_on_failure(const ScanReport& report) {
    if (!report.safe()) {
        std::cerr << report.format_text();
    }
}

void test_crc32c_known_vector() {
    const std::uint8_t data[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    EROFS_CHECK_EQ(erofs_guard::crc32c_castagnoli(data, sizeof(data)), 0xE3069283U);
}

void test_valid_compliant_image() {
    const auto image = build_valid_image();
    const ScanReport report = scan_bytes(image.image);
    print_report_on_failure(report);
    EROFS_CHECK(report.safe());
    EROFS_CHECK_EQ(report.findings.size(), 0U);
    EROFS_CHECK_EQ(report.stats.block_size, 4096U);
    EROFS_CHECK_EQ(report.stats.block_count, 32U);
    EROFS_CHECK_EQ(report.stats.root_nid, 1U);
    EROFS_CHECK_EQ(report.stats.inodes_audited, 8U);
    EROFS_CHECK_EQ(report.stats.directories_visited, 2U);
    EROFS_CHECK_EQ(report.stats.directory_entries_parsed, 7U);
    EROFS_CHECK_EQ(report.stats.compressed_inodes_audited, 1U);
    EROFS_CHECK(report.format_json().find("\"safe\":true") != std::string::npos);
}

void test_crc_tamper_is_detected() {
    const auto image = build_crc_tampered_image();
    const ScanReport report = scan_bytes(image.image);
    EROFS_CHECK(!report.safe());
    EROFS_CHECK(report.has(FindingCode::SuperblockCrcMismatch));
    EROFS_CHECK_EQ(report.count(FindingCode::SuperblockCrcMismatch), 1U);
}

void test_non_monotonic_nameoff_is_detected() {
    const auto image = build_non_monotonic_nameoff_image();
    const ScanReport report = scan_bytes(image.image);
    print_report_on_failure(report);
    EROFS_CHECK(!report.safe());
    EROFS_CHECK(report.has(FindingCode::NameOffsetNotMonotonic));
    EROFS_CHECK(report.has(FindingCode::NameOffsetOverlap));
}

void test_path_traversal_is_detected() {
    const auto image = build_path_traversal_image();
    const ScanReport report = scan_bytes(image.image);
    print_report_on_failure(report);
    EROFS_CHECK(!report.safe());
    EROFS_CHECK(report.has(FindingCode::PathTraversalName));
    EROFS_CHECK_EQ(report.count(FindingCode::PathTraversalName), 1U);
}

void test_directory_cycle_is_detected() {
    const auto image = build_directory_cycle_image();
    const ScanReport report = scan_bytes(image.image);
    print_report_on_failure(report);
    EROFS_CHECK(!report.safe());
    EROFS_CHECK(report.has(FindingCode::DirectoryCycle));
}

void test_directory_hardlink_is_detected() {
    const auto image = build_directory_hardlink_image();
    const ScanReport report = scan_bytes(image.image);
    print_report_on_failure(report);
    EROFS_CHECK(!report.safe());
    EROFS_CHECK(report.has(FindingCode::DirectoryHardLink));
}

void test_directory_depth_limit() {
    const auto image = build_deep_chain_image(8);

    const ScanReport default_report = scan_bytes(image.image);
    print_report_on_failure(default_report);
    EROFS_CHECK(default_report.safe());

    ScanOptions strict_options;
    strict_options.max_directory_depth = 3;
    const ScanReport strict_report = scan_bytes(image.image, strict_options);
    print_report_on_failure(strict_report);
    EROFS_CHECK(!strict_report.safe());
    EROFS_CHECK(strict_report.has(FindingCode::DirectoryDepthExceeded));
}

void test_compressed_block_out_of_range() {
    const auto image = build_compressed_out_of_range_image();
    const ScanReport report = scan_bytes(image.image);
    print_report_on_failure(report);
    EROFS_CHECK(!report.safe());
    EROFS_CHECK(report.has(FindingCode::CompressedBlockOutOfRange));
}

void test_compression_bomb_is_detected() {
    const auto image = build_compression_bomb_image();
    const ScanReport report = scan_bytes(image.image);
    print_report_on_failure(report);
    EROFS_CHECK(!report.safe());
    EROFS_CHECK(report.has(FindingCode::CompressionRatioTooHigh));
    const auto* finding = report.first(FindingCode::CompressionRatioTooHigh);
    EROFS_CHECK(finding != nullptr);
    EROFS_CHECK(finding->detail >= 4096U);
}

void test_invalid_compression_algorithm() {
    const auto image = build_invalid_algorithm_image();
    const ScanReport report = scan_bytes(image.image);
    print_report_on_failure(report);
    EROFS_CHECK(!report.safe());
    EROFS_CHECK(report.has(FindingCode::InvalidCompressionAlgorithm));
}

void test_superblock_geometry_attacks() {
    const auto bad_bits = build_invalid_block_bits_image();
    const ScanReport bits_report = scan_bytes(bad_bits.image);
    EROFS_CHECK(!bits_report.safe());
    EROFS_CHECK(bits_report.has(FindingCode::InvalidBlockBits));
    EROFS_CHECK(!bits_report.has(FindingCode::SuperblockCrcMismatch));

    const auto meta_out = build_meta_block_out_of_range_image();
    const ScanReport meta_report = scan_bytes(meta_out.image);
    print_report_on_failure(meta_report);
    EROFS_CHECK(!meta_report.safe());
    EROFS_CHECK(meta_report.has(FindingCode::MetaBlockOutOfRange));

    auto bad_magic = build_valid_image();
    put_u32(bad_magic.image, 1024, 0x12345678U);
    seal_superblock_checksum(bad_magic.image);
    const ScanReport magic_report = scan_bytes(bad_magic.image);
    EROFS_CHECK(!magic_report.safe());
    EROFS_CHECK(magic_report.has(FindingCode::BadMagic));
}

void test_truncated_and_empty_inputs_are_safe_failures() {
    const std::vector<std::uint8_t> tiny = {0xE2, 0xE1, 0xF5, 0xE0};
    const ScanReport tiny_report = scan_bytes(tiny);
    EROFS_CHECK(!tiny_report.safe());
    EROFS_CHECK(tiny_report.has(FindingCode::ImageTooShort));

    std::vector<std::uint8_t> truncated_super(1024 + 64, 0);
    put_u32(truncated_super, 1024, erofs_guard::kErofsMagic);
    const ScanReport truncated_report = scan_bytes(truncated_super);
    EROFS_CHECK(!truncated_report.safe());
    EROFS_CHECK(truncated_report.has(FindingCode::SuperblockTruncated));

    const ScanReport empty_report = scan_bytes({});
    EROFS_CHECK(!empty_report.safe());
    EROFS_CHECK(empty_report.has(FindingCode::ImageTooShort));
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--write-fixtures") {
        try {
            erofs_guard_test::write_all_fixtures(argv[2]);
            std::cout << "Wrote EROFS test fixtures to " << argv[2] << '\n';
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }

    RUN_TEST(test_crc32c_known_vector);
    RUN_TEST(test_valid_compliant_image);
    RUN_TEST(test_crc_tamper_is_detected);
    RUN_TEST(test_non_monotonic_nameoff_is_detected);
    RUN_TEST(test_path_traversal_is_detected);
    RUN_TEST(test_directory_cycle_is_detected);
    RUN_TEST(test_directory_hardlink_is_detected);
    RUN_TEST(test_directory_depth_limit);
    RUN_TEST(test_compressed_block_out_of_range);
    RUN_TEST(test_compression_bomb_is_detected);
    RUN_TEST(test_invalid_compression_algorithm);
    RUN_TEST(test_superblock_geometry_attacks);
    RUN_TEST(test_truncated_and_empty_inputs_are_safe_failures);

    std::cout << "Checks=" << g_check_count << " Failures=" << g_failure_count << '\n';
    return g_failure_count == 0 ? 0 : 1;
}
