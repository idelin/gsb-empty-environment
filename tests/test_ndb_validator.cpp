// Unit tests for the PST NDB static validator.  The fixtures are built by
// tests/pst_builder.hpp using the same on-disk contract as the engine, so
// each malformed case targets a concrete attack class from the task spec.

#include "pst/ndb_validator.h"
#include "pst_builder.hpp"
#include "test_framework.hpp"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#ifndef PST_TEST_BINARY_DIR
#define PST_TEST_BINARY_DIR "."
#endif

using namespace pst;
using namespace pst::ndb;
using namespace psttest;
using namespace pst::ndb::detail;

// Let the CHECK_EQ failure formatter render enum-class values.
namespace pst::ndb {
inline std::ostream& operator<<(std::ostream& out, IssueCode code) {
    return out << issueCodeName(code);
}
inline std::ostream& operator<<(std::ostream& out, PstVersion version) {
    return out << static_cast<unsigned>(version);
}
}  // namespace pst::ndb

namespace {

Report validateImage(const BuiltImage& image, const Options& options = Options{}) {
    return validate(image.bytes, options);
}

void expectClean(const Report& report) {
    if (!report.clean()) {
        std::cerr << formatReport(report) << '\n';
        throw AssertionFailure("expected a clean NDB image", __FILE__, __LINE__);
    }
}

BuiltImage makeValidUnicode() {
    PstBuilder builder = PstBuilder::unicode();
    BlockHandle d1 = builder.writeDataBlock(1001, "PSTDAT-block-one");
    BlockHandle d2 = builder.writeDataBlock(1002, "PSTDAT-block-two");
    BlockHandle d3 = builder.writeDataBlock(1003, "PSTDAT-block-three");
    builder.buildNbt({{0x00000021u, d1},
                      {0x00000022u, d2},
                      {0x00000023u, d3}});
    builder.buildBbt({d1, d2, d3});
    return builder.finish();
}

BuiltImage makeValidAnsi() {
    PstBuilder builder = PstBuilder::ansi();
    BlockHandle d1 = builder.writeDataBlock(1001, "PSTDAT-ansi-one");
    BlockHandle d2 = builder.writeDataBlock(1002, "PSTDAT-ansi-two");
    BlockHandle d3 = builder.writeDataBlock(1003, "PSTDAT-ansi-three");
    builder.buildNbt({{0x00000021u, d1},
                      {0x00000022u, d2},
                      {0x00000023u, d3}});
    builder.buildBbt({d1, d2, d3});
    return builder.finish();
}

BuiltImage makeValidXChain(bool unicode) {
    PstBuilder builder(unicode ? kVersionUnicode : kVersionAnsi);
    BlockHandle c1 = builder.writeDataBlock(2001, std::string(10, 'A'));
    BlockHandle c2 = builder.writeDataBlock(2002, std::string(20, 'B'));
    BlockHandle c3 = builder.writeDataBlock(2003, std::string(30, 'C'));
    BlockHandle xblock = builder.writeXBlock(3001, {c1, c2, c3});
    builder.buildNbt({{0x00000101u, c1}, {0x00000102u, c3}});
    builder.buildBbt({c1, c2, c3, xblock});
    return builder.finish();
}

BuiltImage makeValidXxTree(bool unicode) {
    PstBuilder builder(unicode ? kVersionUnicode : kVersionAnsi);
    BlockHandle c1 = builder.writeDataBlock(2001, "XX-child-A1");
    BlockHandle c2 = builder.writeDataBlock(2002, "XX-child-A2");
    BlockHandle x1 = builder.writeXBlock(3001, {c1, c2});
    BlockHandle c3 = builder.writeDataBlock(2003, "XX-child-B1");
    BlockHandle c4 = builder.writeDataBlock(2004, "XX-child-B2");
    BlockHandle x2 = builder.writeXBlock(3002, {c3, c4});
    BlockHandle xx = builder.writeXXBlock(4001, {x1, x2});
    builder.buildNbt({{0x00000201u, c1}, {0x00000202u, c3}});
    builder.buildBbt({c1, c2, c3, c4, x1, x2, xx});
    return builder.finish();
}

BuiltImage makeManyBlocks(unsigned count, bool unicode) {
    PstBuilder builder(unicode ? kVersionUnicode : kVersionAnsi);
    std::vector<BlockHandle> blocks;
    blocks.reserve(count);
    for (unsigned i = 0; i < count; ++i) {
        std::string tag = "PST-DATA-BLOCK-";
        tag += std::to_string(10000u + i);
        blocks.push_back(builder.writeDataBlock(5000u + i, tag));
    }
    builder.buildBbt(blocks);
    builder.buildNbt({{0x00000300u, blocks[0]},
                     {0x00000301u, blocks[1 % blocks.size()]}});
    return builder.finish();
}

void writeFile(const std::string& path, const std::vector<std::uint8_t>& data) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    CHECK(out.is_open());
    out.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(data.size()));
    CHECK(out.good());
}

}  // namespace

