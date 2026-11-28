#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "cabaudit/cab_audit.h"
#include "cab_test_builder.h"

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        ++g_checks;                                                        \
        if (!(condition)) {                                                \
            ++g_failures;                                                  \
            std::cerr << "FAIL: " << #condition << " (" << __FILE__ << ":" \
                      << __LINE__ << ")\n";                                \
        }                                                                  \
    } while (0)

using cabaudit::CabAuditConfig;
using cabaudit::CabStatus;
using cabaudit::auditBuffer;
using cabaudit::csum32;
using cabaudit::test::CabBlockSpec;
using cabaudit::test::CabBuildOptions;
using cabaudit::test::CabFileSpec;
using cabaudit::test::CabFolderSpec;
using cabaudit::test::buildCab;
using cabaudit::test::payloadOf;

CabBlockSpec makeBlock(std::vector<uint8_t> payload) {
    return CabBlockSpec{std::move(payload), 0};
}

CabFolderSpec makeFolder(std::vector<std::vector<uint8_t>> blocks,
                         uint16_t typeCompress = 0) {
    CabFolderSpec spec;
    spec.typeCompress = typeCompress;
    for (auto& payload : blocks) {
        spec.blocks.push_back(makeBlock(std::move(payload)));
    }
    return spec;
}

CabFileSpec makeFile(std::string name, uint32_t size, uint32_t offset = 0,
                     uint16_t folderIndex = 0) {
    CabFileSpec spec;
    spec.name = std::move(name);
    spec.cbFile = size;
    spec.uoffFolderStart = offset;
    spec.iFolder = folderIndex;
    return spec;
}

void testCsum32Vectors() {
    const uint8_t empty[1] = {0};
    CHECK(csum32(0, nullptr, 0) == 0u);
    CHECK(csum32(0, empty, 0) == 0u);

    const uint8_t word[4] = {1, 2, 3, 4};
    CHECK(csum32(0, word, 4) == 0x04030201u);

    const uint8_t one[1] = {0xAA};
    CHECK(csum32(0, one, 1) == 0xAA000000u);

    const uint8_t two[2] = {0xBB, 0xAA};
    CHECK(csum32(0, two, 2) == 0xBBAA0000u);

    const uint8_t three[3] = {0xCC, 0xBB, 0xAA};
    CHECK(csum32(0, three, 3) == 0xCCBBAA00u);

    const uint8_t five[5] = {1, 2, 3, 4, 0xAA};
    CHECK(csum32(0, five, 5) == (0x04030201u ^ 0xAA000000u));

    CHECK(csum32(0xDEADBEEFu, word, 4) ==
          (0xDEADBEEFu ^ 0x04030201u));
}

void testValidSingleFolder() {
    const auto payloadA = payloadOf(100);
    const auto payloadB = payloadOf(50, 0x10);
    auto cab = buildCab(
        {makeFolder({payloadA, payloadB})},
        {makeFile("alpha.txt", 100), makeFile("sub\\beta.bin", 50, 100)});

    const auto report = auditBuffer(cab);
    CHECK(report.status == CabStatus::Ok);
    CHECK(report.folderCount == 1u);
    CHECK(report.fileCount == 2u);
    CHECK(report.totalUncompressedBytes == 150u);
    CHECK(report.totalCompressedBytes == 150u);
    CHECK(report.folders.size() == 1u);
    CHECK(report.folders[0].dataBlockCount == 2u);
    CHECK(report.folders[0].typeCompress == 0u);
    CHECK(report.files[1].name == "sub\\beta.bin");
}

void testValidMultiFolder() {
    auto cab = buildCab(
        {makeFolder({payloadOf(64)}),
         makeFolder({payloadOf(96, 7)}, 1)},
        {makeFile("a.dat", 64, 0, 0), makeFile("b.dat", 96, 0, 1)});

    const auto report = auditBuffer(cab);
    CHECK(report.status == CabStatus::Ok);
    CHECK(report.folders.size() == 2u);
    CHECK(report.folders[0].totalUncompressedBytes == 64u);
    CHECK(report.folders[1].totalUncompressedBytes == 96u);
    CHECK(report.folders[1].typeCompress == 1u);
    CHECK(report.totalUncompressedBytes == 160u);
}

void testZeroChecksumAccepted() {
    CabBuildOptions options;
    options.zeroAllChecksums = true;
    auto cab = buildCab({makeFolder({payloadOf(32)})},
                        {makeFile("a", 32)}, options);
    CHECK(auditBuffer(cab).status == CabStatus::Ok);
}

void testForgedChecksumRejected() {
    CabBuildOptions options;
    options.corruptChecksum = true;
    options.corruptBlockIndex = 0;
    auto cab = buildCab({makeFolder({payloadOf(32)})},
                        {makeFile("a", 32)}, options);
    CHECK(auditBuffer(cab).status == CabStatus::ChecksumMismatch);
}

