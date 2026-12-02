#include "jv_test.hpp"
#include "fixture_builder.hpp"

using namespace jfsverify;

JV_TEST(Superblock_CanonicalPrimaryFieldsParseExactly) {
    jvfixture::CanonicalFixture fixture = jvfixture::make_canonical_fixture();
    const ImageView image(fixture.writer.data);
    Report report;
    SuperblockInfo sb;
    const bool valid = parse_superblock(
        image, jvfixture::kPrimarySbOff, "primary", sb, report);

    JV_EXPECT(valid);
    JV_EXPECT(report.ok());
    JV_EXPECT(sb.magic_valid);
    JV_EXPECT_EQ(sb.version, static_cast<std::uint32_t>(2));
    JV_EXPECT_EQ(sb.size_blocks,
                 static_cast<std::uint64_t>(jvfixture::kImageBlocks));
    JV_EXPECT_EQ(sb.block_size, jvfixture::kBlockSize);
    JV_EXPECT_EQ(sb.l2_block_size, static_cast<std::uint16_t>(12));
    JV_EXPECT_EQ(sb.ag_size, static_cast<std::uint32_t>(256));
    JV_EXPECT_EQ(sb.physical_block_size, static_cast<std::uint32_t>(512));
    JV_EXPECT_EQ(sb.l2_physical_block_size, static_cast<std::uint16_t>(9));
}

JV_TEST(Superblock_PrimaryBackupConsistentInCanonicalImage) {
    jvfixture::CanonicalFixture fixture = jvfixture::make_canonical_fixture();
    const ImageView image(fixture.writer.data);
    Report report;
    SuperblockInfo primary;
    const std::uint32_t bsize = verify_superblocks(
        image, fixture.plan.superblock, 4096, primary, report);
    JV_EXPECT(report.ok());
    JV_EXPECT_EQ(bsize, jvfixture::kBlockSize);
}

JV_TEST(Superblock_BackupAgsizeMismatchDetected) {
    jvfixture::CanonicalFixture fixture = jvfixture::make_canonical_fixture();
    // Corrupt only the backup copy's s_agsize.
    fixture.writer.u32(jvfixture::kBackupSbOff + kSbOffAgsize, 999);
    const ImageView image(fixture.writer.data);
    Report report;
    SuperblockInfo primary;
    verify_superblocks(image, fixture.plan.superblock, 4096, primary, report);
    JV_EXPECT(report.has_code(IssueCode::SbBackupMismatch));
    JV_EXPECT(!report.ok());
}

JV_TEST(Superblock_BackupSizeMismatchDetected) {
    jvfixture::CanonicalFixture fixture = jvfixture::make_canonical_fixture();
    // Corrupt the backup copy's s_size to a different but still plausible
    // aggregate size (the backup stays self-consistent, so the dual-copy
    // comparison is what flags the divergence).
    fixture.writer.u64(jvfixture::kBackupSbOff + kSbOffSize, 2048);
    const ImageView image(fixture.writer.data);
    Report report;
    SuperblockInfo primary;
    verify_superblocks(image, fixture.plan.superblock, 4096, primary, report);
    JV_EXPECT(report.has_code(IssueCode::SbBackupMismatch));
}

JV_TEST(Superblock_BadMagicAt32KiBDetected) {
    jvfixture::ImageWriter writer;
    writer.write_superblock(jvfixture::kPrimarySbOff);
    writer.u8(jvfixture::kPrimarySbOff + 0, 'N');
    writer.u8(jvfixture::kPrimarySbOff + 1, 'O');
    writer.u8(jvfixture::kPrimarySbOff + 2, 'P');
    writer.u8(jvfixture::kPrimarySbOff + 3, 'E');
    const ImageView image(writer.data);
    Report report;
    SuperblockInfo primary;
    const std::uint32_t bsize = verify_superblocks(
        image, SuperblockLayout{}, 4096, primary, report);
    JV_EXPECT(report.has_code(IssueCode::SbMagicInvalid));
    JV_EXPECT_EQ(bsize, static_cast<std::uint32_t>(4096));  // fallback
}

JV_TEST(Superblock_InconsistentL2BsizeDetected) {
    jvfixture::ImageWriter writer;
    writer.write_superblock(jvfixture::kPrimarySbOff);
    writer.u16(jvfixture::kPrimarySbOff + kSbOffL2Bsize, 10);
    const ImageView image(writer.data);
    Report report;
    SuperblockInfo sb;
    const bool valid = parse_superblock(
        image, jvfixture::kPrimarySbOff, "primary", sb, report);
    JV_EXPECT(!valid);
    JV_EXPECT(report.has_code(IssueCode::SbFieldInvalid));
}

JV_TEST(Superblock_TruncatedImageDoesNotCrash) {
    const std::vector<std::uint8_t> tiny(16, 0);
    const ImageView image(tiny);
    Report report;
    SuperblockInfo sb;
    const bool valid = parse_superblock(
        image, jvfixture::kPrimarySbOff, "primary", sb, report);
    JV_EXPECT(!valid);
    JV_EXPECT(report.has_code(IssueCode::SbTruncated));

    SuperblockLayout layout;
    layout.require_backup = false;
    Report report2;
    SuperblockInfo primary;
    const std::uint32_t bsize =
        verify_superblocks(image, layout, 2048, primary, report2);
    JV_EXPECT_EQ(bsize, static_cast<std::uint32_t>(2048));
    JV_EXPECT(report2.has_code(IssueCode::SbTruncated));
}