// ---------------------------------------------------------------------------
// Valid storage structures
// ---------------------------------------------------------------------------

TEST_CASE(valid_unicode_standard_image) {
    BuiltImage image = makeValidUnicode();
    Report report = validateImage(image);
    expectClean(report);
    CHECK_EQ(report.version, PstVersion::Unicode);
    CHECK_TRUE(report.unicode);
    CHECK_EQ(report.bbtLeafEntries, 3u);
    CHECK_EQ(report.nbtLeafEntries, 3u);
    CHECK_EQ(report.bbtPagesVisited, 1u);
    CHECK_EQ(report.nbtPagesVisited, 1u);
    CHECK_EQ(report.blocksResolved, 3u);
    CHECK_EQ(report.indirectNodesVisited, 0u);
}

TEST_CASE(valid_ansi_standard_image) {
    BuiltImage image = makeValidAnsi();
    Report report = validateImage(image);
    expectClean(report);
    CHECK_EQ(report.version, PstVersion::Ansi);
    CHECK_FALSE(report.unicode);
    CHECK_EQ(image.profile.idBytes, 4u);
    CHECK_EQ(image.profile.brefBytes, 8u);
    CHECK_EQ(report.bbtLeafEntries, 3u);
    CHECK_EQ(report.blocksResolved, 3u);
}

TEST_CASE(valid_bbt_multilevel_unicode_tree) {
    BuiltImage image = makeManyBlocks(45, true);  // 20 entries/page -> 4 pages
    Report report = validateImage(image);
    expectClean(report);
    CHECK_EQ(report.bbtPagesVisited, 4u);
    CHECK_TRUE(image.findPage(0, 1) != nullptr);  // root cLevel == 1
    CHECK_EQ(report.bbtLeafEntries, 45u);
}

TEST_CASE(valid_bbt_multilevel_ansi_tree) {
    BuiltImage image = makeManyBlocks(100, false);  // 41 entries/page
    Report report = validateImage(image);
    expectClean(report);
    CHECK_EQ(report.bbtPagesVisited, 4u);
    CHECK_TRUE(image.findPage(0, 1) != nullptr);
}

TEST_CASE(valid_xblock_chain) {
    BuiltImage image = makeValidXChain(true);
    Report report = validateImage(image);
    expectClean(report);
    CHECK_EQ(report.indirectNodesVisited, 1u);
    CHECK_EQ(report.blocksResolved, 4u);  // 3 data blocks + XBLOCK itself
}

TEST_CASE(valid_xxblock_tree_unicode) {
    BuiltImage image = makeValidXxTree(true);
    Report report = validateImage(image);
    expectClean(report);
    CHECK_EQ(report.indirectNodesVisited, 3u);  // XXBLOCK + 2 XBLOCKs
    CHECK_EQ(report.cycleFindings, 0u);
}

TEST_CASE(valid_xxblock_tree_ansi) {
    BuiltImage image = makeValidXxTree(false);
    Report report = validateImage(image);
    expectClean(report);
    CHECK_EQ(report.indirectNodesVisited, 3u);
    CHECK_EQ(image.profile.idBytes, 4u);
}

TEST_CASE(valid_single_entry_leaf_roots) {
    PstBuilder builder = PstBuilder::unicode();
    BlockHandle block = builder.writeDataBlock(777, "only-block");
    builder.buildNbt({{0x01, block}});
    builder.buildBbt({block});
    BuiltImage image = builder.finish();
    Report report = validateImage(image);
    expectClean(report);
    CHECK_EQ(report.bbtPagesVisited, 1u);
    CHECK_EQ(report.nbtPagesVisited, 1u);
    CHECK_EQ(image.findPage(0, 0)->cent, 1u);
    CHECK_EQ(image.findPage(1, 0)->cent, 1u);
}

