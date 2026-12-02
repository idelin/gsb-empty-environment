// Self-contained unit tests for ufs2_audit. No third-party test framework:
// a tiny CHECK runner plus a --gen-fixtures mode that emits the five required
// scenario images for the CLI/ctest end-to-end checks.

#include "ufs2_audit/ufs2_audit.hpp"
#include "ufs2_image_builder.hpp"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace ufs2audit;
using namespace ufs2audit_tests;

namespace {

int g_checks = 0;
int g_failures = 0;

void checkTrue(bool condition, const char* expression, const char* file,
               int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "  CHECK FAILED: " << expression << " at " << file << ":"
                  << line << "\n";
    }
}

#define CHECK(cond) \
    checkTrue(static_cast<bool>(cond), #cond, __FILE__, __LINE__)

#define CHECK_EQ(actual, expected)                                              \
    do {                                                                        \
        const auto& actualValue = (actual);                                    \
        const auto& expectedValue = (expected);                                 \
        ++g_checks;                                                             \
        if (!(actualValue == expectedValue)) {                                  \
            ++g_failures;                                                       \
            std::cerr << "  CHECK_EQ FAILED: " #actual " == " #expected        \
                      << " (actual=" << actualValue                                            \
                      << ", expected=" << expectedValue << ") at " << __FILE__  \
                      << ":" << __LINE__ << "\n";                               \
        }                                                                       \
    } while (false)

AuditReport auditImage(const std::vector<std::uint8_t>& image) {
    return auditBytes(image);
}

void writeFixture(const std::string& dir, const std::string& name,
                  const std::vector<std::uint8_t>& image) {
    const std::string path = dir + "/" + name;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        std::cerr << "cannot write fixture " << path << "\n";
        std::exit(2);
    }
    out.write(reinterpret_cast<const char*>(image.data()),
              static_cast<std::streamsize>(image.size()));
}

int generateFixtures(const std::string& dir) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    writeFixture(dir, "legal_triple_indirect.img", makeLegalTripleImage());
    writeFixture(dir, "crc_mismatch.img", makeCrcMismatchImage());
    writeFixture(dir, "indirect_cycle.img", makeCycleImage());
    writeFixture(dir, "cross_inode_conflict.img",
                 makeCrossInodeConflictImage());
    writeFixture(dir, "bitmap_ghost.img", makeGhostBitmapImage());
    writeFixture(dir, "parent_child_cycle.img", makeParentChildCycleImage());
    writeFixture(dir, "big_endian_legal.img", makeBigEndianLegalImage());
    writeFixture(dir, "sb_at_256k.img", make256kSuperblockImage());
    std::cout << "fixtures written to " << dir << "\n";
    return 0;
}

// ----------------------------------------------------------------------
// Required scenario 1: legal file with a full 12-direct + three-level
// indirect block map.
// ----------------------------------------------------------------------
void testLegalTripleIndirect() {
    std::cout << "[test] legal three-level indirect file\n";
    const auto image = makeLegalTripleImage();
    const AuditReport report = auditImage(image);

    CHECK(report.sb.found);
    CHECK_EQ(report.sb.sb_byte_offset, 65536ULL);
    CHECK_EQ(report.sb.byte_order, 1);
    CHECK_EQ(report.sb.fs_fsize, 4096u);
    CHECK_EQ(report.sb.fs_bsize, 32768u);
    CHECK_EQ(report.sb.frags_per_block, 8u);
    CHECK_EQ(report.sb.fs_ncg, 4u);
    CHECK_EQ(report.sb.fs_ipg, 128u);
    CHECK_EQ(report.sb.fs_fpg, 256u);
    CHECK(report.sb.crc_checked);
    CHECK(report.sb.crc_ok);
    CHECK(report.structurally_valid);
    CHECK_EQ(report.active_inodes_scanned, 1ULL);
    // 2 direct + single root+3 data + double root+single+2 data +
    // triple root+double+single+2 data = 15 distinct referenced blocks.
    CHECK_EQ(report.referenced_blocks, 15ULL);
    // Six indirect blocks are expanded across the single/double/triple
    // chains, each holding bsize/8 = 4096 u64 slots: 6 * 4096 = 24576.
    CHECK_EQ(report.pointer_slots_walked, 24576ULL);
    CHECK(report.findings.empty());
    CHECK(report.admitted);
    CHECK(isAdmitted(report));
}