void testTrailingPolyglotRejected() {
    auto cab = buildCab({makeFolder({payloadOf(16)})}, {makeFile("a", 16)});
    const std::vector<uint8_t> zipMagic = {'P', 'K', 0x03, 0x04};
    cab.insert(cab.end(), zipMagic.begin(), zipMagic.end());
    CHECK(auditBuffer(cab).status == CabStatus::SizeMismatch);
}

void testLeadingPolyglotRejected() {
    auto cab = buildCab({makeFolder({payloadOf(16)})}, {makeFile("a", 16)});
    std::vector<uint8_t> smuggled = {0x4d, 0x5a, 0x90, 0x00};
    smuggled.insert(smuggled.end(), cab.begin(), cab.end());
    CHECK(auditBuffer(smuggled).status == CabStatus::BadSignature);
}

void testBadSignature() {
    auto cab = buildCab({makeFolder({payloadOf(8)})}, {makeFile("a", 8)});
    cab[0] = 'X';
    CHECK(auditBuffer(cab).status == CabStatus::BadSignature);
}

void testReservedFieldNonZero() {
    auto cab = buildCab({makeFolder({payloadOf(8)})}, {makeFile("a", 8)});
    cabaudit::test::putU32(cab, 4, 0x1);
    CHECK(auditBuffer(cab).status == CabStatus::ReservedFieldNonZero);
}

void testTruncated() {
    auto cab = buildCab({makeFolder({payloadOf(8)})}, {makeFile("a", 8)});
    cab.resize(10);
    const auto report = auditBuffer(cab);
    CHECK(report.status == CabStatus::Truncated ||
          report.status == CabStatus::SizeMismatch);
}

void testDataBlockPhysicalOverlap() {
    auto folders = std::vector<CabFolderSpec>{
        makeFolder({payloadOf(64)}), makeFolder({payloadOf(32, 9)})};
    const auto files = std::vector<CabFileSpec>{
        makeFile("a", 64, 0, 0), makeFile("b", 32, 0, 1)};

    // A valid image reveals the first block's physical offset via its folder.
    const auto reference = buildCab(folders, files);
    const auto goodReport = auditBuffer(reference);
    CHECK(goodReport.status == CabStatus::Ok);
    const uint32_t firstBlockOffset = goodReport.folders[0].coffCabStart;
    CHECK(firstBlockOffset != 0u);
    folders[1].overrideOffset = true;
    folders[1].forcedOffset = firstBlockOffset;

    auto cab = buildCab(folders, files);
    CHECK(auditBuffer(cab).status == CabStatus::DataRegionOverlap);
}

void testDataBlockCoveringMetadataRejected() {
    // A normal image tells us the file table's true end. We then move the file
    // table forward to create a metadata gap and force the data block into that
    // gap: every table stays parseable while the block covers metadata bytes.
    const auto baseFolders =
        std::vector<CabFolderSpec>{makeFolder({payloadOf(24)})};
    const auto baseFiles = std::vector<CabFileSpec>{makeFile("a", 24)};
    const auto base = buildCab(baseFolders, baseFiles);
    const auto baseReport = auditBuffer(base);
    CHECK(baseReport.status == CabStatus::Ok);

    CabBuildOptions options;
    options.forceCoffFiles = true;
    options.forcedCoffFiles =
        static_cast<uint32_t>(baseReport.metadataSize) + 32u;

    auto hostile = baseFolders;
    hostile[0].overrideOffset = true;
    hostile[0].forcedOffset =
        static_cast<uint32_t>(baseReport.metadataSize) + 8u;
    auto cab = buildCab(hostile, baseFiles, options);
    CHECK(auditBuffer(cab).status == CabStatus::DataRegionOverlap);
}

void testFileRangeOverflow() {
    auto cab = buildCab(
        {makeFolder({payloadOf(64)})},
        {makeFile("a", 64), makeFile("wrap", 16, 0xfffffff0u)});
    CHECK(auditBuffer(cab).status == CabStatus::FileOffsetOverflow);
}

void testFileRangeOutOfBounds() {
    auto cab = buildCab(
        {makeFolder({payloadOf(64)})},
        {makeFile("a", 64), makeFile("b", 8, 60)});
    CHECK(auditBuffer(cab).status == CabStatus::FileRangeOutOfBounds);
}

void testFileRangeOverlap() {
    auto cab = buildCab(
        {makeFolder({payloadOf(64)})},
        {makeFile("a", 40), makeFile("b", 24, 20)});
    CHECK(auditBuffer(cab).status == CabStatus::FileRangeOverlap);
}

