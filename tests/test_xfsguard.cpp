// SPDX-License-Identifier: MIT
//
// Dependency-free unit tests for xfsguard.  Covers the six required
// scenarios: valid XFS v5 image, CRC-32C zeroed-field verification,
// di_forkoff fork overlap, 128-bit bitfield boundary overflow, B+Tree
// sibling cycles and cross-inode physical block overlap, plus additional
// tamper / negative-path coverage.

#include "xfsguard/crc32c.hpp"
#include "xfsguard/extent.hpp"
#include "xfsguard/format.hpp"
#include "xfsguard/xfsguard.hpp"

#include "xfs_fixture.hpp"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                            \
    do {                                                                           \
        ++g_checks;                                                                \
        if (!(condition)) {                                                       \
            ++g_failures;                                                          \
            std::cerr << "  CHECK failed: " #condition " (" << __FILE__ << ":"    \
                      << __LINE__ << ")\n";                                        \
        }                                                                          \
    } while (0)

#define CHECK_EQ(actual, expected)                                                 \
    do {                                                                           \
        const auto _actual = (actual);                                             \
        const auto _expected = (expected);                                          \
        ++g_checks;                                                                \
        if (!(_actual == _expected)) {                                             \
            ++g_failures;                                                          \
            std::cerr << "  CHECK_EQ failed: " #actual "=" << _actual              \
                      << " vs " #expected "=" << _expected << " (" << __FILE__     \
                      << ":"                                                       \
                      << __LINE__ << ")\n";                                        \
        }                                                                          \
    } while (0)

using namespace xfsguard;
using namespace xfsguard_test;

