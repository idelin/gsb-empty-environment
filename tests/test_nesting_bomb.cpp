#include "fixture_builder.hpp"
#include "minitest.hpp"

#include "szguard/sevenzip_guard.hpp"

#include <cstdint>
#include <vector>

using namespace fix;
using szguard::IssueCode;
using szguard::Limits;
using szguard::Report;

namespace {

std::vector<uint8_t> benignFinalHeader(size_t payloadSize) {
    const std::vector<uint8_t> payload(payloadSize, 0x61);
    FolderSpec folder;
    folder.coders = {CoderSpec{{0x00}}};
    folder.unpackSizes = {payloadSize};
    const std::vector<uint8_t> pack = buildPackInfo(0, {payloadSize});
    const std::vector<uint8_t> unpack = buildUnpackInfo({folder});
    const std::vector<uint8_t> sequence = buildSequence({pack, unpack});
    return buildHeader(sequence);
}

std::vector<uint8_t> bombFinalHeader(uint64_t packSize, uint64_t unpackSize) {
    FolderSpec folder;
    folder.coders = {CoderSpec{{0x00}}};
    folder.unpackSizes = {unpackSize};
    const std::vector<uint8_t> pack = buildPackInfo(0, {packSize});
    const std::vector<uint8_t> unpack = buildUnpackInfo({folder});
    const std::vector<uint8_t> sequence = buildSequence({pack, unpack});
    return buildHeader(sequence);
}

}  // namespace

TEST_CASE(bomb_single_folder_ratio_exceeded) {
    // 1 byte packed -> 10000 bytes unpacked: ratio 10000 > default 1024.
    const std::vector<uint8_t> header = bombFinalHeader(1, 10000);
    Archive archive;
    archive.addRegion(std::vector<uint8_t>(1, 0x00));
    BuiltArchive built = archive.finalize(header);
    Report report = scanBuilt(built);
    const auto* issue = findIssue(report, IssueCode::BombFolderRatio);
    CHECK(issue != nullptr);
    CHECK_FALSE(report.accepted);
}

TEST_CASE(bomb_ratio_boundary_exact_budget_accepted) {
    // pack=1024, unpack=1024*1024 -> ratio exactly 1024 (budget inclusive).
    const uint64_t packSize = 1024;
    const uint64_t unpackSize = packSize * 1024;
    const std::vector<uint8_t> header = bombFinalHeader(packSize, unpackSize);
    Archive archive;
    archive.addRegion(std::vector<uint8_t>(packSize, 0x00));
    BuiltArchive built = archive.finalize(header);
    Report report = scanBuilt(built);
    CHECK_FALSE(report.hasError(IssueCode::BombFolderRatio));
    CHECK_FALSE(report.hasError(IssueCode::BombTotalRatio));
    CHECK_TRUE(report.accepted);
}

TEST_CASE(bomb_aggregate_ratio_across_folders) {
    // Two folders: each 100 pack -> 5000 unpack (per-folder ratio 50,
    // tolerated by a loose per-folder budget), aggregate ratio 10000/200=50
    // which exceeds the tight total budget of 16.
    FolderSpec first;
    first.coders = {CoderSpec{{0x00}}};
    first.unpackSizes = {5000};
    FolderSpec second;
    second.coders = {CoderSpec{{0x00}}};
    second.unpackSizes = {5000};
    const std::vector<uint8_t> pack = buildPackInfo(0, {100, 100});
    const std::vector<uint8_t> unpack = buildUnpackInfo({first, second});
    const std::vector<uint8_t> sequence = buildSequence({pack, unpack});
    const std::vector<uint8_t> header = buildHeader(sequence);

    Archive archive;
    archive.addRegion(std::vector<uint8_t>(200, 0x00));
    BuiltArchive built = archive.finalize(header);

    Limits limits;
    limits.maxFolderRatio = 100000;
    limits.maxTotalRatio = 16;
    limits.maxFolderUnpackBytes = UINT64_MAX;
    limits.maxTotalUnpackBytes = UINT64_MAX;
    Report report = scanBuilt(built, limits);
    CHECK_FALSE(report.hasError(IssueCode::BombFolderRatio));
    CHECK(report.hasError(IssueCode::BombTotalRatio));
}

TEST_CASE(bomb_absolute_size_ceiling) {
    Limits limits;
    limits.maxFolderRatio = UINT64_MAX;  // Disable ratio.
    limits.maxTotalRatio = UINT64_MAX;
    limits.maxFolderUnpackBytes = 4096;
    limits.maxTotalUnpackBytes = 8192;
    const std::vector<uint8_t> header = bombFinalHeader(1, 1 << 20);
    Archive archive;
    archive.addRegion(std::vector<uint8_t>(1, 0x00));
    BuiltArchive built = archive.finalize(header);
    Report report = scanBuilt(built, limits);
    CHECK(report.hasError(IssueCode::BombAbsoluteSize));
}