void testFolderIndexOutOfRange() {
    auto cab = buildCab({makeFolder({payloadOf(8)})},
                        {makeFile("a", 8, 0, 9)});
    CHECK(auditBuffer(cab).status == CabStatus::FileFolderIndexOutOfRange);
}

void testPathTraversal() {
    const auto folders =
        std::vector<CabFolderSpec>{makeFolder({payloadOf(8)})};
    for (const std::string& bad :
         {"../evil.dll", "sub/../../evil.dll", "..\\evil.dll",
          "folder/../evil.dll", ".."}) {
        auto cab = buildCab(folders, {makeFile(bad, 8)});
        CHECK(auditBuffer(cab).status == CabStatus::IllegalPath);
    }
}

void testAbsolutePathAndDrive() {
    const auto folders =
        std::vector<CabFolderSpec>{makeFolder({payloadOf(8)})};
    for (const std::string& bad :
         {"\\Windows\\System32\\evil.dll", "/Windows/System32/evil.dll",
          "C:\\Windows\\System32\\evil.dll", "c:evil.dll",
          "report.txt:secret", "evil\x01.dll"}) {
        auto cab = buildCab(folders, {makeFile(bad, 8)});
        CHECK(auditBuffer(cab).status == CabStatus::IllegalPath);
    }
}

void testCaseInsensitiveDuplicate() {
    auto cab = buildCab(
        {makeFolder({payloadOf(16)})},
        {makeFile("Config\\Driver.INF", 8),
         makeFile("config\\driver.inf", 8, 8)});
    CHECK(auditBuffer(cab).status == CabStatus::DuplicateFileName);
}

void testReserveHeaderParsing() {
    CabBuildOptions options;
    options.cbCFHeader = 4;
    options.cbCFFolder = 2;
    options.cbCFData = 1;
    auto cab = buildCab({makeFolder({payloadOf(20)})},
                        {makeFile("a", 20)}, options);
    const auto report = auditBuffer(cab);
    CHECK(report.status == CabStatus::Ok);
    CHECK(report.headerSize > 36u);
}

void testMultiVolumeRejected() {
    CabBuildOptions options;
    options.nextCabinet = true;
    auto cab = buildCab({makeFolder({payloadOf(8)})},
                        {makeFile("a", 8)}, options);
    CHECK(auditBuffer(cab).status == CabStatus::MultiVolumeCabinet);

    CabAuditConfig permissive;
    permissive.rejectMultiVolume = false;
    CHECK(auditBuffer(cab, permissive).status == CabStatus::Ok);
}

void testUnknownFlagsRejected() {
    auto cab = buildCab({makeFolder({payloadOf(8)})}, {makeFile("a", 8)});
    cabaudit::test::putU16(cab, 30, 0x8000);
    CHECK(auditBuffer(cab).status == CabStatus::BadFlags);
}

void testBadCompressionType() {
    auto folders =
        std::vector<CabFolderSpec>{makeFolder({payloadOf(8)})};
    folders[0].typeCompress = 0x0007;
    auto cab = buildCab(folders, {makeFile("a", 8)});
    CHECK(auditBuffer(cab).status == CabStatus::BadCompressionType);
}

void testKnownCompressionTypes() {
    const uint16_t types[] = {
        0u, 1u, static_cast<uint16_t>(2u | (7u << 8)),
        static_cast<uint16_t>(3u | (21u << 8))};
    for (uint16_t type : types) {
        auto folders =
            std::vector<CabFolderSpec>{makeFolder({payloadOf(8)}, type)};
        auto cab = buildCab(folders, {makeFile("a", 8)});
        CHECK(auditBuffer(cab).status == CabStatus::Ok);
    }
}

void testBlockSizeLimits() {
    CabBuildOptions noChecksum;
    noChecksum.zeroAllChecksums = true;
    const auto baseFolders =
        std::vector<CabFolderSpec>{makeFolder({payloadOf(8)})};
    const auto baseFiles = std::vector<CabFileSpec>{makeFile("a", 8)};
    const auto baseReport = auditBuffer(buildCab(baseFolders, baseFiles));
    CHECK(baseReport.status == CabStatus::Ok);
    const size_t blockOffset = baseReport.folders[0].coffCabStart;

    auto cab = buildCab(baseFolders, baseFiles, noChecksum);
    cabaudit::test::putU16(cab, blockOffset + 6u, 32769u);
    CHECK(auditBuffer(cab).status == CabStatus::DataBlockTooLarge);

    // A real block whose declared cbData exceeds the 38912-byte ceiling; the
    // oversized body is present so the limit check fires before bounds.
    CabBlockSpec largeBlock{payloadOf(32768u + 6144u), 32768};
    CabFolderSpec largeFolder;
    largeFolder.blocks.push_back(largeBlock);
    const auto largeFiles = std::vector<CabFileSpec>{
        makeFile("a", 32768u)};
    const auto largeReport =
        auditBuffer(buildCab({largeFolder}, largeFiles, noChecksum));
    CHECK(largeReport.status == CabStatus::Ok);
    const size_t largeBlockOffset = largeReport.folders[0].coffCabStart;
    auto cab2 = buildCab({largeFolder}, largeFiles, noChecksum);
    cabaudit::test::putU16(cab2, largeBlockOffset + 4u,
                          static_cast<uint16_t>(32768u + 6144u + 1u));
    CHECK(auditBuffer(cab2).status == CabStatus::DataBlockTooLarge);
}

