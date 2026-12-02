#include <iostream>

#include "jv_test.hpp"
#include "fixture_builder.hpp"

using namespace jfsverify;

namespace {

Report run_canonical(jvfixture::CanonicalFixture& fixture) {
    const ImageView image(fixture.writer.data);
    return verify_image(image, fixture.plan);
}

void dump_report_on_failure(const Report& report) {
    if (!report.ok()) {
        std::cout << report.format();
    }
}

}  // namespace

// Scenario 1 (positive): a legal three-level XTree (inline root -> external
// internal pages -> four leaf pages) together with a consistent dmap must
// verify with zero errors.
JV_TEST(E2E_LegalThreeLevelXTree_AndDmap_FullVerificationPasses) {
    jvfixture::CanonicalFixture fixture = jvfixture::make_canonical_fixture();
    const Report report = run_canonical(fixture);
    dump_report_on_failure(report);
    JV_EXPECT(report.ok());
    JV_EXPECT_EQ(report.error_count(), static_cast<std::size_t>(0));
    JV_EXPECT(!report.has_code(IssueCode::LeafChainCycle));
    JV_EXPECT(!report.has_code(IssueCode::DmapStreeMismatch));
    JV_EXPECT(!report.has_code(IssueCode::DmapBlockFreeReference));
}

// Scenario 2: a 40-bit concatenated physical address in the inline root
// (addr1=0xFF, addr2=0xFFFFFFFF => 0xFFFFFFFFFF) must be rejected as an
// out-of-bounds child/extent range instead of driving a wild traversal.
JV_TEST(E2E_Scenario_40BitConcatenatedAddressOutOfBounds_Detected) {
    jvfixture::CanonicalFixture fixture = jvfixture::make_canonical_fixture();
    const Xad bad_root_entry{/*flag=*/0, /*logical=*/256, /*len=*/1,
                            /*phys=*/kXad40BitMask};
    fixture.writer.write_xad(jvfixture::kRootOff + 3 * kXadSize,
                             bad_root_entry);

    const Report report = run_canonical(fixture);
    dump_report_on_failure(report);
    JV_EXPECT(!report.ok());
    JV_EXPECT(report.has_code(IssueCode::ChildNodeOutOfRange));
    JV_EXPECT(report.has_code(IssueCode::XadPhysicalOutOfImage));
    JV_EXPECT(report.has_code(IssueCode::XadAddressSpaceExceeded));
}

// Scenario 3: the sibling leaf doubly-linked list is turned into a ring
// (L4.next points back at L1).  The visited-set walk must detect the cycle.
JV_TEST(E2E_Scenario_LeafLinkedListCycle_Detected) {
    jvfixture::CanonicalFixture fixture = jvfixture::make_canonical_fixture();
    const std::size_t l4_next_offset =
        static_cast<std::size_t>(jvfixture::kL4Block) * jvfixture::kBlockSize +
        0x00;  // header.next
    fixture.writer.u64(l4_next_offset, jvfixture::kL1Block);

    const Report report = run_canonical(fixture);
    dump_report_on_failure(report);
    JV_EXPECT(!report.ok());
    JV_EXPECT(report.has_code(IssueCode::LeafChainCycle));
}

// Scenario 3b: a compact two-leaf bidirectional ring where both next and
// prev pointers are mutually consistent but never terminate.
JV_TEST(E2E_Scenario_LeafChainBidirectionalRing_Detected) {
    jvfixture::ImageWriter writer;
    writer.write_header(jvfixture::kRootOff,
                        kBtRoot | kBtInternal | kDxdIndex, 4,
                        kXtRootMaxSlot, 0, 0);
    writer.write_xad(jvfixture::kRootOff + 2 * kXadSize,
                     jvfixture::make_xad(0, 1, 300));
    writer.write_xad(jvfixture::kRootOff + 3 * kXadSize,
                     jvfixture::make_xad(100, 1, 301));

    // Leaf A (block 300) <-> Leaf B (block 301) closed ring.
    writer.write_header(writer.block_offset(300), kBtLeaf, 3,
                        kXtPageMaxSlot, /*next=*/301, /*prev=*/301,
                        300, 1);
    writer.write_xad(writer.xad_slot_offset(300, 2),
                     jvfixture::make_xad(0, 10, 500));
    writer.write_header(writer.block_offset(301), kBtLeaf, 3,
                        kXtPageMaxSlot, /*next=*/300, /*prev=*/300,
                        301, 1);
    writer.write_xad(writer.xad_slot_offset(301, 2),
                     jvfixture::make_xad(100, 10, 510));

    const ImageView image(writer.data);
    Report report;
    ExtentIndex extents;
    verify_xtree_root(image, jvfixture::kRootOff, 2, jvfixture::kBlockSize,
                      jvfixture::kImageBlocks, TreeLimits{}, extents,
                      report);
    JV_EXPECT(!report.ok());
    JV_EXPECT(report.has_code(IssueCode::LeafChainCycle));
}

// Scenario 4: the buddy summary tree (stree) node values disagree with the
// exact maximum contiguous free runs of the underlying bitmap.
JV_TEST(E2E_Scenario_BuddySummaryTreeMismatch_Detected) {
    jvfixture::CanonicalFixture fixture = jvfixture::make_canonical_fixture();
    fixture.writer.u16(jvfixture::dmap_stree_node_offset(0), 1234);

    const Report report = run_canonical(fixture);
    dump_report_on_failure(report);
    JV_EXPECT(!report.ok());
    JV_EXPECT(report.has_code(IssueCode::DmapStreeMismatch));
    // The bitmap itself still matches the XTree, so no allocation fault.
    JV_EXPECT(!report.has_code(IssueCode::DmapBlockFreeReference));
}

// Scenario 5: an extent is active in the XTree but its first physical block
// is marked free in a self-consistent dmap (summary rebuilt to match).
JV_TEST(E2E_Scenario_FreeBlockIllegalReference_Detected) {
    jvfixture::CanonicalFixture fixture = jvfixture::make_canonical_fixture();
    jvfixture::set_dmap_bit(fixture.writer.data, 260, /*allocated=*/false);
    jvfixture::recompute_dmap_summary(fixture.writer.data);

    const Report report = run_canonical(fixture);
    dump_report_on_failure(report);
    JV_EXPECT(!report.ok());
    JV_EXPECT(report.has_code(IssueCode::DmapBlockFreeReference));
    JV_EXPECT(report.has_code_with_text(
        IssueCode::DmapBlockFreeReference, "first free block=260"));
    // The forged dmap is internally consistent, so the stree check must pass.
    JV_EXPECT(!report.has_code(IssueCode::DmapStreeMismatch));
}

// The report formatter must render every diagnostic with its stable code.
JV_TEST(E2E_ReportFormattingListsCodes) {
    Report report;
    report.error(IssueCode::LeafChainCycle, "ring", "inode=2");
    const std::string text = report.format();
    JV_EXPECT(text.find("LEAF_CHAIN_CYCLE") != std::string::npos);
    JV_EXPECT(text.find("inode=2") != std::string::npos);
    JV_EXPECT(!report.ok());
}