// ---------------------------------------------------------------------------
// Header magic / version / root BREF attacks
// ---------------------------------------------------------------------------

TEST_CASE(bad_magic_bdn_is_rejected) {
    BuiltImage image = makeValidUnicode();
    image.bytes[0] = 'X';
    Report report = validateImage(image);
    CHECK_FALSE(report.clean());
    CHECK_TRUE(report.has(IssueCode::BadMagicBdn));
}

TEST_CASE(bad_client_magic_sm_is_rejected) {
    BuiltImage image = makeValidUnicode();
    image.setU16(kClientMagicOffset, 0x1234);
    Report report = validateImage(image);
    CHECK_EQ(report.count(IssueCode::BadClientMagicSm), 1u);
    CHECK_FALSE(report.clean());
}

TEST_CASE(unsupported_version_is_rejected) {
    BuiltImage image = makeValidUnicode();
    image.setU16(kVersionOffset, 0x9999);
    Report report = validateImage(image);
    CHECK_TRUE(report.has(IssueCode::UnsupportedVersion));
    CHECK_EQ(report.bbtPagesVisited, 0u);
    CHECK_FALSE(report.recognized);
}

TEST_CASE(truncated_header_and_root_area_are_rejected) {
    BuiltImage image = makeValidUnicode();

    std::vector<std::uint8_t> tiny(image.bytes.begin(), image.bytes.begin() + 3);
    Report tinyReport = validate(tiny);
    CHECK_TRUE(tinyReport.has(IssueCode::InputTooSmall));

    std::vector<std::uint8_t> headerOnly(image.bytes.begin(),
                                        image.bytes.begin() + 100);
    Report headerReport = validate(headerOnly);
    CHECK_TRUE(headerReport.has(IssueCode::RootBrefTruncated));

    std::vector<std::uint8_t> rootsButNoPages(image.bytes.begin(),
                                               image.bytes.begin() + 200);
    Report rootReport = validate(rootsButNoPages);
    CHECK_TRUE(rootReport.has(IssueCode::RootBrefOffsetOutOfBounds));
}

TEST_CASE(root_bref_offset_out_of_bounds_is_rejected) {
    BuiltImage image = makeValidUnicode();
    image.setId(kRootBbtBrefOffset + image.profile.idBytes, 0x00100000ull);
    Report report = validateImage(image);
    CHECK_TRUE(report.has(IssueCode::RootBrefOffsetOutOfBounds));
    CHECK_EQ(report.bbtPagesVisited, 0u);  // BBT root refused
    CHECK_EQ(report.nbtPagesVisited, 1u);  // NBT still inspected
}

TEST_CASE(root_bref_misaligned_is_rejected) {
    BuiltImage image = makeValidUnicode();
    image.setId(kRootBbtBrefOffset + image.profile.idBytes, 0x201ull);
    Report report = validateImage(image);
    CHECK_TRUE(report.has(IssueCode::RootBrefAlignment));
    CHECK_FALSE(report.has(IssueCode::RootBrefOffsetOutOfBounds));
}

TEST_CASE(root_bref_zero_bid_is_rejected) {
    BuiltImage image = makeValidUnicode();
    image.setId(kRootBbtBrefOffset, 0);
    Report report = validateImage(image);
    CHECK_TRUE(report.has(IssueCode::RootBrefBadBid));
}

// ---------------------------------------------------------------------------
// BBT / NBT B-Tree ordering, level and pointer attacks
// ---------------------------------------------------------------------------

TEST_CASE(bbt_key_inversion_and_duplicate_are_detected) {
    BuiltImage inverted = makeValidUnicode();
    const PageInfo* bbtLeaf = inverted.findPage(0, 0);
    CHECK_TRUE(bbtLeaf != nullptr);
    // Entry 2 key lives at pageOff + 2*cbEnt (stride 24, key is first field).
    inverted.setId(bbtLeaf->off + 2ull * bbtLeaf->cbEnt, 0x01ull);
    Report invertedReport = validateImage(inverted);
    CHECK_TRUE(invertedReport.has(IssueCode::KeyNotStrictlyIncreasing));

    BuiltImage duplicate = makeValidUnicode();
    const PageInfo* leaf = duplicate.findPage(0, 0);
    duplicate.setId(leaf->off + 1ull * leaf->cbEnt, 1001ull);  // == entry 0
    Report duplicateReport = validateImage(duplicate);
    CHECK_TRUE(duplicateReport.has(IssueCode::KeyNotStrictlyIncreasing));
}

