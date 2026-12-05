#include "fixture_builder.hpp"
#include "minitest.hpp"

#include "crc32.hpp"
#include "szguard/sevenzip_guard.hpp"

#include <fstream>
#include <string>
#include <vector>

using namespace fix;
using szguard::IssueCode;
using szguard::Limits;
using szguard::Report;
using szguard::scanBytes;
using szguard::scanFile;
using szguard::scanSpan;
using szguard::detail::crc32;

TEST_CASE(crc32_known_vectors) {
    const std::string message = "123456789";
    CHECK_EQ(crc32(reinterpret_cast<const uint8_t*>(message.data()),
                   message.size()),
             0xCBF43926u);
    const uint8_t sevenZMagic[6] = {0x37, 0x7A, 0xBC, 0xAF, 0x27, 0x1C};
    // Cross-checked against Node zlib.crc32.
    CHECK_EQ(crc32(sevenZMagic, 6), 0x509B6B8Du);
}

TEST_CASE(signature_empty_and_truncated_rejected) {
    {
        Report report = scanBytes(nullptr, 0);
        CHECK(report.hasError(IssueCode::InputEmpty));
        CHECK_FALSE(report.accepted);
    }
    {
        const std::vector<uint8_t> shortFile(16, 0x37);
        Report report = scanSpan(shortFile);
        CHECK(report.hasError(IssueCode::FileTooSmall));
    }
    {
        std::vector<uint8_t> almost(31, 0);
        Report report = scanSpan(almost);
        CHECK(report.hasError(IssueCode::FileTooSmall));
    }
}

TEST_CASE(signature_bad_magic_rejected) {
    BuiltArchive archive = buildStoreArchive(simplePayload("payload"));
    archive.bytes[0] = 0x00;  // Corrupt first magic byte.
    Report report = scanSpan(archive.bytes);
    CHECK(report.hasError(IssueCode::BadMagic));
}

TEST_CASE(signature_version_validation) {
    BuiltArchive valid = buildStoreArchive(simplePayload("v"));
    CHECK(scanSpan(valid.bytes).accepted);

    for (uint8_t minor : {2u, 3u, 4u}) {
        BuiltArchive archive = buildStoreArchive(simplePayload("v"));
        writeSignature(archive.bytes, archive.nextHeaderRel,
                       archive.bytes.size() - archive.nextHeaderAbs,
                       crc32(archive.bytes.data() + archive.nextHeaderAbs,
                             archive.bytes.size() - archive.nextHeaderAbs),
                       minor);
        Report report = scanSpan(archive.bytes);
        CHECK_TRUE(report.accepted);
        CHECK_EQ(report.signatureVersionMinor, minor);
    }

    BuiltArchive badVersion = buildStoreArchive(simplePayload("v"));
    writeSignature(badVersion.bytes, badVersion.nextHeaderRel,
                   badVersion.bytes.size() - badVersion.nextHeaderAbs,
                   crc32(badVersion.bytes.data() + badVersion.nextHeaderAbs,
                         badVersion.bytes.size() - badVersion.nextHeaderAbs),
                   0xFF);
    Report report = scanSpan(badVersion.bytes);
    CHECK(report.hasError(IssueCode::UnsupportedVersion));
}

TEST_CASE(signature_bad_start_header_crc_rejected) {
    BuiltArchive archive = buildStoreArchive(simplePayload("crc"));
    archive.bytes[8] ^= 0xFF;  // Corrupt stored StartHeaderCRC only.
    Report report = scanSpan(archive.bytes);
    CHECK(report.hasError(IssueCode::StartHeaderCrcMismatch));
}

TEST_CASE(signature_next_header_crc_rejected) {
    BuiltArchive archive = buildStoreArchive(simplePayload("nhcrc"));
    archive.bytes[archive.nextHeaderAbs + 7] ^= 0x01;  // Mutate metadata.
    Report report = scanSpan(archive.bytes);
    CHECK(report.hasError(IssueCode::NextHeaderCrcMismatch));
}

