#include "test_helpers.hpp"

using namespace cramfs_guard;
using namespace cramfs_test;

TEST(directory_offset_expanded_beyond_eof_is_reported) {
    BuiltImage image = buildDefaultImage();
    ImageBuilder::setInodeOffsetUnits(
        image.bytes, image.inodeOffset.at("/etc"), 0x3FFFFFFu);

    Report report = validateImage(image.bytes);
    requireIssue(report, IssueCode::OffsetOutOfBounds);
    CHECK(!report.acceptable(false));
}

TEST(directory_offset_inside_superblock_record_is_rejected) {
    BuiltImage image = buildDefaultImage();
    // units=10 -> byte offset 40, which is the embedded root inode itself.
    ImageBuilder::setInodeOffsetUnits(image.bytes,
                                       image.inodeOffset.at("/lib"), 10);

    Report report = validateImage(image.bytes);
    requireIssue(report, IssueCode::OffsetOutOfBounds);
    CHECK(!report.acceptable(false));
}

TEST(shifted_offset_boundary_uses_left_shift_expansion) {
    BuiltImage image = buildDefaultImage();
    const std::uint64_t etcStream = image.dataOffset.at("/etc");
    const std::uint32_t encoded = static_cast<std::uint32_t>(etcStream >> 2);
    CHECK_EQ(expandShiftedOffset(encoded), etcStream);

    // Encoded value just past the image boundary after expansion.
    const std::uint32_t badUnits =
        static_cast<std::uint32_t>((image.bytes.size() + 7) >> 2);
    ImageBuilder::setInodeOffsetUnits(image.bytes,
                                       image.inodeOffset.at("/etc"), badUnits);
    Report report = validateImage(image.bytes);
    requireIssue(report, IssueCode::OffsetOutOfBounds);
}

TEST(physical_truncation_mid_inode_record_is_reported) {
    BuiltImage image = buildDefaultImage();
    // Root stream declares 20 bytes: one complete 16-byte entry followed by
    // 4 trailing bytes of a cut inode record.
    RawCramfs raw(200);
    raw.inode(kRootInodeOffset, 0x41ED, /*size=*/20, /*namelen=*/0,
              /*offsetUnits=*/13);  // root stream @52
    raw.inode(52, 0x81A4, /*size=*/0, /*namelenWords=*/1,
              /*offsetUnits=*/0);  // empty regular entry "a"
    raw.writeName(64, "a");
    raw.sealSuper(200);

    Report report = validateImage(raw.bytes());
    requireIssue(report, IssueCode::InodeTruncated);
    CHECK(!report.acceptable(false));

    // Hard truncation of a full image surfaces the stream-bound / record error.
    image.bytes.resize(kSuperRecordSize + 5);  // only 5 bytes of root stream

    Report truncated = validateImage(image.bytes);
    CHECK(truncated.has(IssueCode::OffsetOutOfBounds) ||
          truncated.has(IssueCode::InodeTruncated));
    CHECK(!truncated.acceptable(false));
}

TEST(name_record_escaping_directory_stream_is_reported) {
    BuiltImage image = buildDefaultImage();
    const std::uint64_t binInode = image.inodeOffset.at("/bin");
    ImageBuilder::setNamelenWords(image.bytes, binInode, 63);  // 252-byte name

    Report report = validateImage(image.bytes);
    requireIssue(report, IssueCode::NameTruncated);
    CHECK(!report.acceptable(false));
}

TEST(zero_namelen_child_is_reported) {
    BuiltImage image = buildDefaultImage();
    ImageBuilder::setNamelenWords(image.bytes,
                                   image.inodeOffset.at("/bin"), 0);

    Report report = validateImage(image.bytes);
    requireIssue(report, IssueCode::EmptyName);
    CHECK(!report.acceptable(false));
}