void testBombUncompressedSize() {
    // One stored byte claims to expand into 20 KiB across blocks.
    CabBlockSpec blockSpec{std::vector<uint8_t>{0x5a}, 20000};
    CabFolderSpec folderSpec;
    folderSpec.blocks.push_back(blockSpec);
    auto cab = buildCab({folderSpec}, {makeFile("a", 20000)});

    CabAuditConfig config;
    config.maxUncompressedBytes = 1024;
    config.maxCompressionRatio = 1.0e9;
    CHECK(auditBuffer(cab, config).status == CabStatus::BombUncompressedSize);
}

void testBombCompressionRatio() {
    CabBlockSpec blockSpec{std::vector<uint8_t>(100, 0x5a), 30000};
    CabFolderSpec folderSpec;
    folderSpec.blocks.push_back(blockSpec);
    auto cab = buildCab({folderSpec}, {makeFile("a", 30000)});

    CabAuditConfig config;
    config.maxCompressionRatio = 10.0;
    config.maxUncompressedBytes = 64ULL * 1024ULL * 1024ULL;
    CHECK(auditBuffer(cab, config).status == CabStatus::BombCompressionRatio);
}

void testEmptyBufferAndLimits() {
    CHECK(auditBuffer(nullptr, 0).status == CabStatus::Truncated);
    const std::vector<uint8_t> tiny = {'M', 'S', 'C', 'F'};
    CHECK(auditBuffer(tiny).status == CabStatus::Truncated);
}

void testMetadataOverlap() {
    // Force coffFiles into the middle of the CFFOLDER table.
    auto cab = buildCab(
        {makeFolder({payloadOf(8)}), makeFolder({payloadOf(8)})},
        {makeFile("a", 8, 0, 0)});
    cabaudit::test::putU32(cab, 16, 40u);
    CHECK(auditBuffer(cab).status == CabStatus::MetadataOverlap);
}

void testZeroLengthFileAndSubdirs() {
    // A zero-length file occupies an empty, non-overlapping logical range and
    // must be accepted; nested subdirectory names are legitimate.
    auto cab = buildCab(
        {makeFolder({payloadOf(8)})},
        {makeFile("empty.log", 0), makeFile("dir\\data.bin", 8, 0)});
    const auto report = auditBuffer(cab);
    CHECK(report.status == CabStatus::Ok);
    CHECK(report.files.size() == 2u);
}

void testUncAndTrailingDotPaths() {
    const auto folders =
        std::vector<CabFolderSpec>{makeFolder({payloadOf(8)})};
    for (const std::string& bad :
         {"\\\\server\\share\\evil.dll", "dir\\..", "a/../b/..\\c"}) {
        auto cab = buildCab(folders, {makeFile(bad, 8)});
        CHECK(auditBuffer(cab).status == CabStatus::IllegalPath);
    }
}

}  // namespace

int main() {
    testCsum32Vectors();
    testValidSingleFolder();
    testValidMultiFolder();
    testZeroChecksumAccepted();
    testForgedChecksumRejected();
    testTrailingPolyglotRejected();
    testLeadingPolyglotRejected();
    testBadSignature();
    testReservedFieldNonZero();
    testTruncated();
    testDataBlockPhysicalOverlap();
    testDataBlockCoveringMetadataRejected();
    testFileRangeOverflow();
    testFileRangeOutOfBounds();
    testFileRangeOverlap();
    testFolderIndexOutOfRange();
    testPathTraversal();
    testAbsolutePathAndDrive();
    testCaseInsensitiveDuplicate();
    testReserveHeaderParsing();
    testMultiVolumeRejected();
    testUnknownFlagsRejected();
    testBadCompressionType();
    testKnownCompressionTypes();
    testBlockSizeLimits();
    testBombUncompressedSize();
    testBombCompressionRatio();
    testEmptyBufferAndLimits();
    testMetadataOverlap();
    testZeroLengthFileAndSubdirs();
    testUncAndTrailingDotPaths();

    if (g_failures == 0) {
        std::cout << "All " << g_checks << " checks passed\n";
        return 0;
    }
    std::cout << g_failures << " / " << g_checks << " checks failed\n";
    return 1;
}
