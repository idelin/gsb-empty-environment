// SPDX-License-Identifier: MIT

#include "xfsguard_internal.hpp"

#include <algorithm>
#include <cstdio>

namespace xfsguard {

namespace {

// Parse the reduced B+tree root embedded in an inode fork
// (struct xfs_bmdr_block: be16 level, be16 numrecs, then compact
// keys+pointers for nodes or packed extent records for leaves).
void parseInlineBmdr(ScanContext& ctx, const InodeRef& owner, uint8_t fork,
                     const uint8_t* root, size_t availableBytes) {
    if (availableBytes < 4) {
        ctx.addIssue(IssueCode::InodeForkOutOfBounds, Severity::Error,
                     "inline BMAP root header is truncated in " +
                         inodeLabel(owner, fork));
        return;
    }

    // The inode-embedded BMDr root is a reduced header: bb_level @0 and
    // bb_numrecs @2 (no magic/sibling fields), followed by compact arrays.
    const uint16_t level = beLoad16(root + 0);
    const uint16_t numrecs = beLoad16(root + 2);
    const size_t needed = 4 + static_cast<size_t>(numrecs) * 16;

    if (level > XFS_MAX_BTREE_LEVEL) {
        ctx.addIssue(IssueCode::BtreeLevelBad, Severity::Error,
                     "inline BMAP root level " + std::to_string(level) +
                         " exceeds bound for " + inodeLabel(owner, fork),
                     static_cast<uint64_t>(root - ctx.data), owner.agno,
                     UINT32_MAX,
                     (static_cast<uint64_t>(owner.agno) << 32) |
                         owner.agino);
    }
    if (needed > availableBytes) {
        ctx.addIssue(IssueCode::InodeExtentCountTooLarge, Severity::Error,
                     "inline BMAP root with " + std::to_string(numrecs) +
                         " records does not fit the fork area in " +
                         inodeLabel(owner, fork));
        return;
    }

    if (level == 0) {
        validateExtentArray(ctx, owner, fork, root + 4, numrecs,
                            availableBytes - 4);
        return;
    }

    const uint8_t* keys = root + 4;
    const uint8_t* pointers = keys + static_cast<size_t>(numrecs) * 8;
    uint64_t previousKey = 0;
    bool havePrevious = false;
    for (uint16_t i = 0; i < numrecs; ++i) {
        const uint64_t key = beLoad64(keys + static_cast<size_t>(i) * 8);
        if (key > BMBT_STARTOFF_MAX) {
            ctx.addIssue(IssueCode::BtreeKeyOutOfRange, Severity::Error,
                         "inline BMAP key startoff " +
                             std::to_string(key) +
                             " exceeds 54 bits in " +
                             inodeLabel(owner, fork));
        }
        if (havePrevious && key <= previousKey) {
            ctx.addIssue(IssueCode::BtreeKeyOutOfRange, Severity::Error,
                         "inline BMAP keys are not strictly increasing in " +
                             inodeLabel(owner, fork));
        }
        previousKey = key;
        havePrevious = true;
    }

    for (uint16_t i = 0; i < numrecs; ++i) {
        const uint64_t childFsb =
            beLoad64(pointers + static_cast<size_t>(i) * 8);
        walkBmapBlock(ctx, owner, fork, childFsb,
                      static_cast<uint16_t>(level - 1));
    }
}

bool slotIsAllZero(const uint8_t* slot, size_t length) {
    for (size_t i = 0; i < length; ++i) {
        if (slot[i] != 0) return false;
    }
    return true;
}

} // namespace

void scanInodeSlot(ScanContext& ctx, uint32_t agno, uint32_t agino) {
    const Geometry& geo = ctx.geo;
    const InodeRef owner{agno, agino};
    const uint64_t ownerKey =
        (static_cast<uint64_t>(agno) << 32) | agino;
    const uint64_t slotByte =
        geo.agBaseBytes(agno) + static_cast<uint64_t>(agino) * geo.inodeSize;

    if (!rangeFits(ctx.size, static_cast<size_t>(slotByte), geo.inodeSize)) {
        ctx.addIssue(IssueCode::InodeLocationBad, Severity::Error,
                     "inode ag" + std::to_string(agno) + ":ino" +
                         std::to_string(agino) +
                         " slot is outside the image",
                     slotByte, agno, UINT32_MAX, ownerKey);
        return;
    }

    uint8_t* slot = const_cast<uint8_t*>(ctx.data + slotByte);
    const uint16_t magic = beLoad16(slot + DINODE_OFF_MAGIC);
    if (magic != XFS_DINODE_MAGIC) {
        // Unused inode slots are zero-filled by mkfs; ignore them silently.
        if (!slotIsAllZero(slot, geo.inodeSize)) {
            ctx.addIssue(IssueCode::InodeMagicBad, Severity::Error,
                         "bad inode magic 0x" +
                             [] (uint16_t m) {
                                 char h[8];
                                 std::snprintf(h, sizeof(h), "%04X", m);
                                 return std::string(h);
                             }(magic) +
                             " at ag" + std::to_string(agno) + ":ino" +
                             std::to_string(agino),
                         slotByte, agno, agino, ownerKey);
        }
        return;
    }

    ++ctx.inodesParsed;

    const uint8_t version = slot[DINODE_OFF_VERSION];
    const uint8_t format = slot[DINODE_OFF_FORMAT];
    const uint32_t nextents = beLoad32(slot + DINODE_OFF_NEXTENTS);
    const uint16_t anextents = beLoad16(slot + DINODE_OFF_ANEXTENTS);
    const uint8_t forkoff = slot[DINODE_OFF_FORKOFF];
    const uint8_t aformat = slot[DINODE_OFF_AFORMAT];

    if (version != XFS_DINODE_VERSION_3) {
        ctx.addIssue(IssueCode::InodeVersionBad, Severity::Error,
                     "inode ag" + std::to_string(agno) + ":ino" +
                         std::to_string(agino) + " di_version=" +
                         std::to_string(version) +
                         ", expected v3 on a CRC-enabled XFS v5 image",
                     slotByte + DINODE_OFF_VERSION, agno, agino, ownerKey);
    }

    if (ctx.options.verifyCrc) {
        if (!crc32cVerifyBe(slot, geo.inodeSize, DINODE_OFF_CRC)) {
            ctx.addIssue(IssueCode::InodeCrcMismatch, Severity::Error,
                         "inode CRC-32C mismatch at ag" +
                             std::to_string(agno) + ":ino" +
                             std::to_string(agino),
                         slotByte + DINODE_OFF_CRC, agno, agino, ownerKey);
        }
    }

    if (format > XFS_DINODE_FMT_UUID) {
        ctx.addIssue(IssueCode::InodeFormatBad, Severity::Error,
                     "inode ag" + std::to_string(agno) + ":ino" +
                         std::to_string(agino) + " has unknown di_format=" +
                         std::to_string(format),
                     slotByte + DINODE_OFF_FORMAT, agno, agino, ownerKey);
        return;
    }

    if (geo.inodeSize < DINODE_CORE_SIZE) {
        ctx.addIssue(IssueCode::InodeForkOutOfBounds, Severity::Error,
                     "sb_inodesize " + std::to_string(geo.inodeSize) +
                         " is smaller than the v3 inode core",
                     slotByte, agno, agino, ownerKey);
        return;
    }

    const size_t literalSize = geo.inodeSize - DINODE_CORE_SIZE;
    const bool hasAttrFork = (forkoff != 0);
    const size_t attrLitStart = static_cast<size_t>(forkoff) * 8u;

    if (hasAttrFork && attrLitStart > literalSize) {
        ctx.addIssue(IssueCode::InodeForkOutOfBounds, Severity::Error,
                     "di_forkoff=" + std::to_string(forkoff) +
                         " places the attribute fork at literal offset " +
                         std::to_string(attrLitStart) +
                         " beyond the inode literal area size " +
                         std::to_string(literalSize) + " in " +
                         inodeLabel(owner, 0),
                     slotByte + DINODE_OFF_FORKOFF, agno, agino, ownerKey);
    }

    if (!hasAttrFork && (anextents != 0 ||
                         aformat == XFS_DINODE_FMT_EXTENTS ||
                         aformat == XFS_DINODE_FMT_BTREE)) {
        ctx.addIssue(IssueCode::InodeForkOutOfBounds, Severity::Error,
                     "inode " + inodeLabel(owner, 1) +
                         " declares attribute fork data but di_forkoff=0",
                     slotByte + DINODE_OFF_FORKOFF, agno, agino, ownerKey);
    }

    // Data fork region inside the literal area: up to the attribute fork
    // boundary when an attr fork is present, otherwise the whole literal.
    const size_t dataRegion =
        hasAttrFork && attrLitStart <= literalSize ? attrLitStart
                                                    : literalSize;

    if (format == XFS_DINODE_FMT_EXTENTS) {
        const uint64_t dataBytes =
            static_cast<uint64_t>(nextents) * BMBT_REC_SIZE;
        if (dataBytes > literalSize) {
            ctx.addIssue(IssueCode::InodeExtentCountTooLarge,
                         Severity::Error,
                         "di_nextents=" + std::to_string(nextents) +
                             " requires " + std::to_string(dataBytes) +
                             " bytes but the inode literal area is only " +
                             std::to_string(literalSize) + " bytes in " +
                             inodeLabel(owner, 0),
                         slotByte + DINODE_OFF_NEXTENTS, agno, agino,
                         ownerKey);
        } else if (hasAttrFork && dataBytes > attrLitStart) {
            ctx.addIssue(IssueCode::InodeForkOverlap, Severity::Error,
                         "data fork extent array (" +
                             std::to_string(nextents) + " records, " +
                             std::to_string(dataBytes) + " bytes) overlaps "
                             "the attribute fork starting at literal offset " +
                             std::to_string(attrLitStart) + " (di_forkoff=" +
                             std::to_string(forkoff) + ") in " +
                             inodeLabel(owner, 0),
                         slotByte + DINODE_OFF_FORKOFF, agno, agino,
                         ownerKey);
        }

        (void)dataRegion;
        // The explicit fork-overlap check above owns the attr boundary
        // violation; the array bounds check inside validateExtentArray uses
        // the whole literal area so every record is still decoded.
        validateExtentArray(ctx, owner, 0, slot + DINODE_CORE_SIZE,
                            nextents, literalSize);
    } else if (format == XFS_DINODE_FMT_BTREE) {
        const uint8_t* bmdr = slot + DINODE_CORE_SIZE;
        if (dataRegion >= 4) {
            const uint16_t rootRecs = beLoad16(bmdr + 2);
            const size_t rootBytes =
                4 + static_cast<size_t>(rootRecs) * 16;
            if (rootBytes > literalSize) {
                ctx.addIssue(IssueCode::InodeExtentCountTooLarge,
                             Severity::Error,
                             "inline BMAP root exceeds the inode literal "
                             "area in " + inodeLabel(owner, 0),
                             slotByte + DINODE_CORE_SIZE, agno, agino,
                             ownerKey);
            } else if (hasAttrFork && rootBytes > attrLitStart) {
                ctx.addIssue(IssueCode::InodeForkOverlap, Severity::Error,
                             "inline BMAP root overlaps the attribute fork "
                             "boundary (di_forkoff=" +
                             std::to_string(forkoff) + ") in " +
                             inodeLabel(owner, 0),
                             slotByte + DINODE_OFF_FORKOFF, agno, agino,
                             ownerKey);
            }
            parseInlineBmdr(ctx, owner, 0, bmdr, dataRegion);
        }
    }

    // Attribute fork (inline extent list or inline btree root).
    if (hasAttrFork && attrLitStart < literalSize) {
        const uint8_t* attrBase =
            slot + DINODE_CORE_SIZE + attrLitStart;
        const size_t attrAvailable = literalSize - attrLitStart;
        if (aformat == XFS_DINODE_FMT_EXTENTS && anextents != 0) {
            const uint64_t attrBytes =
                static_cast<uint64_t>(anextents) * BMBT_REC_SIZE;
            if (attrBytes > attrAvailable) {
                ctx.addIssue(IssueCode::InodeForkOutOfBounds,
                             Severity::Error,
                             "attribute fork extent array overruns the "
                             "inode slot in " + inodeLabel(owner, 1),
                             slotByte + DINODE_OFF_FORKOFF, agno, agino,
                             ownerKey);
            }
            (void)attrBytes;
            validateExtentArray(ctx, owner, 1, attrBase, anextents,
                                attrAvailable);
        } else if (aformat == XFS_DINODE_FMT_BTREE) {
            parseInlineBmdr(ctx, owner, 1, attrBase, attrAvailable);
        }
    }
}

} // namespace xfsguard
