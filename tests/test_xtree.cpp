#include "jv_test.hpp"
#include "fixture_builder.hpp"

using namespace jfsverify;

namespace {

TreeLimits test_limits() {
    return TreeLimits{};
}

}  // namespace

JV_TEST(Xad_40BitLogicalAndPhysicalConcatenationRoundTrip) {
    Xad original;
    original.flag = 0x10;
    original.logical_offset = 0x123456789AULL;  // off1=0x12, off2=0x3456789A
    original.length = 0xABCDEFULL;               // 24 bits
    original.phys_addr = 0xFEDCBA9876ULL;        // addr1=0xFE, addr2=0xDCBA9876

    std::uint8_t bytes[kXadSize] = {0};
    encode_xad(bytes, original);

    // Explicit wire-order check for the len/addr1 split inside len_addr.
    JV_EXPECT_EQ(bytes[3], static_cast<std::uint8_t>(0x12));   // off1
    JV_EXPECT_EQ(bytes[4], static_cast<std::uint8_t>(0x9A));   // off2 LE low
    JV_EXPECT_EQ(bytes[7], static_cast<std::uint8_t>(0x34));   // off2 LE high
    JV_EXPECT_EQ(bytes[8], static_cast<std::uint8_t>(0xEF));   // len low
    JV_EXPECT_EQ(bytes[9], static_cast<std::uint8_t>(0xCD));
    JV_EXPECT_EQ(bytes[10], static_cast<std::uint8_t>(0xAB));  // len high
    JV_EXPECT_EQ(bytes[11], static_cast<std::uint8_t>(0xFE));  // addr1 (MSB)
    JV_EXPECT_EQ(bytes[12], static_cast<std::uint8_t>(0x76));  // addr2 LE low
    JV_EXPECT_EQ(bytes[15], static_cast<std::uint8_t>(0xDC));  // addr2 LE high

    const Xad decoded = decode_xad(bytes);
    JV_EXPECT_EQ(decoded.flag, static_cast<std::uint8_t>(0x10));
    JV_EXPECT_EQ(decoded.logical_offset, original.logical_offset);
    JV_EXPECT_EQ(decoded.length, original.length);
    JV_EXPECT_EQ(decoded.phys_addr, original.phys_addr);
}

JV_TEST(Xad_Max40BitAddressesAnd24BitLengthDecode) {
    std::uint8_t bytes[kXadSize];
    std::memset(bytes, 0, sizeof(bytes));
    bytes[0] = 0x00;
    bytes[3] = 0xFF;
    bytes[4] = 0xFF;
    bytes[5] = 0xFF;
    bytes[6] = 0xFF;
    bytes[7] = 0xFF;
    bytes[8] = 0xFF;  // len low byte
    bytes[9] = 0xFF;
    bytes[10] = 0xFF;  // len = 0xFFFFFF
    bytes[11] = 0xFF;  // addr1 = 0xFF
    bytes[12] = 0xFF;
    bytes[13] = 0xFF;
    bytes[14] = 0xFF;
    bytes[15] = 0xFF;  // addr2 = 0xFFFFFFFF
    const Xad decoded = decode_xad(bytes);
    JV_EXPECT_EQ(decoded.logical_offset, kXad40BitMask);
    JV_EXPECT_EQ(decoded.length, kXad24BitMask);
    JV_EXPECT_EQ(decoded.phys_addr, kXad40BitMask);
    std::uint64_t end = 0;
    JV_EXPECT(decoded.phys_end(end));
    JV_EXPECT_EQ(end, kXad40BitMask + kXad24BitMask);
}

JV_TEST(XtHeader_DecodesCanonicalInternalPage) {
    jvfixture::CanonicalFixture fixture = jvfixture::make_canonical_fixture();
    const ImageView image(fixture.writer.data);
    ImageView page;
    JV_REQUIRE(image.slice(jvfixture::kP1Block * jvfixture::kBlockSize,
                            kXtPageBytes, page));
    XtHeader header;
    JV_EXPECT(decode_xt_header(page, header));
    JV_EXPECT_EQ(header.flag, static_cast<std::uint8_t>(kBtInternal));
    JV_EXPECT_EQ(header.next_index, static_cast<std::uint16_t>(4));
    JV_EXPECT_EQ(header.max_entry, static_cast<std::uint16_t>(256));
    JV_EXPECT_EQ(header.self.address,
                 static_cast<std::uint64_t>(jvfixture::kP1Block));
    JV_EXPECT_EQ(header.self.length, static_cast<std::uint32_t>(1));
}