// ----------------------------------------------------------------------
// Required scenario 2: superblock CRC-32C mismatch.
// ----------------------------------------------------------------------
void testSuperblockCrcMismatch() {
    std::cout << "[test] superblock CRC-32C mismatch\n";
    const auto image = makeCrcMismatchImage();
    const AuditReport report = auditImage(image);

    CHECK(report.sb.found);
    CHECK(report.sb.crc_checked);
    CHECK(!report.sb.crc_ok);
    CHECK(report.hasCode(FindingCode::SuperblockCrcMismatch));
    CHECK(!report.admitted);
    // Geometry and structure remain otherwise valid.
    CHECK(report.structurally_valid);
    CHECK(!report.hasCode(FindingCode::GeometryInvalid));
    CHECK(!report.hasCode(FindingCode::IndirectCycle));
}

// ----------------------------------------------------------------------
// Required scenario 3: indirect block self-loop / parent-child cycle.
// ----------------------------------------------------------------------
void testIndirectCycle() {
    std::cout << "[test] indirect block cycle (self loop)\n";
    const AuditReport selfLoop = auditImage(makeCycleImage());
    CHECK(selfLoop.hasCode(FindingCode::IndirectCycle));
    CHECK(!selfLoop.admitted);
    CHECK(selfLoop.sb.crc_ok);

    std::cout << "[test] indirect block parent-child cycle\n";
    const AuditReport parentChild = auditImage(makeParentChildCycleImage());
    CHECK(parentChild.hasCode(FindingCode::IndirectCycle));
    CHECK(!parentChild.admitted);
}

// ----------------------------------------------------------------------
// Required scenario 4: two active inodes sharing one physical block.
// ----------------------------------------------------------------------
void testCrossInodeConflict() {
    std::cout << "[test] cross-inode block conflict\n";
    const AuditReport report = auditImage(makeCrossInodeConflictImage());

    CHECK(report.hasCode(FindingCode::CrossInodeBlockConflict));
    CHECK(!report.hasCode(FindingCode::GhostBlockFreeBitmap));
    CHECK(!report.admitted);
    bool mentionsBothInodes = false;
    for (const Finding& finding : report.findings) {
        if (finding.code == FindingCode::CrossInodeBlockConflict &&
            finding.message.find("2") != std::string::npos &&
            finding.message.find("3") != std::string::npos) {
            mentionsBothInodes = true;
        }
    }
    CHECK(mentionsBothInodes);
}

// ----------------------------------------------------------------------
// Required scenario 5: referenced block marked free in the CG bitmap.
// ----------------------------------------------------------------------
void testBitmapGhost() {
    std::cout << "[test] bitmap state contradiction (ghost block)\n";
    const AuditReport report = auditImage(makeGhostBitmapImage());

    CHECK(report.hasCode(FindingCode::GhostBlockFreeBitmap));
    CHECK(!report.hasCode(FindingCode::CrossInodeBlockConflict));
    CHECK(!report.admitted);
}

// ----------------------------------------------------------------------
// Algorithm and additional boundary/structure coverage.
// ----------------------------------------------------------------------
void testCrc32cVectors() {
    std::cout << "[test] CRC-32C known vectors\n";
    const std::string input = "123456789";
    CHECK_EQ(crc32cCastagnoli(
                 reinterpret_cast<const std::uint8_t*>(input.data()),
                 input.size()),
             0xE3069283u);
    const std::vector<std::uint8_t> empty;
    CHECK_EQ(crc32cCastagnoli(empty), 0x00000000u);
    const std::vector<std::uint8_t> zeroOne(1, 0);
    // CRC-32C (Castagnoli) of a single zero byte, standard init/xorout.
    CHECK_EQ(crc32cCastagnoli(zeroOne), 0x527D5351u);
}

void testGeometryRejection() {
    std::cout << "[test] invalid geometry rejected\n";
    const AuditReport report = auditImage(makeBadGeometryImage());
    CHECK(report.hasCode(FindingCode::GeometryInvalid));
    CHECK(!report.structurally_valid);
    CHECK(!report.admitted);
}

void testCgIndexAndMagic() {
    std::cout << "[test] cylinder group index gap and bad magic\n";
    const AuditReport gap = auditImage(makeCgIndexGapImage());
    CHECK(gap.hasCode(FindingCode::CylinderGroupIndexGap));
    CHECK(gap.admitted == false);

    const AuditReport magic = auditImage(makeCgMagicBadImage());
    CHECK(magic.hasCode(FindingCode::CylinderGroupMagicInvalid));
}