TEST_CASE(nbt_key_inversion_is_detected) {
    BuiltImage image = makeValidUnicode();
    const PageInfo* nbtLeaf = image.findPage(1, 0);
    CHECK_TRUE(nbtLeaf != nullptr);
    // NBT Unicode stride is 32; the NID is a u32 at the entry start.
    image.setU32(nbtLeaf->off + 2ull * nbtLeaf->cbEnt, 0x00000010u);
    Report report = validateImage(image);
    CHECK_TRUE(report.has(IssueCode::KeyNotStrictlyIncreasing));
}

TEST_CASE(cLevel_must_decrease_strictly_along_edges) {
    BuiltImage image = makeManyBlocks(45, true);
    const PageInfo* leaf = image.findPage(0, 0);
    CHECK_TRUE(leaf != nullptr);
    // Tail layout: cEnt, cEntMax, cbEnt, cLevel at metaOffset..metaOffset+3.
    const std::size_t cLevelOffset =
        leaf->off + image.profile.tailMetaOffset() + 3;
    image.setByte(cLevelOffset, 1);  // leaf claims same level as its root parent
    Report report = validateImage(image);
    CHECK_TRUE(report.has(IssueCode::LevelNotStrictlyDecreasing));
}

TEST_CASE(btree_self_cycle_is_detected) {
    BuiltImage image = makeManyBlocks(45, true);
    const PageInfo* root = image.findPage(0, 1);
    CHECK_TRUE(root != nullptr);
    // Internal BBT entry 0: key@0, BREF.bid@8, BREF.ib@16 (stride 24).
    image.setId(root->off + 16, root->off);  // child points back to root
    Report report = validateImage(image);
    CHECK_TRUE(report.has(IssueCode::TreeCycleDetected));
}

TEST_CASE(child_page_offset_out_of_bounds_is_detected) {
    BuiltImage image = makeManyBlocks(45, true);
    const PageInfo* root = image.findPage(0, 1);
    image.setId(root->off + 16, 0x00700000ull);
    Report report = validateImage(image);
    CHECK_TRUE(report.has(IssueCode::RefOffsetOutOfBounds));
}

TEST_CASE(page_tail_count_overflow_is_rejected_without_oob_read) {
    BuiltImage image = makeValidUnicode();
    const PageInfo* leaf = image.findPage(0, 0);
    image.setByte(leaf->off + image.profile.tailMetaOffset(), 255);  // cEnt
    Report report = validateImage(image);
    CHECK_TRUE(report.has(IssueCode::PageTailInconsistent));
}

TEST_CASE(illegal_physical_overlap_between_blocks_is_detected) {
    BuiltImage image = makeValidUnicode();
    const BlockHandle* first = image.block(1001);
    const BlockHandle* second = image.block(1002);
    CHECK_TRUE(first != nullptr && second != nullptr);
    const PageInfo* bbtLeaf = image.findPage(0, 0);
    // Redirect BBT entry 0's IB field to the second block's extent.
    image.setId(bbtLeaf->off + 16, second->off);
    Report report = validateImage(image);
    CHECK_TRUE(report.has(IssueCode::PhysicalOverlap));
    CHECK_TRUE(report.has(IssueCode::BlockBidMismatch));
}

TEST_CASE(misaligned_block_reference_is_detected) {
    BuiltImage image = makeValidUnicode();
    const BlockHandle* first = image.block(1001);
    const PageInfo* bbtLeaf = image.findPage(0, 0);
    image.setId(bbtLeaf->off + 16, first->off + 32);  // not 64-byte aligned
    Report report = validateImage(image);
    CHECK_TRUE(report.has(IssueCode::RefAlignment));
}

TEST_CASE(page_depth_budget_is_enforced) {
    BuiltImage image = makeManyBlocks(45, true);
    Options options;
    options.maxTreeDepth = 0;
    Report report = validateImage(image, options);
    CHECK_TRUE(report.has(IssueCode::TreeDepthLimit));
}

TEST_CASE(input_size_limit_is_enforced) {
    BuiltImage image = makeValidUnicode();
    Options options;
    options.maxInputBytes = 10;
    Report report = validateImage(image, options);
    CHECK_TRUE(report.has(IssueCode::InputExceedsLimit));
}