JV_TEST(XTree_CanonicalThreeLevelWalkCollectsSixExtents) {
    jvfixture::CanonicalFixture fixture = jvfixture::make_canonical_fixture();
    const ImageView image(fixture.writer.data);
    Report report;
    ExtentIndex extents;
    std::vector<ByteRange> visited;
    const bool ok = verify_xtree_root(
        image, jvfixture::kRootOff, jvfixture::kRootInode,
        jvfixture::kBlockSize, jvfixture::kImageBlocks, test_limits(),
        extents, report, &visited);
    JV_EXPECT(ok);
    JV_EXPECT(report.ok());
    JV_EXPECT_EQ(extents.records().size(), static_cast<std::size_t>(6));
    JV_EXPECT_EQ(visited.size(), static_cast<std::size_t>(7));  // root+2+4
    const std::uint64_t expected_phys[] = {260, 324, 380, 420, 444, 484};
    for (std::size_t i = 0; i < extents.records().size(); ++i) {
        JV_EXPECT_EQ(extents.records()[i].phys_start, expected_phys[i]);
        JV_EXPECT_EQ(extents.records()[i].inode,
                     static_cast<std::uint64_t>(jvfixture::kRootInode));
    }
}

JV_TEST(XTree_OverlappingLeafIntervalsDetected) {
    jvfixture::ImageWriter writer;
    writer.write_header(jvfixture::kRootOff,
                        kBtRoot | kBtLeaf | kDxdIndex, 4,
                        kXtRootMaxSlot, 0, 0);
    writer.write_xad(jvfixture::kRootOff + 2 * kXadSize,
                     jvfixture::make_xad(0, 10, 300));
    writer.write_xad(jvfixture::kRootOff + 3 * kXadSize,
                     jvfixture::make_xad(5, 10, 400));  // [5,15) overlaps [0,10)
    const ImageView image(writer.data);
    Report report;
    ExtentIndex extents;
    verify_xtree_root(image, jvfixture::kRootOff, 2, jvfixture::kBlockSize,
                      jvfixture::kImageBlocks, test_limits(), extents,
                      report);
    JV_EXPECT(report.has_code(IssueCode::ExtentOverlapInNode));
    JV_EXPECT(!report.ok());
}

JV_TEST(XTree_DecreasingKeysDetected) {
    jvfixture::ImageWriter writer;
    writer.write_header(jvfixture::kRootOff,
                        kBtRoot | kBtLeaf | kDxdIndex, 4,
                        kXtRootMaxSlot, 0, 0);
    writer.write_xad(jvfixture::kRootOff + 2 * kXadSize,
                     jvfixture::make_xad(100, 10, 300));
    writer.write_xad(jvfixture::kRootOff + 3 * kXadSize,
                     jvfixture::make_xad(50, 10, 400));
    const ImageView image(writer.data);
    Report report;
    ExtentIndex extents;
    verify_xtree_root(image, jvfixture::kRootOff, 2, jvfixture::kBlockSize,
                      jvfixture::kImageBlocks, test_limits(), extents,
                      report);
    JV_EXPECT(report.has_code(IssueCode::KeyOrderViolation));
}

JV_TEST(XTree_ChildRangeOutsideParentSeparatorDetected) {
    jvfixture::ImageWriter writer;
    // Root internal with separators 0 and 100; first child bounded by [0,100).
    writer.write_header(jvfixture::kRootOff,
                        kBtRoot | kBtInternal | kDxdIndex, 4,
                        kXtRootMaxSlot, 0, 0);
    writer.write_xad(jvfixture::kRootOff + 2 * kXadSize,
                     jvfixture::make_xad(0, 1, 300));
    writer.write_xad(jvfixture::kRootOff + 3 * kXadSize,
                     jvfixture::make_xad(100, 1, 301));

    // Child leaf A at block 300: extent [0,150) escapes the [0,100) bound.
    writer.write_header(writer.block_offset(300), kBtLeaf, 3,
                        kXtPageMaxSlot, 301, 0, 300, 1);
    writer.write_xad(writer.xad_slot_offset(300, 2),
                     jvfixture::make_xad(0, 150, 400));
    // Child leaf B at block 301: well formed within [100, ...).
    writer.write_header(writer.block_offset(301), kBtLeaf, 3,
                        kXtPageMaxSlot, 0, 300, 301, 1);
    writer.write_xad(writer.xad_slot_offset(301, 2),
                     jvfixture::make_xad(100, 10, 600));

    const ImageView image(writer.data);
    Report report;
    ExtentIndex extents;
    verify_xtree_root(image, jvfixture::kRootOff, 2, jvfixture::kBlockSize,
                      jvfixture::kImageBlocks, test_limits(), extents,
                      report);
    JV_EXPECT(report.has_code(IssueCode::ChildKeyOutOfBounds));
}

JV_TEST(XTree_NextIndexBelowEntryStartDetected) {
    jvfixture::ImageWriter writer;
    writer.write_header(jvfixture::kRootOff,
                        kBtRoot | kBtLeaf | kDxdIndex, 1,
                        kXtRootMaxSlot, 0, 0);
    const ImageView image(writer.data);
    Report report;
    ExtentIndex extents;
    verify_xtree_root(image, jvfixture::kRootOff, 2, jvfixture::kBlockSize,
                      jvfixture::kImageBlocks, test_limits(), extents,
                      report);
    JV_EXPECT(report.has_code(IssueCode::BadNextIndex));
}

