#include "jv_test.hpp"
#include "fixture_builder.hpp"

using namespace jfsverify;

JV_TEST(Dmap_StreeValuesAreExactMaxFreeRuns_AllFree) {
    const DmapGeometry geometry{8, 4};
    std::vector<std::uint32_t> bitmap(geometry.words, 0);  // every bit free
    const std::vector<std::uint16_t> tree =
        compute_dmap_stree(bitmap, geometry);
    JV_EXPECT_EQ(tree.size(), geometry.stree_nodes());
    JV_EXPECT_EQ(tree[0], static_cast<std::uint16_t>(256));  // root: whole page
    JV_EXPECT_EQ(tree[1], static_cast<std::uint16_t>(128));
    JV_EXPECT_EQ(tree[2], static_cast<std::uint16_t>(128));
    JV_EXPECT_EQ(tree[3], static_cast<std::uint16_t>(64));
    JV_EXPECT_EQ(tree[6], static_cast<std::uint16_t>(64));
    for (std::uint32_t leaf = 7; leaf < 15; ++leaf) {
        JV_EXPECT_EQ(tree[leaf], static_cast<std::uint16_t>(32));
    }
}

JV_TEST(Dmap_StreeCrossWordRunAndBuddyIntervalsExact) {
    // 2-word / 2-level tree: root + two word leaves.
    const DmapGeometry geometry{2, 2};
    JV_EXPECT(geometry.valid());
    std::vector<std::uint32_t> bitmap(2, 0);
    // word0: low 16 bits allocated, high 16 free (blocks 16..31 free).
    bitmap[0] = 0x0000FFFFU;
    // word1: low 8 bits free (blocks 32..39), rest allocated.
    bitmap[1] = 0xFFFFFF00U;
    const std::vector<std::uint16_t> tree =
        compute_dmap_stree(bitmap, geometry);
    JV_EXPECT_EQ(tree.size(), static_cast<std::size_t>(3));
    JV_EXPECT_EQ(tree[1], static_cast<std::uint16_t>(16));  // word0 run
    JV_EXPECT_EQ(tree[2], static_cast<std::uint16_t>(8));   // word1 run
    // Contiguous run crosses the word boundary: blocks 16..39 = 24.
    JV_EXPECT_EQ(tree[0], static_cast<std::uint16_t>(24));
}

JV_TEST(Dmap_CanonicalPageSelfConsistentWithExactNodes) {
    jvfixture::CanonicalFixture fixture = jvfixture::make_canonical_fixture();
    const ImageView image(fixture.writer.data);
    Report report;
    DmapPage page;
    const bool parsed =
        parse_dmap(image, jvfixture::kDmapPageBlock, jvfixture::kBlockSize,
                   jvfixture::kDmapBaseBlock,
                   jvfixture::canonical_dmap_geometry(), page, report);
    JV_EXPECT(parsed);
    JV_EXPECT(report.ok());
    verify_dmap_self(page, report);
    JV_EXPECT(report.ok());
    JV_EXPECT_EQ(page.nblocks, static_cast<std::uint32_t>(256));
    JV_EXPECT_EQ(page.nfree, static_cast<std::uint32_t>(12));
    // Free runs: [256,260) length 4 and [504,512) length 8.
    JV_EXPECT_EQ(page.stree[0], static_cast<std::uint16_t>(8));  // root
    JV_EXPECT_EQ(page.stree[7], static_cast<std::uint16_t>(4));  // word0
    JV_EXPECT_EQ(page.stree[14], static_cast<std::uint16_t>(8));  // word7
}