TEST_CASE(signature_offset_overflow_rejected) {
    BuiltArchive archive = buildStoreArchive(simplePayload("wrap"));
    // 32 + (UINT64_MAX - 10) + 100 wraps uint64.
    writeSignature(archive.bytes, UINT64_MAX - 10, 100, 0x12345678);
    Report report = scanSpan(archive.bytes);
    CHECK(report.hasError(IssueCode::OffsetOverflow));
}

TEST_CASE(signature_offset_out_of_bounds_rejected) {
    BuiltArchive archive = buildStoreArchive(simplePayload("oob"));
    writeSignature(archive.bytes, 0x00100000ULL, 64, 0x12345678);
    Report report = scanSpan(archive.bytes);
    CHECK(report.hasError(IssueCode::NextHeaderOutOfBounds));
}

TEST_CASE(signature_next_header_size_cap_enforced) {
    BuiltArchive archive = buildStoreArchive(simplePayload("cap"));
    Limits limits;
    limits.maxNextHeaderSize = 4;
    Report report = scanSpan(archive.bytes, limits);
    CHECK(report.hasError(IssueCode::NextHeaderOversizeLimit));
}

TEST_CASE(signature_truncated_next_header_detected) {
    BuiltArchive archive = buildStoreArchive(simplePayload(
        "this payload is long enough to make the header non-trivial"));
    const uint64_t nhLength = archive.bytes.size() - archive.nextHeaderAbs;
    archive.bytes.resize(archive.nextHeaderAbs + nhLength - 3);
    const uint64_t newLength = archive.bytes.size() - archive.nextHeaderAbs;
    const uint32_t newCrc =
        crc32(archive.bytes.data() + archive.nextHeaderAbs, newLength);
    writeSignature(archive.bytes, archive.nextHeaderRel, newLength, newCrc);
    Report report = scanSpan(archive.bytes);
    CHECK(report.hasError(IssueCode::MetadataTruncated) ||
          report.hasError(IssueCode::NumberTruncated));
}

TEST_CASE(benign_store_archive_passes_with_stats) {
    const std::vector<uint8_t> payload = simplePayload("hello-7z-guard");
    BuiltArchive archive = buildStoreArchive(payload);
    Report report = scanSpan(archive.bytes);
    if (!report.accepted) {
        for (const auto& issue : report.issues) {
            std::printf("    unexpected issue [%s] %s\n",
                        szguard::issueCodeName(issue.code),
                        issue.message.c_str());
        }
    }
    CHECK_TRUE(report.accepted);
    CHECK_EQ(report.folderCount, 1u);
    CHECK_EQ(report.streamsScopeCount, 1u);
    CHECK_EQ(report.packIntervals.size(), 1u);
    CHECK_EQ(report.totalPackBytes, payload.size());
    CHECK_EQ(report.totalUnpackBytes, payload.size());
    CHECK_EQ(report.maxEncodedDepthReached, 0);
    CHECK_EQ(report.nextHeaderAbsoluteOffset, archive.nextHeaderAbs);
    CHECK(report.folders[0].cyclic == false);
    CHECK_EQ(report.folders[0].packBytes, payload.size());
    CHECK_EQ(report.folders[0].unpackBytes, payload.size());
}

TEST_CASE(file_scan_roundtrip_and_missing_file) {
    const std::string path = "szguard_test_sample.7z";
    {
        BuiltArchive archive = buildStoreArchive(simplePayload("file-scan"));
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        CHECK_TRUE(output.good());
        output.write(reinterpret_cast<const char*>(archive.bytes.data()),
                     static_cast<std::streamsize>(archive.bytes.size()));
        output.close();
    }
    Report report = scanFile(path);
    CHECK_TRUE(report.accepted);
    CHECK_EQ(report.folderCount, 1u);
    std::remove(path.c_str());

    Report missing = scanFile("/nonexistent/szguard-does-not-exist.7z");
    CHECK(missing.hasError(IssueCode::IoError));
}