JV_TEST(XTree_NextIndexExceedsMaxEntryDetected) {
    jvfixture::ImageWriter writer;
    writer.write_header(jvfixture::kRootOff,
                        kBtRoot | kBtLeaf | kDxdIndex, 200,
                        kXtRootMaxSlot, 0, 0);
    const ImageView image(writer.data);
    Report report;
    ExtentIndex extents;
    verify_xtree_root(image, jvfixture::kRootOff, 2, jvfixture::kBlockSize,
                      jvfixture::kImageBlocks, test_limits(), extents,
                      report);
    JV_EXPECT(report.has_code(IssueCode::SlotCountExceeded));
}

JV_TEST(XTree_StructuralPointerCycleIsGuarded) {
    jvfixture::ImageWriter writer;
    // Root -> P(100, internal) -> Q(101, internal) -> P(100) forms a cycle.
    writer.write_header(jvfixture::kRootOff,
                        kBtRoot | kBtInternal | kDxdIndex, 3,
                        kXtRootMaxSlot, 0, 0);
    writer.write_xad(jvfixture::kRootOff + 2 * kXadSize,
                     jvfixture::make_xad(0, 1, 100));

    writer.write_header(writer.block_offset(100), kBtInternal, 3,
                        kXtPageMaxSlot, 0, 0, 100, 1);
    writer.write_xad(writer.xad_slot_offset(100, 2),
                     jvfixture::make_xad(0, 1, 101));

    writer.write_header(writer.block_offset(101), kBtInternal, 3,
                        kXtPageMaxSlot, 0, 0, 101, 1);
    writer.write_xad(writer.xad_slot_offset(101, 2),
                     jvfixture::make_xad(0, 1, 100));

    const ImageView image(writer.data);
    Report report;
    ExtentIndex extents;
    TreeLimits limits;
    limits.max_nodes_per_inode = 64;
    const bool finished = verify_xtree_root(
        image, jvfixture::kRootOff, 2, jvfixture::kBlockSize,
        jvfixture::kImageBlocks, limits, extents, report);
    JV_EXPECT(!finished);
    JV_EXPECT(report.has_code(IssueCode::StructuralCycle));
}

JV_TEST(XTree_PhysicalAddressBeyondImageDetected) {
    jvfixture::ImageWriter writer;
    writer.write_header(jvfixture::kRootOff,
                        kBtRoot | kBtLeaf | kDxdIndex, 3,
                        kXtRootMaxSlot, 0, 0);
    writer.write_xad(jvfixture::kRootOff + 2 * kXadSize,
                     jvfixture::make_xad(0, 1, kXad40BitMask));  // 0xFFFFFFFFFF
    const ImageView image(writer.data);
    Report report;
    ExtentIndex extents;
    verify_xtree_root(image, jvfixture::kRootOff, 2, jvfixture::kBlockSize,
                      jvfixture::kImageBlocks, test_limits(), extents,
                      report);
    JV_EXPECT(report.has_code(IssueCode::XadPhysicalOutOfImage));
    JV_EXPECT(report.has_code(IssueCode::XadAddressSpaceExceeded));
}

JV_TEST(XTree_CrossInodePhysicalOverlapDetected) {
    jvfixture::ImageWriter writer;
    const std::size_t root_b_off = 0x41080;  // second inode at block 65

    writer.write_header(jvfixture::kRootOff,
                        kBtRoot | kBtLeaf | kDxdIndex, 3,
                        kXtRootMaxSlot, 0, 0);
    writer.write_xad(jvfixture::kRootOff + 2 * kXadSize,
                     jvfixture::make_xad(0, 10, 300));  // phys [300,310)

    writer.write_header(root_b_off, kBtRoot | kBtLeaf | kDxdIndex, 3,
                        kXtRootMaxSlot, 0, 0);
    writer.write_xad(root_b_off + 2 * kXadSize,
                     jvfixture::make_xad(0, 10, 305));  // phys [305,315) overlaps

    const ImageView image(writer.data);
    Report report;
    ExtentIndex extents;
    verify_xtree_root(image, jvfixture::kRootOff, 2, jvfixture::kBlockSize,
                      jvfixture::kImageBlocks, test_limits(), extents,
                      report);
    verify_xtree_root(image, root_b_off, 3, jvfixture::kBlockSize,
                      jvfixture::kImageBlocks, test_limits(), extents,
                      report);
    extents.check_overlaps(report);
    JV_EXPECT(report.has_code(IssueCode::PhysicalExtentOverlap));
    JV_EXPECT(report.has_code_with_context(IssueCode::PhysicalExtentOverlap,
                                          "cross-inode overlap"));
}