// Independent bit-at-a-time CRC-32C implementation used to cross-check the
// table-driven library implementation.
uint32_t crc32cBitwise(const uint8_t* data, size_t length) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for ( int bit = 0; bit < 8; ++bit) {
            if (crc & 1u) {
                crc = (crc >> 1) ^ 0x82F63B78u;
            } else {
                crc >>= 1;
            }
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

void printIssues(const Report& report) {
    for (const Issue& issue : report.issues) {
        std::cerr << "    " << issue.codeName << ": " << issue.message << "\n";
    }
}

// ---------------------------------------------------------------------------
// 1. CRC-32C vectors and the "zero the checksum field" rule.
// ---------------------------------------------------------------------------
void test_crc32c() {
    const char* vector = "123456789";
    CHECK_EQ(crc32c(reinterpret_cast<const uint8_t*>(vector), 9),
             0xE3069283u);
    CHECK_EQ(crc32cBitwise(reinterpret_cast<const uint8_t*>(vector), 9),
             0xE3069283u);

    std::vector<uint8_t> buffer(128);
    for (size_t i = 0; i < buffer.size(); ++i) {
        buffer[i] = static_cast<uint8_t>((i * 31 + 7) & 0xFF);
    }
    CHECK_EQ(crc32c(buffer.data(), buffer.size()),
             crc32cBitwise(buffer.data(), buffer.size()));

    const size_t crcOffset = 32;
    beStore32(buffer.data() + crcOffset, 0xDEADBEEFu);
    const uint32_t zeroed =
        crc32cZeroedField(buffer.data(), buffer.size(), crcOffset);

    std::vector<uint8_t> zeroedCopy = buffer;
    std::memset(zeroedCopy.data() + crcOffset, 0, 4);
    CHECK_EQ(zeroed, crc32cBitwise(zeroedCopy.data(), zeroedCopy.size()));
    CHECK(!crc32cVerifyBe(buffer.data(), buffer.size(), crcOffset));

    beStore32(buffer.data() + crcOffset, zeroed);
    CHECK(crc32cVerifyBe(buffer.data(), buffer.size(), crcOffset));
}

// ---------------------------------------------------------------------------
// 2. 128-bit bit-packed extent decoding at field boundaries.
// ---------------------------------------------------------------------------
void test_extent_bitfields() {
    ExtentRecord known{false, 0, 12345, 8};
    uint8_t packed[BMBT_REC_SIZE];
    encodeBmbtRec(packed, known);
    const uint8_t expectedBytes[16] = {
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x06, 0x07, 0x20, 0x00, 0x08};
    CHECK(std::memcmp(packed, expectedBytes, BMBT_REC_SIZE) == 0);

    ExtentRecord decoded = decodeBmbtRec(packed);
    CHECK(!decoded.state);
    CHECK_EQ(decoded.startOff, 0u);
    CHECK_EQ(decoded.startBlock, 12345u);
    CHECK_EQ(decoded.blockCount, 8u);

    uint8_t allOnes[BMBT_REC_SIZE];
    std::memset(allOnes, 0xFF, sizeof(allOnes));
    ExtentRecord boundary = decodeBmbtRec(allOnes);
    CHECK(boundary.state);
    CHECK_EQ(boundary.startOff, BMBT_STARTOFF_MAX);
    CHECK_EQ(boundary.startBlock, BMBT_STARTBLOCK_MAX);
    CHECK_EQ(boundary.blockCount, BMBT_BLOCKCOUNT_MAX);

    // Round trip a pattern that straddles the l0/l1 split of startblock.
    ExtentRecord pattern{true, 0x123456789ABULL, 0x123456789ABCULL,
                         0x123456u};
    // Values are masked to their field widths on encode.
    uint8_t rec[BMBT_REC_SIZE];
    encodeBmbtRec(rec, pattern);
    ExtentRecord rt = decodeBmbtRec(rec);
    CHECK(rt.state);
    CHECK_EQ(rt.startOff, pattern.startOff & BMBT_STARTOFF_MAX);
    CHECK_EQ(rt.startBlock, pattern.startBlock & BMBT_STARTBLOCK_MAX);
    CHECK_EQ(rt.blockCount,
             static_cast<uint32_t>(pattern.blockCount) &
                 BMBT_BLOCKCOUNT_MAX);

    uint64_t end = 0;
    CHECK(intervalEndOverflow(UINT64_MAX - 2, 5, &end));
    CHECK(!intervalEndOverflow(100, 200, &end));
    CHECK_EQ(end, 300u);
}

// ---------------------------------------------------------------------------
// 3. Happy path: the synthetic valid XFS v5 image must scan clean.
// ---------------------------------------------------------------------------
void test_valid_image() {
    Image image = buildValidImage();
    Report report = scanImage(image.data.data(), image.data.size());
    if (!report.clean) printIssues(report);
    CHECK(report.clean);
    CHECK(!report.fatal);
    CHECK_EQ(report.errorCount(), 0u);

    CHECK_EQ(report.stats.blockSize, kBlockSize);
    CHECK_EQ(report.stats.inodeSize, kInodeSize);
    CHECK_EQ(report.stats.agBlocks, kAgBlocks);
    CHECK_EQ(report.stats.agCount, kAgCount);
    CHECK_EQ(report.stats.agsScanned, 2u);
    CHECK_EQ(report.stats.agfCrcOk, 2u);
    CHECK_EQ(report.stats.agiCrcOk, 2u);
    CHECK_EQ(report.stats.inodesParsed, 4u);
    CHECK(report.stats.extentRecords == 7);
    CHECK(report.stats.inobtRecords >= 2u);
    CHECK(report.stats.btreeBlocksVisited >= 3u);
    CHECK(report.conflicts.empty());
}

// ---------------------------------------------------------------------------
// 4. CRC-32C tampering at every metadata level (field zeroing is internal).
// ---------------------------------------------------------------------------
void test_crc_tamper_detection() {
    {
        Image image = buildValidImage();
        image.data[256] ^= 0xFF; // unused padding inside the SB sector
        Report report = scanImage(image.data.data(), image.data.size());
        CHECK(report.hasCode(IssueCode::SbCrcMismatch));
        CHECK_EQ(report.stats.agsScanned, 2u); // scan continues past SB CRC
    }
    {
        Image image = buildValidImage();
        image.data[blockOffset(0, AG_BLOCK_AGF) + 0x100] ^= 0x01;
        Report report = scanImage(image.data.data(), image.data.size());
        CHECK(report.hasCode(IssueCode::AgfCrcMismatch));
    }
    {
        Image image = buildValidImage();
        image.data[blockOffset(0, AG_BLOCK_AGI) + 0x100] ^= 0x01;
        Report report = scanImage(image.data.data(), image.data.size());
        CHECK(report.hasCode(IssueCode::AgiCrcMismatch));
    }
    {
        Image image = buildValidImage();
        image.data[inodeSlotOffset(0, 128) + 0x180] ^= 0xFF;
        Report report = scanImage(image.data.data(), image.data.size());
        CHECK(report.hasCode(IssueCode::InodeCrcMismatch));
    }
    {
        Image image = buildValidImage();
        image.data[blockOffset(0, 48) + 0x100] ^= 0xFF; // BMAP leaf
        Report report = scanImage(image.data.data(), image.data.size());
        CHECK(report.hasCode(IssueCode::BtreeCrcMismatch));
    }
    {
        Image image = buildValidImage();
        image.data[blockOffset(0, 6) + 0x100] ^= 0xFF; // INOBT leaf
        Report report = scanImage(image.data.data(), image.data.size());
        CHECK(report.hasCode(IssueCode::BtreeCrcMismatch));
    }
    {
        // With CRC verification disabled the padding-only SB mutation is
        // not reported as a CRC failure and the structurally valid image
        // still passes.
        Image image = buildValidImage();
        image.data[256] ^= 0xFF;
        Options options;
        options.verifyCrc = false;
        Report report = scanImage(image.data.data(), image.data.size(),
                                  options);
        CHECK(!report.hasCode(IssueCode::SbCrcMismatch));
        CHECK(report.clean);
    }
}

// ---------------------------------------------------------------------------
// 5. di_forkoff data/attribute fork overlap and out-of-bounds.
// ---------------------------------------------------------------------------
void test_forkoff_overlap() {
    Image bad = buildForkOverlapImage(false, false);
    Report report = scanImage(bad.data.data(), bad.data.size());
    if (!report.hasCode(IssueCode::InodeForkOverlap)) printIssues(report);
    CHECK(report.hasCode(IssueCode::InodeForkOverlap));
    CHECK(!report.clean);

    Image control = buildForkOverlapImage(true, false);
    Report controlReport =
        scanImage(control.data.data(), control.data.size());
    if (!controlReport.clean) printIssues(controlReport);
    CHECK(!controlReport.hasCode(IssueCode::InodeForkOverlap));
    CHECK(controlReport.clean);

    Image oob = buildForkOverlapImage(false, true);
    Report oobReport = scanImage(oob.data.data(), oob.data.size());
    CHECK(oobReport.hasCode(IssueCode::InodeForkOutOfBounds));
}

// ---------------------------------------------------------------------------
// 6. 128-bit bitfield boundary values escaping AG geometry.
// ---------------------------------------------------------------------------
void test_bitfield_boundary_overflow() {
    Image image = buildBitBoundaryImage();
    Report report = scanImage(image.data.data(), image.data.size());
    if (!report.hasCode(IssueCode::ExtentPhysOutOfAg)) printIssues(report);
    CHECK(report.hasCode(IssueCode::ExtentPhysOutOfAg));
    CHECK(!report.clean);
}

// ---------------------------------------------------------------------------
// 7. Logical interval ordering / overlap validation.
// ---------------------------------------------------------------------------
void test_logical_intervals() {
    Image overlap = buildLogicalOverlapImage();
    Report overlapReport =
        scanImage(overlap.data.data(), overlap.data.size());
    CHECK(overlapReport.hasCode(IssueCode::ExtentLogicalOverlap));

    Image order = buildLogicalOrderImage();
    Report orderReport = scanImage(order.data.data(), order.data.size());
    CHECK(orderReport.hasCode(IssueCode::ExtentLogicalOrder));
}

// ---------------------------------------------------------------------------
// 8. B+Tree sibling cycle / mismatch / level descent (BMAP and INOBT).
// ---------------------------------------------------------------------------
void test_btree_sibling_cycles() {
    Image cycle = buildBmapSiblingCycleImage(false);
    Report cycleReport = scanImage(cycle.data.data(), cycle.data.size());
    if (!cycleReport.hasCode(IssueCode::BtreeSiblingCycle)) {
        printIssues(cycleReport);
    }
    CHECK(cycleReport.hasCode(IssueCode::BtreeSiblingCycle));

    Image mismatch = buildBmapSiblingCycleImage(true);
    Report mismatchReport =
        scanImage(mismatch.data.data(), mismatch.data.size());
    CHECK(mismatchReport.hasCode(IssueCode::BtreeSiblingMismatch));

    Image inobtCycle = buildInobtSiblingCycleImage();
    Report inobtReport =
        scanImage(inobtCycle.data.data(), inobtCycle.data.size());
    CHECK(inobtReport.hasCode(IssueCode::BtreeSiblingCycle));

    Image level = buildBmapLevelDescentImage();
    Report levelReport = scanImage(level.data.data(), level.data.size());
    CHECK(levelReport.hasCode(IssueCode::BtreeLevelBad));
}

// ---------------------------------------------------------------------------
// 9. Global physical block scan: cross-inode sharing and metadata overlap.
// ---------------------------------------------------------------------------
void test_deep_btree_levels() {
    // External BMAP node (level 1) -> two level-0 leaves with a consistent
    // sibling chain; the inline BMDr root is level 2.
    Image deepBmap = buildBmapDeepTreeImage();
    Report bmapReport = scanImage(deepBmap.data.data(), deepBmap.data.size());
    if (!bmapReport.clean) printIssues(bmapReport);
    CHECK(bmapReport.clean);
    CHECK(bmapReport.stats.btreeBlocksVisited >= 5u); // 2 INOBT + 3 BMAP
    CHECK(!bmapReport.hasCode(IssueCode::BtreeLevelBad));
    CHECK(!bmapReport.hasCode(IssueCode::BtreeSiblingMismatch));

    // INOBT node (level 1) -> two level-0 leaves via maxrecs pointer region.
    Image deepInobt = buildInobtDeepTreeImage();
    Report inobtReport =
        scanImage(deepInobt.data.data(), deepInobt.data.size());
    if (!inobtReport.clean) printIssues(inobtReport);
    CHECK(inobtReport.clean);
    CHECK(inobtReport.stats.btreeBlocksVisited >= 5u); // 3 AG0 INOBT + 1 AG1 + 1 BMAP
    CHECK_EQ(inobtReport.stats.inodesParsed, 4u);
}

// ---------------------------------------------------------------------------
// 10. Global physical block scan: cross-inode sharing and metadata overlap.
// ---------------------------------------------------------------------------
void test_physical_conflicts() {
    Image shared = buildCrossInodeOverlapImage();
    Report report = scanImage(shared.data.data(), shared.data.size());
    if (!report.hasCode(IssueCode::PhysBlockConflict)) printIssues(report);
    CHECK(report.hasCode(IssueCode::PhysBlockConflict));

    bool locatedPair = false;
    for (const Conflict& conflict : report.conflicts) {
        if (conflict.range.agno == 0 && conflict.range.agbno == 32 &&
            conflict.range.count == 2 && conflict.owners.size() == 2) {
            const std::string labels =
                conflict.owners[0].label + "|" + conflict.owners[1].label;
            if (labels.find("ino128") != std::string::npos &&
                labels.find("ino130") != std::string::npos) {
                locatedPair = true;
            }
        }
    }
    CHECK(locatedPair);

    Image meta = buildMetadataOverlapImage();
    Report metaReport = scanImage(meta.data.data(), meta.data.size());
    if (!metaReport.hasCode(IssueCode::MetadataRegionOverlap)) {
        printIssues(metaReport);
    }
    CHECK(metaReport.hasCode(IssueCode::MetadataRegionOverlap));
    bool metaLocated = false;
    for (const Conflict& conflict : metaReport.conflicts) {
        if (conflict.overlapsMetadata && conflict.range.agno == 0 &&
            conflict.range.agbno == AG_BLOCK_AGF) {
            metaLocated = true;
        }
    }
    CHECK(metaLocated);
}

// ---------------------------------------------------------------------------
// 10. File-based API and basic input guards.
// ---------------------------------------------------------------------------
void test_file_api_and_guards() {
    Report nullReport = scanImage(nullptr, 0);
    CHECK(nullReport.fatal);
    CHECK(nullReport.hasCode(IssueCode::ImageTooSmall));

    std::vector<uint8_t> tiny(16, 0);
    Report tinyReport = scanImage(tiny.data(), tiny.size());
    CHECK(tinyReport.fatal);

    const char* tmpDir = std::getenv("TMPDIR");
    std::string path;
    if (tmpDir != nullptr && *tmpDir != '\0') {
        path = std::string(tmpDir) + "/xfsguard_valid_sample.img";
    } else {
        path = "xfsguard_valid_sample.img";
    }
    Image image = buildValidImage();
    CHECK(writeImageFile(path, image));

    Report fileReport = scanFile(path);
    if (!fileReport.clean) printIssues(fileReport);
    CHECK(fileReport.clean);

    Report missing = scanFile(path + ".does-not-exist");
    CHECK(missing.fatal);

    std::remove(path.c_str());
}

using TestFn = void (*)();

struct TestCase {
    const char* name;
    TestFn fn;
};

} // namespace