// ---------------------------------------------------------------------------
// XBLOCK / XXBLOCK indirect tree attacks
// ---------------------------------------------------------------------------

TEST_CASE(xblock_zero_bid_is_blocked) {
    BuiltImage image = makeValidXChain(true);
    const BlockHandle* xblock = image.block(3001);
    CHECK_TRUE(xblock != nullptr);
    image.setId(xblock->off + 8, 0);  // first XBLOCK BREF child BID
    Report report = validateImage(image);
    CHECK_TRUE(report.has(IssueCode::IndirectMissingBid));
}

TEST_CASE(xxblock_dangling_bid_is_blocked) {
    BuiltImage image = makeValidXxTree(true);
    const BlockHandle* xx = image.block(4001);
    CHECK_TRUE(xx != nullptr);
    image.setId(xx->off + 8, 0x7777777777777777ull);  // rgbid[0]
    Report report = validateImage(image);
    CHECK_TRUE(report.has(IssueCode::IndirectMissingBid));
}

TEST_CASE(xxblock_zero_bid_is_blocked) {
    BuiltImage image = makeValidXxTree(true);
    const BlockHandle* xx = image.block(4001);
    image.setId(xx->off + 8, 0);
    Report report = validateImage(image);
    CHECK_TRUE(report.has(IssueCode::IndirectMissingBid));
}

TEST_CASE(indirect_reference_cycle_is_blocked) {
    BuiltImage image = makeValidXxTree(true);
    const BlockHandle* xx = image.block(4001);
    const BlockHandle* x1 = image.block(3001);
    CHECK_TRUE(xx != nullptr && x1 != nullptr);
    // Rewrite XBLOCK #1's first child BREF to point at the XXBLOCK itself,
    // creating XX -> X1 -> XX loop.
    image.setId(x1->off + 8, xx->bid);       // child BID = XX BID
    image.setId(x1->off + 16, xx->off);      // child IB  = XX offset
    Report report = validateImage(image);
    CHECK_TRUE(report.has(IssueCode::IndirectCycleDetected));
    CHECK_GE(report.cycleFindings, 1u);
}

TEST_CASE(xblock_lcb_total_mismatch_is_detected) {
    BuiltImage image = makeValidXChain(true);
    const BlockHandle* xblock = image.block(3001);
    image.setU32(xblock->off + 4, 999);  // declared lcbTotal
    Report report = validateImage(image);
    CHECK_TRUE(report.has(IssueCode::LcbTotalMismatch));
}

TEST_CASE(xxblock_lcb_total_mismatch_is_detected) {
    BuiltImage image = makeValidXxTree(true);
    const BlockHandle* xx = image.block(4001);
    image.setU32(xx->off + 4, 12345);
    Report report = validateImage(image);
    CHECK_TRUE(report.has(IssueCode::LcbTotalMismatch));
}

TEST_CASE(indirect_bad_clevel_is_rejected) {
    BuiltImage image = makeValidXChain(true);
    const BlockHandle* xblock = image.block(3001);
    image.setByte(xblock->off + 1, 0x09);  // invalid XBLOCK/XXBLOCK level
    Report report = validateImage(image);
    CHECK_TRUE(report.has(IssueCode::IndirectHeaderInvalid));
}

TEST_CASE(xblock_entry_array_outside_image_is_rejected) {
    BuiltImage image = makeValidXChain(true);
    const BlockHandle* xblock = image.block(3001);
    image.setU16(xblock->off + 2, 255);  // cEnt=255, Unicode BREF stride 16
    Report report = validateImage(image);
    CHECK_TRUE(report.has(IssueCode::IndirectHeaderInvalid));
}

TEST_CASE(lcb_total_accumulation_wrap_primitive) {
    const std::uint64_t lengths[] = {0xFFFFFFFFull, 2ull};
    LengthSum sum = accumulateLengths(lengths, 2);
    CHECK_FALSE(sum.overflow);
    CHECK_EQ(sum.total, 0x100000001ull);

    IssueCode code = IssueCode::None;
    CHECK_FALSE(checkLcbTotal(sum.total, 0, &code));
    CHECK_EQ(code, IssueCode::LcbTotalOverflow);

    const std::uint64_t huge[] = {~std::uint64_t(0), 1ull};
    LengthSum wrapped = accumulateLengths(huge, 2);
    CHECK_TRUE(wrapped.overflow);

    IssueCode mismatchCode = IssueCode::None;
    CHECK_TRUE(checkLcbTotal(100, 100, &mismatchCode));
    CHECK_FALSE(checkLcbTotal(100, 99, &mismatchCode));
    CHECK_EQ(mismatchCode, IssueCode::LcbTotalMismatch);
}