JV_TEST(Dmap_StreeTamperIsDetected) {
    jvfixture::CanonicalFixture fixture = jvfixture::make_canonical_fixture();
    fixture.writer.u16(jvfixture::dmap_stree_node_offset(0), 999);
    const ImageView image(fixture.writer.data);
    Report report;
    DmapPage page;
    JV_EXPECT(parse_dmap(image, jvfixture::kDmapPageBlock,
                         jvfixture::kBlockSize, jvfixture::kDmapBaseBlock,
                         jvfixture::canonical_dmap_geometry(), page, report));
    verify_dmap_self(page, report);
    JV_EXPECT(report.has_code(IssueCode::DmapStreeMismatch));
    JV_EXPECT(report.has_code_with_context(IssueCode::DmapStreeMismatch,
                                          "stree-node=0"));
}

JV_TEST(Dmap_FreeBlockInsideReferencedExtentDetected) {
    jvfixture::CanonicalFixture fixture = jvfixture::make_canonical_fixture();
    // The first canonical extent starts at physical block 260.  Clear that
    // allocation bit and rebuild the summary so the dmap is internally
    // self-consistent but contradicts the XTree.
    jvfixture::set_dmap_bit(fixture.writer.data, 260, false);
    jvfixture::recompute_dmap_summary(fixture.writer.data);

    const ImageView image(fixture.writer.data);
    Report parse_report;
    DmapPage page;
    JV_EXPECT(parse_dmap(image, jvfixture::kDmapPageBlock,
                         jvfixture::kBlockSize, jvfixture::kDmapBaseBlock,
                         jvfixture::canonical_dmap_geometry(), page,
                         parse_report));
    verify_dmap_self(page, parse_report);
    JV_EXPECT(parse_report.ok());  // summary now matches the tampered bitmap

    std::vector<DmapPage> pages;
    pages.push_back(page);
    Report alloc_report;
    verify_extent_allocation(pages, /*inode=*/2, /*logical=*/0,
                             /*phys_start=*/260, /*length=*/64,
                             alloc_report);
    JV_EXPECT(alloc_report.has_code(IssueCode::DmapBlockFreeReference));
    JV_EXPECT(alloc_report.has_code_with_text(
        IssueCode::DmapBlockFreeReference, "first free block=260"));
}

JV_TEST(Dmap_UncoveredExtentReported) {
    jvfixture::CanonicalFixture fixture = jvfixture::make_canonical_fixture();
    const ImageView image(fixture.writer.data);
    Report report;
    DmapPage page;
    JV_EXPECT(parse_dmap(image, jvfixture::kDmapPageBlock,
                         jvfixture::kBlockSize, jvfixture::kDmapBaseBlock,
                         jvfixture::canonical_dmap_geometry(), page, report));
    std::vector<DmapPage> pages;
    pages.push_back(page);
    Report alloc_report;
    verify_extent_allocation(pages, 2, 0, /*phys_start=*/700,
                             /*length=*/8, alloc_report);
    JV_EXPECT(alloc_report.has_code(IssueCode::DmapBlockUncovered));
}

JV_TEST(Dmap_InvalidGeometryRejected) {
    jvfixture::CanonicalFixture fixture = jvfixture::make_canonical_fixture();
    const ImageView image(fixture.writer.data);
    const DmapGeometry bad_geometry{4, 4};  // words(4) != leaves(8)
    Report report;
    DmapPage page;
    const bool parsed =
        parse_dmap(image, jvfixture::kDmapPageBlock, jvfixture::kBlockSize,
                   jvfixture::kDmapBaseBlock, bad_geometry, page, report);
    JV_EXPECT(!parsed);
    JV_EXPECT(report.has_code(IssueCode::DmapBadGeometry));
}

JV_TEST(Dmap_TruncatedPageReported) {
    const std::vector<std::uint8_t> small(64, 0);
    const ImageView image(small);
    Report report;
    DmapPage page;
    const bool parsed =
        parse_dmap(image, /*block=*/0, jvfixture::kBlockSize,
                   jvfixture::kDmapBaseBlock,
                   jvfixture::canonical_dmap_geometry(), page, report);
    JV_EXPECT(!parsed);
    JV_EXPECT(report.has_code(IssueCode::DmapTruncated));
}