void testPointerBoundaries() {
    std::cout << "[test] pointer range/alignment/reserved checks\n";

    const AuditReport reserved = auditImage(makeReservedPointerImage());
    CHECK(reserved.hasCode(FindingCode::BlockInReservedArea));
    CHECK(!reserved.hasCode(FindingCode::BlockNotAligned));

    const AuditReport misaligned = auditImage(makeMisalignedPointerImage());
    CHECK(misaligned.hasCode(FindingCode::BlockNotAligned));

    const AuditReport outOfRange = auditImage(makeOutOfRangePointerImage());
    CHECK(outOfRange.hasCode(FindingCode::PointerOutOfRange));
    CHECK(outOfRange.hasCode(FindingCode::PointerNegative));
}

void testBigEndianAnd256k() {
    std::cout << "[test] big-endian image and 256 KiB superblock location\n";
    const AuditReport be = auditImage(makeBigEndianLegalImage());
    CHECK(be.sb.found);
    CHECK_EQ(be.sb.byte_order, -1);
    CHECK(be.sb.crc_ok);
    CHECK(be.findings.empty());
    CHECK(be.admitted);

    const AuditReport at256 = auditImage(make256kSuperblockImage());
    CHECK(at256.sb.found);
    CHECK_EQ(at256.sb.sb_byte_offset, 262144ULL);
    CHECK(at256.sb.crc_ok);
    CHECK(at256.admitted);
}

void testMissingAndTruncatedImage() {
    std::cout << "[test] missing file and truncated image\n";
    const AuditReport missing = auditFile("/nonexistent/ufs2-image.img");
    CHECK(missing.hasCode(FindingCode::ImageReadFailed));
    CHECK(!missing.admitted);

    const auto legal = makeLegalTripleImage();
    std::vector<std::uint8_t> truncated(legal.begin(), legal.begin() + 1024);
    const AuditReport shortReport = auditImage(truncated);
    CHECK(shortReport.hasCode(FindingCode::SuperblockNotFound) ||
          shortReport.hasCode(FindingCode::ImageTooShort));
    CHECK(!shortReport.admitted);
}

void testFindingNamesAndText() {
    std::cout << "[test] report text and code names\n";
    const AuditReport report = auditImage(makeGhostBitmapImage());
    const std::string text = report.text();
    CHECK(text.find("UFS_GHOST_BLOCK_FREE_BITMAP") != std::string::npos);
    CHECK(text.find("REJECT") != std::string::npos);
    CHECK(std::string(findingCodeName(FindingCode::IndirectCycle)) ==
          "UFS_INDIRECT_CYCLE");
    CHECK(std::string(severityName(Severity::Critical)) == "CRITICAL");
}

using TestFn = void (*)();

struct TestEntry {
    const char* name;
    TestFn fn;
};

const std::vector<TestEntry> kTests = {
    {"crc32c_vectors", testCrc32cVectors},
    {"legal_triple_indirect", testLegalTripleIndirect},
    {"superblock_crc_mismatch", testSuperblockCrcMismatch},
    {"indirect_cycle", testIndirectCycle},
    {"cross_inode_conflict", testCrossInodeConflict},
    {"bitmap_ghost", testBitmapGhost},
    {"geometry_rejection", testGeometryRejection},
    {"cg_index_and_magic", testCgIndexAndMagic},
    {"pointer_boundaries", testPointerBoundaries},
    {"big_endian_and_256k", testBigEndianAnd256k},
    {"missing_and_truncated", testMissingAndTruncatedImage},
    {"finding_names_and_text", testFindingNamesAndText},
};

} // namespace

int main(int argc, char** argv) {
    if (argc >= 3 && std::string(argv[1]) == "--gen-fixtures") {
        return generateFixtures(argv[2]);
    }

    std::cout << "ufs2_audit unit tests: " << kTests.size() << " suites\n";
    for (const TestEntry& test : kTests) {
        test.fn();
    }

    std::cout << "\n" << g_checks << " checks, " << g_failures
              << " failures\n";
    if (g_failures == 0) {
        std::cout << "ALL TESTS PASSED\n";
        return 0;
    }
    std::cerr << "TESTS FAILED\n";
    return 1;
}
