#include "test_helpers.hpp"

using namespace cramfs_guard;
using namespace cramfs_test;

TEST(shifted_offset_helper_expands_four_byte_units) {
    CHECK_EQ(expandShiftedOffset(0), 0ULL);
    CHECK_EQ(expandShiftedOffset(13), 52ULL);
    // Canonical inode offset field is 26 bits of 4-byte units -> 28-bit addr.
    CHECK_EQ(expandShiftedOffset(0x3FFFFFFu), 0x0FFFFFFCULL);
    // A 24-bit encoded offset expands to a 26-bit byte address.
    CHECK_EQ(expandShiftedOffset(0xFFFFFFu), 0x3FFFFFCULL);
}

TEST(valid_default_image_passes_with_expected_stats) {
    BuiltImage image = buildDefaultImage();
    Report report = validateImage(image.bytes);

    assertPasses(report);
    CHECK(report.completed);
    CHECK(report.crcOk);
    CHECK_EQ(report.errorCount(), 0);
    CHECK_EQ(report.warningCount(), 0);

    CHECK_EQ(report.stats.imageBytes, image.bytes.size());
    CHECK_EQ(report.stats.declaredSize, image.declaredSize);
    CHECK_EQ(report.stats.directories, 6ULL);   // / bin etc lib dev evil
    CHECK_EQ(report.stats.regularFiles, 4ULL);  // sh ls passwd libc
    CHECK_EQ(report.stats.symlinks, 4ULL);
    CHECK_EQ(report.stats.specialFiles, 1ULL);  // dev/null
    CHECK_EQ(report.stats.blockPointers, 5ULL);
    CHECK_EQ(report.stats.dataBlocks, 5ULL);
    CHECK_EQ(report.stats.highRatioBlocks, 0ULL);
    CHECK_EQ(report.stats.inodeRecordsVisited, image.nodeCount + 1);
    CHECK_LE(report.stats.maxCompressionRatio, 64.0);
}

TEST(empty_and_short_buffers_are_rejected_without_crash) {
    Report empty = validateImage(nullptr, 0);
    CHECK(empty.has(IssueCode::ImageTooShort));
    CHECK(!empty.acceptable(false));

    std::vector<std::uint8_t> tiny(16, 0);
    Report shortReport = validateImage(tiny);
    CHECK(shortReport.has(IssueCode::ImageTooShort));
    CHECK_EQ(shortReport.errorCount(), 1);

    // Valid magic but only the 40-byte header: embedded root inode is missing.
    std::vector<std::uint8_t> almostSuper(kSuperHeaderSize, 0);
    putU32(almostSuper, 0, kCramFsMagic);
    Report headerOnly = validateImage(almostSuper);
    CHECK(headerOnly.has(IssueCode::ImageTooShort));
}

TEST(bad_magic_is_reported_and_traversal_aborts) {
    BuiltImage image = buildDefaultImage();
    image.bytes[0] ^= 0xFF;

    Report report = validateImage(image.bytes);
    const Issue* issue = requireIssue(report, IssueCode::BadMagic);
    CHECK_EQ(issue->severity, Severity::Error);
    CHECK(!report.completed);
    CHECK(!report.acceptable(false));
    CHECK(report.toText().find("BadMagic") != std::string::npos);
    CHECK(report.toJson().find("\"code\":\"BadMagic\"") != std::string::npos);
}

TEST(bad_signature_is_reported) {
    BuiltImage image = buildDefaultImage();
    ImageBuilder::patchByte(image.bytes, 16, 'X');

    Report report = validateImage(image.bytes);
    requireIssue(report, IssueCode::BadSignature);
    CHECK(!report.acceptable(false));
}

TEST(declared_size_larger_than_actual_is_error) {
    BuiltImage image = buildDefaultImage();
    ImageBuilder::setDeclaredSize(
        image.bytes, static_cast<std::uint32_t>(image.bytes.size()) + 100,
        /*reseal=*/false);

    Report report = validateImage(image.bytes);
    const Issue* issue = requireIssue(report, IssueCode::DeclaredSizeMismatch);
    CHECK_EQ(issue->severity, Severity::Error);
    CHECK(!report.acceptable(false));
}

TEST(declared_size_smaller_with_trailing_bytes_is_warning_only) {
    BuiltImage image = buildDefaultImage();
    const std::uint32_t originalSize =
        static_cast<std::uint32_t>(image.bytes.size());
    image.bytes.insert(image.bytes.end(), 32, 0xAA);
    ImageBuilder::setDeclaredSize(image.bytes, originalSize, /*reseal=*/true);

    Report report = validateImage(image.bytes);
    const Issue* issue = requireIssue(report, IssueCode::DeclaredSizeMismatch);
    CHECK_EQ(issue->severity, Severity::Warning);
    CHECK(report.crcOk);
    CHECK(report.acceptable(false));
}

TEST(crc_failure_from_corrupted_superblock_byte_is_detected) {
    BuiltImage image = buildDefaultImage();
    ImageBuilder::patchByte(image.bytes, 12, 0x01);  // `future` field

    Report report = validateImage(image.bytes);
    const Issue* issue = requireIssue(report, IssueCode::CrcMismatch);
    CHECK_EQ(issue->severity, Severity::Error);
    CHECK(!report.crcOk);
    CHECK(!report.acceptable(false));
}

TEST(crc_failure_from_bad_stored_crc_is_detected) {
    BuiltImage image = buildDefaultImage();
    ImageBuilder::patchByte(image.bytes, kFsidCrcOffset + 0,
                            image.bytes[kFsidCrcOffset] ^ 0xFF);

    Report report = validateImage(image.bytes);
    requireIssue(report, IssueCode::CrcMismatch);
    CHECK(!report.acceptable(false));
}

TEST(crc_check_can_be_disabled) {
    BuiltImage image = buildDefaultImage();
    ImageBuilder::patchByte(image.bytes, 12, 0x01);

    Config config;
    config.verifyCrc = false;
    Report report = validateImage(image.bytes, config);
    CHECK(!report.has(IssueCode::CrcMismatch));
    assertPasses(report);
}

TEST(validate_file_roundtrip_and_missing_file) {
    BuiltImage image = buildDefaultImage();
    const std::string path = tempFilePath("cramfs_guard_valid.bin");
    writeBytesFile(path, image.bytes);

    Report report = validateFile(path);
    assertPasses(report);
    CHECK(report.crcOk);

    Report missing = validateFile(path + ".does-not-exist");
    requireIssue(missing, IssueCode::IoError);
    CHECK(!missing.acceptable(false));
}

TEST(json_and_text_reports_are_stable_and_escaped) {
    BuiltImage image = buildDefaultImage();
    image.bytes[0] = 0x00;  // destroy magic
    Report report = validateImage(image.bytes);

    const std::string json = report.toJson();
    CHECK(json.find("\"passed\": false") != std::string::npos);
    CHECK(json.find("\"code\":\"BadMagic\"") != std::string::npos);
    CHECK(json.find("\"severity\":\"ERROR\"") != std::string::npos);

    const std::string text = report.toText();
    CHECK(text.find("CramFS static security validation report") !=
          std::string::npos);
    CHECK(text.find("BadMagic") != std::string::npos);
    CHECK(text.find("ERROR") != std::string::npos);
}
