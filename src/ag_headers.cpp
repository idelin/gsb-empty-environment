// SPDX-License-Identifier: MIT

#include "xfsguard_internal.hpp"

#include <algorithm>

namespace xfsguard {

namespace {

// Lightweight validation of an AGF free-space btree root: magic, CRC,
// root block bounds and the stored height (bb_level + 1).
void probeAgfRoot(ScanContext& ctx, uint32_t agno, uint32_t rootAgbno,
                  uint32_t storedLevel, BtreeKind kind) {
    const Geometry& geo = ctx.geo;
    if (rootAgbno >= geo.agBlocks) {
        ctx.addIssue(IssueCode::AgRootBad, Severity::Error,
                     "AGF btree root agbno " + std::to_string(rootAgbno) +
                         " is outside AG " + std::to_string(agno) +
                         " (agBlocks=" + std::to_string(geo.agBlocks) + ")",
                     geo.agBlockBytes(agno, rootAgbno), agno, rootAgbno);
        return;
    }

    BtreeHeader root;
    if (!readBtreeHeader(ctx, kind, agno, rootAgbno, root)) {
        return; // magic/CRC/truncation issues already recorded
    }
    ctx.addMetadataBlock(agno, rootAgbno);

    if (root.level > XFS_MAX_BTREE_LEVEL) {
        ctx.addIssue(IssueCode::AgRootBad, Severity::Error,
                     "AGF root bb_level " + std::to_string(root.level) +
                         " exceeds bound",
                     root.absOffset + BTREE_OFF_LEVEL, agno, rootAgbno);
    }
    if (storedLevel < 1 || storedLevel > XFS_MAX_BTREE_LEVEL + 1 ||
        static_cast<uint32_t>(root.level) + 1 != storedLevel) {
        ctx.addIssue(IssueCode::AgRootBad, Severity::Error,
                     "AGF stored tree height " +
                         std::to_string(storedLevel) +
                         " inconsistent with root bb_level+1=" +
                         std::to_string(root.level + 1),
                     root.absOffset, agno, rootAgbno);
    }
}

} // namespace

void scanAllocationGroups(ScanContext& ctx) {
    const Geometry& geo = ctx.geo;
    const uint32_t agCount =
        std::min(geo.agCount, XFS_MAX_AG_COUNT_SCAN);

    uint32_t scanned = 0;
    uint32_t agfCrcOk = 0;
    uint32_t agiCrcOk = 0;

    for (uint32_t agno = 0; agno < agCount; ++agno) {
        const uint64_t agfOffset = geo.agBlockBytes(agno, AG_BLOCK_AGF);
        const uint64_t agiOffset = geo.agBlockBytes(agno, AG_BLOCK_AGI);

        if (!ctx.blockAvailable(agfOffset) ||
            !ctx.blockAvailable(agiOffset)) {
            ctx.addIssue(IssueCode::AgHeaderUnreadable, Severity::Error,
                         "AG " + std::to_string(agno) +
                             " AGF/AGI header blocks are outside the image",
                         agfOffset, agno, AG_BLOCK_AGF);
            break; // AGs are laid out contiguously; later AGs cannot exist
        }

        ++scanned;
        for (uint32_t b = 0; b < AG_RESERVED_HEADER_BLOCKS; ++b) {
            ctx.addMetadataBlock(agno, b);
        }

        // ---- AGF -------------------------------------------------------
        const uint8_t* agf = ctx.data + agfOffset;
        if (beLoad32(agf + AGF_OFF_MAGIC) != XFS_AGF_MAGIC) {
            ctx.addIssue(IssueCode::AgfMagicBad, Severity::Error,
                         "bad AGF magic in AG " + std::to_string(agno) +
                             " (expected 'XAGF' 0x58414746)",
                         agfOffset + AGF_OFF_MAGIC, agno, AG_BLOCK_AGF);
        } else {
            if (beLoad32(agf + AGF_OFF_VERSION) != XFS_AGF_VERSION) {
                ctx.addIssue(IssueCode::AgfVersionBad, Severity::Error,
                             "AGF versionnum != 1 in AG " +
                                 std::to_string(agno),
                             agfOffset + AGF_OFF_VERSION, agno,
                             AG_BLOCK_AGF);
            }
            if (beLoad32(agf + AGF_OFF_SEQNO) != agno) {
                ctx.addIssue(IssueCode::AgfSeqnoBad, Severity::Error,
                             "AGF seqno " +
                                 std::to_string(
                                     beLoad32(agf + AGF_OFF_SEQNO)) +
                                 " != AG number " + std::to_string(agno),
                             agfOffset + AGF_OFF_SEQNO, agno,
                             AG_BLOCK_AGF);
            }
            const uint32_t length = beLoad32(agf + AGF_OFF_LENGTH);
            const bool lastAg = (agno + 1 == geo.agCount);
            if (length == 0 || length > geo.agBlocks ||
                (!lastAg && length != geo.agBlocks)) {
                ctx.addIssue(IssueCode::AgfLengthBad, Severity::Error,
                             "AGF length " + std::to_string(length) +
                                 " inconsistent with sb_agblocks " +
                                 std::to_string(geo.agBlocks) +
                                 (lastAg ? " (last AG may be shorter)" : ""),
                             agfOffset + AGF_OFF_LENGTH, agno,
                             AG_BLOCK_AGF);
            }

            bool crcOk = true;
            if (ctx.options.verifyCrc) {
                crcOk = crc32cVerifyBe(agf, geo.blockSize, AGF_OFF_CRC);
                if (!crcOk) {
                    ctx.addIssue(IssueCode::AgfCrcMismatch,
                                 Severity::Error,
                                 "AGF CRC-32C mismatch in AG " +
                                     std::to_string(agno),
                                 agfOffset + AGF_OFF_CRC, agno,
                                 AG_BLOCK_AGF);
                }
            }
            if (crcOk) ++agfCrcOk;

            const uint32_t bnoRoot =
                beLoad32(agf + AGF_OFF_BNO_ROOT);
            const uint32_t cntRoot =
                beLoad32(agf + AGF_OFF_CNT_ROOT);
            const uint32_t bnoLevel =
                beLoad32(agf + AGF_OFF_BNO_LEVEL);
            const uint32_t cntLevel =
                beLoad32(agf + AGF_OFF_CNT_LEVEL);
            probeAgfRoot(ctx, agno, bnoRoot, bnoLevel,
                         BtreeKind::AllocBno);
            probeAgfRoot(ctx, agno, cntRoot, cntLevel,
                         BtreeKind::AllocCnt);
        }

        // ---- AGI -------------------------------------------------------
        const uint8_t* agi = ctx.data + agiOffset;
        if (beLoad32(agi + AGI_OFF_MAGIC) != XFS_AGI_MAGIC) {
            ctx.addIssue(IssueCode::AgiMagicBad, Severity::Error,
                         "bad AGI magic in AG " + std::to_string(agno) +
                             " (expected 'XAGI' 0x58414749)",
                         agiOffset + AGI_OFF_MAGIC, agno, AG_BLOCK_AGI);
            continue;
        }

        if (beLoad32(agi + AGI_OFF_VERSION) != XFS_AGI_VERSION) {
            ctx.addIssue(IssueCode::AgiVersionBad, Severity::Error,
                         "AGI versionnum != 1 in AG " +
                             std::to_string(agno),
                         agiOffset + AGI_OFF_VERSION, agno, AG_BLOCK_AGI);
        }
        if (beLoad32(agi + AGI_OFF_SEQNO) != agno) {
            ctx.addIssue(IssueCode::AgiSeqnoBad, Severity::Error,
                         "AGI seqno mismatch in AG " +
                             std::to_string(agno),
                         agiOffset + AGI_OFF_SEQNO, agno, AG_BLOCK_AGI);
        }
        const uint32_t agiLength = beLoad32(agi + AGI_OFF_LENGTH);
        const bool lastAg = (agno + 1 == geo.agCount);
        if (agiLength == 0 || agiLength > geo.agBlocks ||
            (!lastAg && agiLength != geo.agBlocks)) {
            ctx.addIssue(IssueCode::AgiLengthBad, Severity::Error,
                         "AGI length " + std::to_string(agiLength) +
                             " inconsistent with sb_agblocks",
                         agiOffset + AGI_OFF_LENGTH, agno, AG_BLOCK_AGI);
        }

        bool crcOk = true;
        if (ctx.options.verifyCrc) {
            crcOk = crc32cVerifyBe(agi, geo.blockSize, AGI_OFF_CRC);
            if (!crcOk) {
                ctx.addIssue(IssueCode::AgiCrcMismatch, Severity::Error,
                             "AGI CRC-32C mismatch in AG " +
                                 std::to_string(agno),
                             agiOffset + AGI_OFF_CRC, agno, AG_BLOCK_AGI);
            }
        }
        if (crcOk) ++agiCrcOk;

        const uint32_t inobtRoot = beLoad32(agi + AGI_OFF_ROOT);
        const uint32_t inobtLevel = beLoad32(agi + AGI_OFF_LEVEL);
        if (inobtRoot >= geo.agBlocks) {
            ctx.addIssue(IssueCode::AgRootBad, Severity::Error,
                         "AGI inobt root agbno " +
                             std::to_string(inobtRoot) +
                             " outside AG " + std::to_string(agno),
                         geo.agBlockBytes(agno, inobtRoot), agno,
                         inobtRoot);
            continue;
        }
        if (inobtLevel < 1 || inobtLevel > XFS_MAX_BTREE_LEVEL + 1) {
            ctx.addIssue(IssueCode::AgRootBad, Severity::Error,
                         "AGI agi_level " + std::to_string(inobtLevel) +
                             " out of bounds in AG " +
                             std::to_string(agno),
                         agiOffset + AGI_OFF_LEVEL, agno, AG_BLOCK_AGI);
            continue;
        }

        walkInobtTree(ctx, agno, inobtRoot, inobtLevel);
    }

    ctx.report.stats.agsScanned = scanned;
    ctx.report.stats.agfCrcOk = agfCrcOk;
    ctx.report.stats.agiCrcOk = agiCrcOk;
}

} // namespace xfsguard