// ---------------------------------------------------------------------------
// File-level API and reporting
// ---------------------------------------------------------------------------

TEST_CASE(validate_file_roundtrip_and_bad_file) {
    BuiltImage image = makeValidUnicode();
    const std::string validPath =
        std::string(PST_TEST_BINARY_DIR) + "/pst_ndb_valid_sample.pst";
    writeFile(validPath, image.bytes);

    Report validReport = validateFile(validPath);
    expectClean(validReport);

    image.bytes[0] = 'Z';
    const std::string badPath =
        std::string(PST_TEST_BINARY_DIR) + "/pst_ndb_bad_sample.pst";
    writeFile(badPath, image.bytes);
    Report badReport = validateFile(badPath);
    CHECK_TRUE(badReport.has(IssueCode::BadMagicBdn));

    Report missing = validateFile(
        std::string(PST_TEST_BINARY_DIR) + "/does_not_exist.pst");
    CHECK_TRUE(missing.has(IssueCode::FileOpenFailed));
}

TEST_CASE(report_names_and_text_are_stable) {
    CHECK_EQ(std::string(issueCodeName(IssueCode::KeyNotStrictlyIncreasing)),
             std::string("KeyNotStrictlyIncreasing"));
    CHECK_EQ(std::string(issueCodeName(IssueCode::IndirectCycleDetected)),
             std::string("IndirectCycleDetected"));

    BuiltImage image = makeValidXxTree(true);
    Report report = validateImage(image);
    expectClean(report);
    const std::string text = formatReport(report);
    CHECK_TRUE(text.find("PASS") != std::string::npos);
    CHECK_TRUE(text.find("Unicode") != std::string::npos);
    CHECK_TRUE(text.find("XXBLOCK") == std::string::npos ||
              text.find("Indirect nodes") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Robustness: mutated / random payloads must always be rejected or accepted
// cleanly, never crash or read out of bounds (run under ASan/UBSan in CI).
// ---------------------------------------------------------------------------

TEST_CASE(random_mutations_of_valid_images_never_crash) {
    std::mt19937_64 rng(0xC0FFEE20261205ULL);
    BuiltImage fixtures[] = {
        makeValidUnicode(), makeValidAnsi(), makeValidXChain(true),
        makeValidXxTree(true), makeValidXxTree(false),
        makeManyBlocks(45, true), makeManyBlocks(30, false)};

    for (BuiltImage& fixture : fixtures) {
        for (unsigned iteration = 0; iteration < 250; ++iteration) {
            BuiltImage mutated = fixture;  // copy the complete fixture
            const unsigned mutationCount = 1u + static_cast<unsigned>(rng() % 8);
            for (unsigned mutation = 0; mutation < mutationCount; ++mutation) {
                const std::size_t position =
                    static_cast<std::size_t>(rng() % mutated.bytes.size());
                mutated.bytes[position] =
                    static_cast<std::uint8_t>(rng() & 0xFFu);
            }
            if ((rng() & 7u) == 0u) {
                mutated.bytes.resize(
                    static_cast<std::size_t>(rng() % mutated.bytes.size() + 1));
            }
            Report report = validateImage(mutated);
            CHECK_LE(report.issues.size(), static_cast<std::size_t>(9000));
        }
    }
}

TEST_CASE(raw_random_and_null_inputs_never_crash) {
    std::mt19937 rng(0x5EED1234u);
    for (unsigned iteration = 0; iteration < 3000; ++iteration) {
        const std::size_t size = static_cast<std::size_t>(rng() % 4096);
        std::vector<std::uint8_t> buffer(size);
        for (std::uint8_t& byte : buffer) {
            byte = static_cast<std::uint8_t>(rng() & 0xFFu);
        }
        Report report = validate(buffer);
        CHECK_TRUE(report.issues.size() <= 9000);
    }

    Report empty = validate(nullptr, 0);
    CHECK_TRUE(empty.has(IssueCode::InputEmpty));
    Report nullData = validate(nullptr, 64);
    CHECK_TRUE(nullData.has(IssueCode::InputEmpty));
}

int main(int argc, char** argv) {
    return psttest::runAllTests(argc, argv);
}