TEST_CASE(encoded_copy_chain_benign_recurses_to_final_header) {
    const std::vector<uint8_t> payload(16, 0x42);
    const std::vector<uint8_t> finalHeader = benignFinalHeader(payload.size());
    BuiltArchive archive = buildCopyChain(finalHeader, 3, {payload});
    Report report = scanBuilt(archive);
    if (!report.accepted) {
        for (const auto& issue : report.issues) {
            std::printf("    unexpected [%s] depth=%d %s\n",
                        szguard::issueCodeName(issue.code), issue.depth,
                        issue.message.c_str());
        }
    }
    CHECK_TRUE(report.accepted);
    CHECK_EQ(report.maxEncodedDepthReached, 3);
    // Three EncodedHeader wrapper folders + one final Header folder.
    CHECK_EQ(report.folderCount, 4u);
}

TEST_CASE(encoded_chain_reaches_deep_bomb_with_depth_attribution) {
    const std::vector<uint8_t> bombHeader = bombFinalHeader(1, 100000);
    BuiltArchive archive =
        buildCopyChain(bombHeader, 3, {std::vector<uint8_t>(1, 0x00)});
    Report report = scanBuilt(archive);
    const auto* issue = findIssue(report, IssueCode::BombFolderRatio);
    CHECK(issue != nullptr);
    CHECK_EQ(issue->depth, 3);  // Final plain Header sits at depth 3.
    CHECK(report.hasError(IssueCode::EncodedHeaderDepthExceeded) == false);
}

TEST_CASE(encoded_header_depth_limit_custom_enforced) {
    const std::vector<uint8_t> finalHeader = benignFinalHeader(8);
    BuiltArchive archive = buildCopyChain(finalHeader, 4,
                                           {std::vector<uint8_t>(8, 0x00)});
    Limits limits;
    limits.maxEncodedHeaderDepth = 2;
    Report report = scanBuilt(archive, limits);
    const auto* issue =
        findIssue(report, IssueCode::EncodedHeaderDepthExceeded);
    CHECK(issue != nullptr);
    CHECK_EQ(issue->depth, 2);
    CHECK_FALSE(report.accepted);
}

TEST_CASE(encoded_header_depth_limit_default_enforced) {
    const std::vector<uint8_t> finalHeader = benignFinalHeader(8);
    BuiltArchive archive = buildCopyChain(finalHeader, 10,
                                           {std::vector<uint8_t>(8, 0x00)});
    Report report = scanBuilt(archive);  // Default depth budget = 8.
    CHECK(report.hasError(IssueCode::EncodedHeaderDepthExceeded));
    CHECK_FALSE(report.accepted);
}

TEST_CASE(encoded_header_opaque_codec_warns_then_fails_closed) {
    // EncodedHeader with an LZMA coder: metadata is auditable but the
    // inner Header cannot be extracted without a codec.
    FolderSpec folder;
    CoderSpec lzma;
    lzma.id = {0x03, 0x01, 0x01};
    lzma.properties = {0x5D, 0x00, 0x00, 0x01, 0x00};
    folder.coders = {lzma};
    folder.unpackSizes = {64};
    const std::vector<uint8_t> pack = buildPackInfo(0, {32});
    const std::vector<uint8_t> unpack = buildUnpackInfo({folder});
    const std::vector<uint8_t> sequence = buildSequence({pack, unpack});
    const std::vector<uint8_t> encoded = buildEncodedHeader(sequence);

    Archive archive;
    archive.addRegion(std::vector<uint8_t>(32, 0x11));
    BuiltArchive built = archive.finalize(encoded);

    Report permissive = scanBuilt(built);
    CHECK(hasCode(permissive, IssueCode::EncodedHeaderOpaque));
    CHECK_EQ(permissive.warningCount(), 1u);
    CHECK_TRUE(permissive.accepted);  // Warning only by default.

    Limits strict;
    strict.allowOpaqueEncodedHeaders = false;
    Report failClosed = scanBuilt(built, strict);
    CHECK(failClosed.hasError(IssueCode::EncodedHeaderOpaque));
    CHECK_FALSE(failClosed.accepted);
}

TEST_CASE(multi_folder_archive_with_files_info_passes) {
    const std::vector<uint8_t> nameUtf16 = {
        'a', 0x00, '.', 0x00, 't', 0x00, 'x', 0x00, 't', 0x00};
    const std::vector<uint8_t> filesInfo =
        buildFilesInfo(1, {{0x11, nameUtf16}});

    FolderSpec first;
    first.coders = {CoderSpec{{0x00}}};
    first.unpackSizes = {4};
    FolderSpec second;
    second.coders = {CoderSpec{{0x00}}};
    second.unpackSizes = {6};
    const std::vector<uint8_t> pack = buildPackInfo(0, {4, 6});
    const std::vector<uint8_t> unpack = buildUnpackInfo({first, second});
    const std::vector<uint8_t> sequence = buildSequence({pack, unpack});
    const std::vector<uint8_t> header = buildHeader(sequence, filesInfo);

    Archive archive;
    archive.addRegion(simplePayload("data"));
    archive.addRegion(simplePayload("more!!"));
    BuiltArchive built = archive.finalize(header);
    Report report = scanBuilt(built);
    if (!report.accepted) {
        for (const auto& issue : report.issues) {
            std::printf("    unexpected [%s] %s\n",
                        szguard::issueCodeName(issue.code),
                        issue.message.c_str());
        }
    }
    CHECK_TRUE(report.accepted);
    CHECK_EQ(report.folderCount, 2u);
    CHECK_EQ(report.totalUnpackBytes, 10u);
    CHECK_EQ(report.totalPackBytes, 10u);
}
