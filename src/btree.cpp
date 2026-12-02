// SPDX-License-Identifier: MIT

#include "xfsguard_internal.hpp"

#include <algorithm>
#include <cstdio>
#include <utility>
#include <vector>

namespace xfsguard {

namespace {

bool siblingIsNull(BtreeKind kind, uint64_t value) {
    if (kind == BtreeKind::Bmap) {
        return value == 0 || value == XFS_NULL_FSBLOCK;
    }
    return value == 0 || static_cast<uint32_t>(value) == XFS_NULL_AGBLOCK;
}

bool isInobtMagic(uint32_t magic) {
    return magic == XFS_IBT_MAGIC || magic == XFS_IBT_CRC_MAGIC;
}

bool isBmapMagic(uint32_t magic) {
    return magic == XFS_BMAP_MAGIC || magic == XFS_BMAP_CRC_MAGIC;
}

bool isAllocBnoMagic(uint32_t magic) {
    return magic == XFS_ABTB_MAGIC || magic == XFS_ABTB_CRC_MAGIC;
}

bool isAllocCntMagic(uint32_t magic) {
    return magic == XFS_ABTC_MAGIC || magic == XFS_ABTC_CRC_MAGIC;
}

} // namespace

bool readBtreeHeader(ScanContext& ctx, BtreeKind kind, uint32_t agnoHint,
                     uint64_t addr, BtreeHeader& header) {
    const Geometry& geo = ctx.geo;

    uint32_t agno = 0;
    uint32_t agbno = 0;
    uint64_t absOffset = 0;
    bool longHeader = false;

    if (kind == BtreeKind::Bmap) {
        geo.splitFsb(addr, agno, agbno);
        absOffset = geo.agBlockBytes(agno, agbno);
        longHeader = true;
    } else {
        agno = agnoHint;
        agbno = static_cast<uint32_t>(addr);
        absOffset = geo.agBlockBytes(agno, agbno);
        longHeader = false;
    }

    header = BtreeHeader{};
    header.agno = agno;
    header.agbno = agbno;
    header.absOffset = absOffset;
    header.linearAddr =
        (kind == BtreeKind::Bmap) ? addr : static_cast<uint64_t>(agbno);
    header.longHeader = longHeader;

    if (!ctx.blockAvailable(absOffset)) {
        ctx.addIssue(IssueCode::BtreeBlockTruncated, Severity::Error,
                     "btree block at image offset " +
                         std::to_string(absOffset) + " (" +
                         (kind == BtreeKind::Bmap ? "fsb " : "agbno ") +
                         std::to_string(addr) + ") is outside the image",
                     absOffset, agno, agbno);
        return false;
    }

    const uint8_t* block = ctx.data + absOffset;
    const uint32_t magic = beLoad32(block + BTREE_OFF_MAGIC);
    header.magic = magic;

    bool magicOk = false;
    if (kind == BtreeKind::Inobt) {
        magicOk = isInobtMagic(magic);
    } else if (kind == BtreeKind::Bmap) {
        magicOk = isBmapMagic(magic);
    } else if (kind == BtreeKind::AllocBno) {
        magicOk = isAllocBnoMagic(magic);
    } else {
        magicOk = isAllocCntMagic(magic);
    }

    if (!magicOk) {
        char hex[16];
        std::snprintf(hex, sizeof(hex), "%08X", magic);
        ctx.addIssue(IssueCode::BtreeMagicBad, Severity::Error,
                     std::string("unexpected btree magic 0x") + hex +
                         " at block ag" + std::to_string(agno) + ":b" +
                         std::to_string(agbno),
                     absOffset, agno, agbno);
        return false;
    }

    header.crcMagic = (magic == XFS_IBT_CRC_MAGIC ||
                       magic == XFS_BMAP_CRC_MAGIC ||
                       magic == XFS_ABTB_CRC_MAGIC ||
                       magic == XFS_ABTC_CRC_MAGIC);
    header.headerLen =
        longHeader
            ? (header.crcMagic ? BTREE_LONG_CRC_HDR_LEN : BTREE_LONG_HDR_LEN)
            : (header.crcMagic ? BTREE_SHORT_CRC_HDR_LEN
                               : BTREE_SHORT_HDR_LEN);
    header.crcOffset = longHeader ? BTREE_LONG_CRC_OFF_CRC
                                   : BTREE_SHORT_CRC_OFF_CRC;

    header.level = beLoad16(block + BTREE_OFF_LEVEL);
    header.numrecs = beLoad16(block + BTREE_OFF_NUMRECS);

    if (longHeader) {
        header.leftSib = beLoad64(block + BTREE_LONG_OFF_LEFTSIB);
        header.rightSib = beLoad64(block + BTREE_LONG_OFF_RIGHTSIB);
    } else {
        header.leftSib = beLoad32(block + BTREE_SHORT_OFF_LEFTSIB);
        header.rightSib = beLoad32(block + BTREE_SHORT_OFF_RIGHTSIB);
    }

    if (header.headerLen > geo.blockSize) {
        ctx.addIssue(IssueCode::BtreeNumrecsBad, Severity::Error,
                     "btree header length exceeds block size", absOffset,
                     agno, agbno);
        return false;
    }

    if (ctx.options.verifyCrc && header.crcMagic) {
        if (!crc32cVerifyBe(block, geo.blockSize, header.crcOffset)) {
            ctx.addIssue(IssueCode::BtreeCrcMismatch, Severity::Error,
                         "btree block CRC-32C mismatch at ag" +
                             std::to_string(agno) + ":b" +
                             std::to_string(agbno),
                         absOffset + header.crcOffset, agno, agbno);
        }
    }

    return true;
}

void checkSiblingChain(ScanContext& ctx, BtreeKind kind,
                       const BtreeHeader& header) {
    // One-hop back-link check for the left sibling.
    if (!siblingIsNull(kind, header.leftSib)) {
        BtreeHeader left;
        const bool ok =
            kind == BtreeKind::Bmap
                ? readBtreeHeader(ctx, kind, 0, header.leftSib, left)
                : readBtreeHeader(ctx, kind, header.agno, header.leftSib, left);
        if (ok && left.rightSib != header.linearAddr) {
            ctx.addIssue(IssueCode::BtreeSiblingMismatch, Severity::Error,
                         "left sibling back-pointer mismatch at ag" +
                             std::to_string(header.agno) + ":b" +
                             std::to_string(header.agbno),
                         header.absOffset, header.agno, header.agbno);
        }
    }

    // Follow the right-sibling chain with a visited set: bidirectional
    // consistency alone cannot rule out a closed ring.
    std::unordered_set<uint64_t> seen;
    BtreeHeader current = header;
    seen.insert(current.linearAddr);

    size_t steps = 0;
    while (!siblingIsNull(kind, current.rightSib)) {
        const uint64_t nextAddress = current.rightSib;
        if (seen.find(nextAddress) != seen.end()) {
            ctx.addIssue(IssueCode::BtreeSiblingCycle, Severity::Error,
                         "sibling pointer chain forms a cycle near ag" +
                             std::to_string(header.agno) + ":b" +
                             std::to_string(header.agbno) +
                             " (address " + std::to_string(nextAddress) +
                             " revisited)",
                         header.absOffset, header.agno, header.agbno);
            return;
        }
        if (++steps > ctx.options.maxBtreeBlocks) {
            ctx.addIssue(IssueCode::BtreeTraversalLimit, Severity::Error,
                         "sibling chain exceeds traversal bound",
                         header.absOffset, header.agno, header.agbno);
            return;
        }

        BtreeHeader next;
        const bool ok =
            kind == BtreeKind::Bmap
                ? readBtreeHeader(ctx, kind, 0, nextAddress, next)
                : readBtreeHeader(ctx, kind, header.agno, nextAddress, next);
        if (!ok) {
            ctx.addIssue(IssueCode::BtreeSiblingMismatch, Severity::Error,
                         "right sibling block is unreadable at address " +
                             std::to_string(nextAddress),
                         header.absOffset, header.agno, header.agbno);
            return;
        }
        if (next.leftSib != current.linearAddr) {
            ctx.addIssue(IssueCode::BtreeSiblingMismatch, Severity::Error,
                         "right sibling's left back-pointer does not point "
                         "back to the current block at ag" +
                             std::to_string(header.agno) + ":b" +
                             std::to_string(header.agbno),
                         next.absOffset, next.agno, next.agbno);
        }
        seen.insert(nextAddress);
        current = next;
    }
}

namespace {

void processInobtLeaf(ScanContext& ctx, uint32_t agno,
                      const BtreeHeader& header) {
    const Geometry& geo = ctx.geo;
    const size_t recordBase = header.absOffset + header.headerLen;
    const size_t available = geo.blockSize - header.headerLen;

    if (static_cast<size_t>(header.numrecs) * INOBT_REC_SIZE > available) {
        ctx.addIssue(IssueCode::BtreeNumrecsBad, Severity::Error,
                     "INOBT leaf numrecs " +
                         std::to_string(header.numrecs) +
                         " does not fit in block",
                     header.absOffset, agno, header.agbno);
        return;
    }

    const uint8_t* records = ctx.data + recordBase;
    uint32_t previousStartino = 0;
    bool havePrevious = false;

    for (uint16_t i = 0; i < header.numrecs; ++i) {
        const uint8_t* rec =
            records + static_cast<size_t>(i) * INOBT_REC_SIZE;
        const uint32_t startino = beLoad32(rec + INOBT_REC_OFF_STARTINO);
        const uint16_t holemask = beLoad16(rec + INOBT_REC_OFF_HOLEMASK);

        ++ctx.inobtRecords;

        if (startino % XFS_INOBT_CHUNK_ALIGN != 0 ||
            static_cast<uint64_t>(startino) >= geo.inodesPerAg()) {
            ctx.addIssue(IssueCode::BtreeKeyOutOfRange, Severity::Error,
                         "INOBT record ir_startino " +
                             std::to_string(startino) +
                             " is not a 64-inode chunk start inside AG " +
                             std::to_string(agno),
                         recordBase + i * INOBT_REC_SIZE, agno,
                         header.agbno);
        }
        if (havePrevious && startino <= previousStartino) {
            ctx.addIssue(IssueCode::BtreeKeyOutOfRange, Severity::Error,
                         "INOBT leaf keys are not strictly increasing",
                         recordBase + i * INOBT_REC_SIZE, agno,
                         header.agbno);
        }
        previousStartino = startino;
        havePrevious = true;

        const uint64_t chunkByte =
            static_cast<uint64_t>(startino) * geo.inodeSize;
        const uint32_t firstBlock =
            static_cast<uint32_t>(chunkByte / geo.blockSize);
        const uint32_t chunkBlocks = static_cast<uint32_t>(
            (static_cast<uint64_t>(XFS_INODES_PER_CHUNK) * geo.inodeSize +
             geo.blockSize - 1) /
            geo.blockSize);
        for (uint32_t b = 0; b < chunkBlocks; ++b) {
            ctx.addMetadataBlock(agno, firstBlock + b);
        }

        for (uint32_t slot = 0; slot < XFS_INODES_PER_CHUNK; ++slot) {
            const uint32_t group = slot / 4;
            if ((holemask >> group) & 1u) {
                continue;
            }
            const uint32_t agino = startino + slot;
            if (static_cast<uint64_t>(agino) >= geo.inodesPerAg()) {
                ctx.addIssue(IssueCode::BtreeKeyOutOfRange, Severity::Error,
                             "INOBT chunk slot agino " +
                                 std::to_string(agino) +
                                 " exceeds AG inode capacity",
                             header.absOffset, agno, header.agbno);
                break;
            }
            scanInodeSlot(ctx, agno, agino);
        }
    }
}

void processInobtNode(
    ScanContext& ctx, uint32_t agno, const BtreeHeader& header,
    std::vector<std::pair<uint32_t, uint16_t>>& stack) {
    const Geometry& geo = ctx.geo;
    constexpr uint32_t kKeySize = 4;
    constexpr uint32_t kPtrSize = 4;

    const uint32_t maxRecs =
        (geo.blockSize - header.headerLen) / (kKeySize + kPtrSize);
    const size_t keyBase = header.absOffset + header.headerLen;
    const size_t ptrBase =
        keyBase + static_cast<size_t>(maxRecs) * kKeySize;

    if (ptrBase + static_cast<size_t>(header.numrecs) * kPtrSize >
        header.absOffset + geo.blockSize) {
        ctx.addIssue(IssueCode::BtreeNumrecsBad, Severity::Error,
                     "INOBT node pointer array overruns the block",
                     header.absOffset, agno, header.agbno);
        return;
    }

    uint32_t previousKey = 0;
    bool havePrevious = false;
    for (uint16_t i = 0; i < header.numrecs; ++i) {
        const uint32_t key = beLoad32(ctx.data + keyBase + i * kKeySize);
        if (static_cast<uint64_t>(key) >= geo.inodesPerAg()) {
            ctx.addIssue(IssueCode::BtreeKeyOutOfRange, Severity::Error,
                         "INOBT node key " + std::to_string(key) +
                             " outside AG " + std::to_string(agno),
                         keyBase + i * kKeySize, agno, header.agbno);
        }
        if (havePrevious && key <= previousKey) {
            ctx.addIssue(IssueCode::BtreeKeyOutOfRange, Severity::Error,
                         "INOBT node keys are not strictly increasing",
                         keyBase + i * kKeySize, agno, header.agbno);
        }
        previousKey = key;
        havePrevious = true;
    }

    for (uint16_t i = 0; i < header.numrecs; ++i) {
        const uint32_t child =
            beLoad32(ctx.data + ptrBase + i * kPtrSize);
        if (child >= geo.agBlocks ||
            !ctx.blockAvailable(geo.agBlockBytes(agno, child))) {
            ctx.addIssue(IssueCode::BtreeChildOutOfRange, Severity::Error,
                         "INOBT child block agbno " +
                             std::to_string(child) +
                             " outside AG " + std::to_string(agno),
                         ptrBase + i * kPtrSize, agno, child);
            continue;
        }
        stack.emplace_back(child,
                           static_cast<uint16_t>(header.level - 1));
    }
}

} // namespace

void walkInobtTree(ScanContext& ctx, uint32_t agno, uint32_t rootAgbno,
                   uint32_t storedLevel) {
    std::vector<std::pair<uint32_t, uint16_t>> stack;
    std::unordered_set<uint32_t> seenInAg;
    stack.emplace_back(rootAgbno, UINT16_MAX);
    bool rootChecked = false;

    while (!stack.empty()) {
        const auto [agbno, expectedLevel] = stack.back();
        stack.pop_back();

        if (seenInAg.find(agbno) != seenInAg.end()) continue;
        seenInAg.insert(agbno);

        const uint64_t globalKey = ctx.geo.fsbLinear(agno, agbno);
        if (ctx.visitedBlocks.find(globalKey) != ctx.visitedBlocks.end()) {
            continue;
        }

        BtreeHeader header;
        if (!readBtreeHeader(ctx, BtreeKind::Inobt, agno, agbno, header)) {
            continue;
        }
        if (ctx.btreeBlocksVisited >= ctx.options.maxBtreeBlocks) {
            ctx.addIssue(IssueCode::BtreeTraversalLimit, Severity::Error,
                         "INOBT walk exceeded maxBtreeBlocks",
                         header.absOffset, agno, agbno);
            return;
        }
        ctx.btreeBlocksVisited++;
        ctx.visitedBlocks.insert(globalKey);
        ctx.addMetadataBlock(agno, agbno);

        checkSiblingChain(ctx, BtreeKind::Inobt, header);

        if (header.level > XFS_MAX_BTREE_LEVEL) {
            ctx.addIssue(IssueCode::BtreeLevelBad, Severity::Error,
                         "INOBT block level " +
                             std::to_string(header.level) +
                             " exceeds bound " +
                             std::to_string(XFS_MAX_BTREE_LEVEL),
                         header.absOffset + BTREE_OFF_LEVEL, agno, agbno);
        }
        if (!rootChecked) {
            rootChecked = true;
            if (storedLevel != 0 &&
                static_cast<uint32_t>(header.level) + 1 != storedLevel) {
                ctx.addIssue(IssueCode::AgRootBad, Severity::Error,
                             "AGI agi_level (" +
                                 std::to_string(storedLevel) +
                                 ") does not match INOBT root bb_level+1 (" +
                                 std::to_string(header.level + 1) + ")",
                             header.absOffset, agno, agbno);
            }
        } else if (expectedLevel != UINT16_MAX &&
                   header.level != expectedLevel) {
            ctx.addIssue(IssueCode::BtreeLevelBad, Severity::Error,
                         "INOBT level did not decrement by one: parent "
                         "expected level " +
                             std::to_string(expectedLevel) + ", block has " +
                             std::to_string(header.level),
                         header.absOffset + BTREE_OFF_LEVEL, agno, agbno);
        }

        if (header.level == 0) {
            processInobtLeaf(ctx, agno, header);
        } else {
            processInobtNode(ctx, agno, header, stack);
        }
    }
}

void walkBmapBlock(ScanContext& ctx, const InodeRef& owner, uint8_t fork,
                   uint64_t fsb, uint16_t expectedLevel) {
    const Geometry& geo = ctx.geo;

    uint32_t agno = 0;
    uint32_t agbno = 0;
    geo.splitFsb(fsb, agno, agbno);

    if (agno >= geo.agCount || agbno >= geo.agBlocks ||
        !ctx.blockAvailable(geo.agBlockBytes(agno, agbno))) {
        ctx.addIssue(IssueCode::BtreeChildOutOfRange, Severity::Error,
                     "BMAP child block fsb " + std::to_string(fsb) +
                         " decomposes outside the AG geometry",
                     0, agno, agbno);
        return;
    }
    if (ctx.visitedBlocks.find(fsb) != ctx.visitedBlocks.end()) {
        return;
    }

    BtreeHeader header;
    if (!readBtreeHeader(ctx, BtreeKind::Bmap, 0, fsb, header)) {
        return;
    }
    if (ctx.btreeBlocksVisited >= ctx.options.maxBtreeBlocks) {
        ctx.addIssue(IssueCode::BtreeTraversalLimit, Severity::Error,
                     "BMAP walk exceeded maxBtreeBlocks for " +
                         inodeLabel(owner, fork));
        return;
    }
    ctx.btreeBlocksVisited++;
    ctx.visitedBlocks.insert(fsb);
    ctx.addMetadataBlock(agno, agbno);

    checkSiblingChain(ctx, BtreeKind::Bmap, header);

    if (header.level > XFS_MAX_BTREE_LEVEL) {
        ctx.addIssue(IssueCode::BtreeLevelBad, Severity::Error,
                     "BMAP block level " + std::to_string(header.level) +
                         " exceeds bound",
                     header.absOffset + BTREE_OFF_LEVEL, agno, agbno);
    }
    if (header.level != expectedLevel) {
        ctx.addIssue(IssueCode::BtreeLevelBad, Severity::Error,
                     "BMAP level did not decrement to expected " +
                         std::to_string(expectedLevel) +
                         " (block level " + std::to_string(header.level) +
                         ") for " + inodeLabel(owner, fork),
                     header.absOffset + BTREE_OFF_LEVEL, agno, agbno);
    }

    if (header.level == 0) {
        const size_t recordBase = header.absOffset + header.headerLen;
        const size_t available = geo.blockSize - header.headerLen;
        if (static_cast<size_t>(header.numrecs) * BMBT_REC_SIZE >
            available) {
            ctx.addIssue(IssueCode::BtreeNumrecsBad, Severity::Error,
                         "BMAP leaf numrecs " +
                             std::to_string(header.numrecs) +
                             " does not fit in block",
                         header.absOffset, agno, agbno);
            return;
        }
        validateExtentArray(ctx, owner, fork, ctx.data + recordBase,
                            header.numrecs, available);
        return;
    }

    constexpr uint32_t kKeySize = 8;
    constexpr uint32_t kPtrSize = 8;
    const uint32_t maxRecs =
        (geo.blockSize - header.headerLen) / (kKeySize + kPtrSize);
    const size_t keyBase = header.absOffset + header.headerLen;
    const size_t ptrBase =
        keyBase + static_cast<size_t>(maxRecs) * kKeySize;

    if (ptrBase + static_cast<size_t>(header.numrecs) * kPtrSize >
        header.absOffset + geo.blockSize) {
        ctx.addIssue(IssueCode::BtreeNumrecsBad, Severity::Error,
                     "BMAP node pointer array overruns the block",
                     header.absOffset, agno, agbno);
        return;
    }

    uint64_t previousKey = 0;
    bool havePrevious = false;
    for (uint16_t i = 0; i < header.numrecs; ++i) {
        const uint64_t key = beLoad64(ctx.data + keyBase + i * kKeySize);
        if (key > BMBT_STARTOFF_MAX) {
            ctx.addIssue(IssueCode::BtreeKeyOutOfRange, Severity::Error,
                         "BMAP node key startoff " + std::to_string(key) +
                             " exceeds the 54-bit logical offset field",
                         keyBase + i * kKeySize, agno, agbno);
        }
        if (havePrevious && key <= previousKey) {
            ctx.addIssue(IssueCode::BtreeKeyOutOfRange, Severity::Error,
                         "BMAP node keys are not strictly increasing",
                         keyBase + i * kKeySize, agno, agbno);
        }
        previousKey = key;
        havePrevious = true;
    }

    for (uint16_t i = 0; i < header.numrecs; ++i) {
        const uint64_t childFsb =
            beLoad64(ctx.data + ptrBase + i * kPtrSize);
        walkBmapBlock(ctx, owner, fork, childFsb,
                      static_cast<uint16_t>(header.level - 1));
    }
}

} // namespace xfsguard
