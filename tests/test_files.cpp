#include "test_helpers.hpp"

using namespace cramfs_guard;
using namespace cramfs_test;

TEST(valid_multi_block_file_has_increasing_table_and_no_findings) {
    Node root;
    root.name = "/";
    root.type = Node::Type::Directory;
    Node file;
    file.name = "big.bin";
    file.type = Node::Type::Regular;
    file.mode = 0x81A4;
    file.uncompressedSize = 8192;  // 2 blocks
    file.blockSpans = {400, 384};
    root.children = {file};

    BuiltImage image = ImageBuilder().setTree(std::move(root)).build();
    Report report = validateImage(image.bytes);
    assertPasses(report);
    CHECK_EQ(report.stats.blockPointers, 2ULL);
    CHECK_EQ(report.stats.dataBlocks, 2ULL);
    CHECK(!report.has(IssueCode::BlockPointerNotMonotonic));
    CHECK(!report.has(IssueCode::BlockPointerOutOfRange));
    CHECK(!report.has(IssueCode::DataBlockOverlap));
}

TEST(block_table_array_out_of_bounds_is_reported) {
    BuiltImage image = buildDefaultImage();
    ImageBuilder::setInodeOffsetUnits(
        image.bytes, image.inodeOffset.at("/bin/sh"), 0x3FFFFFFu);

    Report report = validateImage(image.bytes);
    requireIssue(report, IssueCode::BlockTableOutOfBounds);
    CHECK(!report.acceptable(false));
}

TEST(block_pointer_out_of_range_is_reported) {
    BuiltImage image = buildDefaultImage();
    const std::uint64_t bpt = image.bptOffset.at("/bin/ls");
    // Second pointer masked to ~4 GiB, far beyond the image.
    ImageBuilder::patchBlockPointer(image.bytes, bpt, /*index=*/1,
                                    kBlockPointerMask);

    Report report = validateImage(image.bytes);
    const Issue* issue = requireIssue(report, IssueCode::BlockPointerOutOfRange);
    CHECK_EQ(issue->offset, bpt + 4);
    CHECK(!report.acceptable(false));
}

TEST(non_monotonic_block_pointer_table_is_reported) {
    BuiltImage image = buildDefaultImage();
    const std::uint64_t bpt = image.bptOffset.at("/bin/ls");
    const std::uint64_t firstEnd = image.blockEnds.at("/bin/ls").at(0);
    // Make entry #1 equal to entry #0 (strict increase violated).
    ImageBuilder::patchBlockPointer(image.bytes, bpt, 1,
                                    static_cast<std::uint32_t>(firstEnd));

    Report report = validateImage(image.bytes);
    requireIssue(report, IssueCode::BlockPointerNotMonotonic);
    CHECK(!report.acceptable(false));
}

TEST(empty_block_span_is_reported) {
    BuiltImage image = buildDefaultImage();
    const std::uint64_t bpt = image.bptOffset.at("/bin/sh");
    // One-block file: table ends at bpt+4; point the end back at the table.
    ImageBuilder::patchBlockPointer(image.bytes, bpt, 0,
                                    static_cast<std::uint32_t>(bpt));

    Report report = validateImage(image.bytes);
    requireIssue(report, IssueCode::BlockSpanInvalid);
    CHECK(!report.acceptable(false));
}

TEST(high_expansion_ratio_block_is_counted_as_warning) {
    Node root;
    root.name = "/";
    root.type = Node::Type::Directory;
    Node bomb;
    bomb.name = "zeroes.bin";
    bomb.type = Node::Type::Regular;
    bomb.uncompressedSize = 4096;
    bomb.blockSpans = {4};  // 4096 / 4 = 1024x expansion
    root.children = {bomb};

    BuiltImage image = ImageBuilder().setTree(std::move(root)).build();

    Report report = validateImage(image.bytes);
    const Issue* issue = requireIssue(report, IssueCode::HighCompressionRatio);
    CHECK_EQ(issue->severity, Severity::Warning);
    CHECK_EQ(report.stats.highRatioBlocks, 1ULL);
    CHECK_GE(report.stats.maxCompressionRatio, 1024.0);
    CHECK(report.acceptable(false));  // warnings do not block by default
    CHECK_EQ(report.errorCount(), 0);

    Config relaxed;
    relaxed.highCompressionRatioThreshold = 2048.0;
    Report relaxedReport = validateImage(image.bytes, relaxed);
    CHECK(!relaxedReport.has(IssueCode::HighCompressionRatio));
    CHECK_EQ(relaxedReport.stats.highRatioBlocks, 0ULL);

    Config strict;
    strict.treatWarningsAsErrors = true;
    Report strictReport = validateImage(image.bytes, strict);
    CHECK(!strictReport.acceptable(true));
}

TEST(data_block_overlap_between_files_is_reported) {
    // Hand-crafted layout where file B's second block span aliases file A's
    // single data block while every per-file pointer check stays monotonic.
    RawCramfs raw(512);

    // Root record @40: directory, stream size 32 (two 16-byte entries),
    // root stream at 52 (units 13).
    raw.inode(kRootInodeOffset, 0x41ED, 32, 0, 13);

    // Root stream @52: entry "a" (regular, 1 block) record @52, name @64.
    raw.inode(52, 0x81A4, 4096, 1, /*offsetUnits=*/200 >> 2);  // BPT A @200
    raw.writeName(64, "a");
    // Root stream @68: entry "b" (regular, 2 blocks) record @68, name @80.
    raw.inode(68, 0x81A4, 8192, 1, /*offsetUnits=*/120 >> 2);  // BPT B @120
    raw.writeName(80, "b");

    // File A: BPT @200 (one entry), table end 204, block span [204,260).
    raw.u32(200, 260);

    // File B: BPT @120 (two entries), table end 128.
    //   block 0: [128,160) via end pointer 160
    //   block 1: [160,260) via end pointer 260  -> overlaps A [204,260)
    raw.u32(120, 160);
    raw.u32(124, 260);

    raw.sealSuper(512);

    Report report = validateImage(raw.bytes());
    requireIssue(report, IssueCode::DataBlockOverlap);
    CHECK(!report.acceptable(false));
}

TEST(zero_size_regular_with_offset_is_warning) {
    Node root;
    root.name = "/";
    root.type = Node::Type::Directory;
    Node empty;
    empty.name = "empty";
    empty.type = Node::Type::Regular;
    empty.uncompressedSize = 0;
    root.children = {empty};

    BuiltImage image = ImageBuilder().setTree(std::move(root)).build();
    // The builder emits offset 0 for size-zero files; force a stray offset.
    ImageBuilder::setInodeOffsetUnits(
        image.bytes, image.inodeOffset.at("/empty"), 7);

    Report report = validateImage(image.bytes);
    requireIssue(report, IssueCode::ZeroSizeOffsetMismatch);
    CHECK(report.acceptable(false));
}