int main() {
    const TestCase tests[] = {
        {"crc32c_vectors_and_zero_field", test_crc32c},
        {"extent_128bit_boundaries", test_extent_bitfields},
        {"valid_xfs_v5_image", test_valid_image},
        {"crc_tamper_all_levels", test_crc_tamper_detection},
        {"di_forkoff_overlap", test_forkoff_overlap},
        {"bitfield_boundary_overflow_scan", test_bitfield_boundary_overflow},
        {"logical_interval_order_overlap", test_logical_intervals},
        {"btree_sibling_cycles", test_btree_sibling_cycles},
        {"deep_btree_level_descents", test_deep_btree_levels},
        {"cross_inode_physical_overlap", test_physical_conflicts},
        {"file_api_and_input_guards", test_file_api_and_guards},
    };

    int failedCases = 0;
    for (const TestCase& test : tests) {
        const int before = g_failures;
        std::cout << "[RUN]  " << test.name << "\n";
        try {
            test.fn();
        } catch (const std::exception& ex) {
            ++g_failures;
            std::cerr << "  test threw exception: " << ex.what() << "\n";
        } catch (...) {
            ++g_failures;
            std::cerr << "  test threw unknown exception\n";
        }
        if (g_failures == before) {
            std::cout << "[PASS] " << test.name << "\n";
        } else {
            ++failedCases;
            std::cout << "[FAIL] " << test.name << "\n";
        }
    }

    std::cout << "\n" << g_checks << " assertions, " << g_failures
              << " failed checks across " << sizeof(tests) / sizeof(tests[0])
              << " test cases (" << failedCases << " cases failed)\n";
    return g_failures == 0 ? 0 : 1;
}