TEST(child_interval_overlap_via_shifted_directory_stream) {
    // Hand-crafted image: root stream holds entries A@52 and B@68. B is a
    // directory whose stream is shifted to 56, so its first parsed record
    // interval [56,72) overlaps A's node interval [52,68).
    RawCramfs raw(512);
    raw.inode(kRootInodeOffset, 0x41ED, /*size=*/32, /*namelen=*/0,
              /*offsetUnits=*/13);  // root stream @52
    raw.inode(52, 0x41ED, 0, /*namelenWords=*/1, /*offsetUnits=*/0);  // A
    raw.writeName(64, "a");
    raw.inode(68, 0x41ED, /*size=*/16, /*namelenWords=*/1,
              /*offsetUnits=*/14);  // B stream @56
    raw.writeName(80, "b");
    raw.sealSuper(512);

    Report report = validateImage(raw.bytes());
    requireIssue(report, IssueCode::ChildIntervalOverlap);
    CHECK(!report.acceptable(false));
}

TEST(parent_cycle_when_directory_stream_points_to_root_stream) {
    BuiltImage image = buildDefaultImage();
    // /evil's children stream is redirected to the root stream (offset 52).
    ImageBuilder::setInodeOffsetUnits(image.bytes,
                                       image.inodeOffset.at("/evil"),
                                       kSuperRecordSize >> kOffsetUnitShift);

    Report report = validateImage(image.bytes);
    requireIssue(report, IssueCode::DirectoryCycle);
    CHECK(!report.acceptable(false));
}

TEST(sibling_offset_ring_is_detected) {
    BuiltImage image = ImageBuilder().setTree(makeRingTree()).build();

    // ringC (child of ringA) is redirected to ringA's stream which contains
    // ringC's own record; ringD (child of ringB) is redirected to ringB's
    // stream which contains ringD's record. Cross wiring creates the ring:
    // ringC -> ringB stream (ringD) -> ringA stream (ringC record reused).
    ImageBuilder::setInodeOffsetUnits(
        image.bytes, image.inodeOffset.at("/ringA/ringC"),
        static_cast<std::uint32_t>(image.dataOffset.at("/ringB") >>
                                   kOffsetUnitShift));
    ImageBuilder::setInodeOffsetUnits(
        image.bytes, image.inodeOffset.at("/ringB/ringD"),
        static_cast<std::uint32_t>(image.dataOffset.at("/ringA") >>
                                   kOffsetUnitShift));

    Report report = validateImage(image.bytes);
    requireIssue(report, IssueCode::DirectoryCycle);
    CHECK(!report.acceptable(false));
}

TEST(deep_directory_chain_hits_depth_limit) {
    Node root;
    root.name = "/";
    root.type = Node::Type::Directory;

    Node* current = &root;
    for (int depth = 1; depth <= 8; ++depth) {
        Node directory;
        directory.name = "d" + std::to_string(depth);
        directory.type = Node::Type::Directory;
        current->children.push_back(std::move(directory));
        current = &current->children.back();
    }
    Node leaf;
    leaf.name = "f.txt";
    leaf.type = Node::Type::Regular;
    leaf.uncompressedSize = 32;
    leaf.blockSpans = {8};
    current->children.push_back(std::move(leaf));

    BuiltImage image = ImageBuilder().setTree(std::move(root)).build();

    Config strictDepth;
    strictDepth.maxRecursionDepth = 3;
    Report limited = validateImage(image.bytes, strictDepth);
    requireIssue(limited, IssueCode::RecursionDepthExceeded);
    CHECK(!limited.acceptable(false));

    Report full = validateImage(image.bytes);  // default limit 256
    assertPasses(full);
}

TEST(corrupted_root_mode_is_rejected) {
    BuiltImage image = buildDefaultImage();
    // Root inode mode lives at offset 40 (u16). Change directory (0x41ED)
    // to a regular-file type nibble while keeping the image otherwise valid.
    putU16(image.bytes, kRootInodeOffset, 0x81A4);  // S_IFREG | 0644
    ImageBuilder::resealCrc(image.bytes);

    Report report = validateImage(image.bytes);
    requireIssue(report, IssueCode::RootInodeInvalid);
    CHECK(!report.completed);
    CHECK(!report.acceptable(false));
}
