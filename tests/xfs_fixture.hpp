// SPDX-License-Identifier: MIT
//
// xfs_fixture.hpp - Deterministic synthetic XFS v5 image builder used by the
// unit tests and the xfsguard_mksample tool.  Every structure is written
// with the same big-endian offsets and CRC-32C rules as xfsguard itself,
// so the "valid image" fixture is internally a well-formed XFS v5 image.

#pragma once

#include "xfsguard/crc32c.hpp"
#include "xfsguard/endian.hpp"
#include "xfsguard/extent.hpp"
#include "xfsguard/format.hpp"

#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace xfsguard_test {

using namespace xfsguard;

constexpr uint32_t kBlockSize = 4096;
constexpr uint32_t kInodeSize = 512;
constexpr uint32_t kInopblock = 8;
constexpr uint32_t kAgBlocks = 64;
constexpr uint32_t kAgCount = 2;
constexpr size_t kImageSize =
    static_cast<size_t>(kAgCount) * kAgBlocks * kBlockSize; // 512 KiB

inline size_t blockOffset(uint32_t agno, uint32_t agbno) {
    return (static_cast<size_t>(agno) * kAgBlocks + agbno) * kBlockSize;
}

inline size_t inodeSlotOffset(uint32_t agno, uint32_t agino) {
    return blockOffset(agno, 0) + static_cast<size_t>(agino) * kInodeSize;
}

struct Image {
    std::vector<uint8_t> data;

    Image() : data(kImageSize, 0) {}

    uint8_t* block(uint32_t agno, uint32_t agbno) {
        return data.data() + blockOffset(agno, agbno);
    }

    void w8(size_t offset, uint8_t value) { data[offset] = value; }
    void w16(size_t offset, uint16_t value) {
        beStore16(data.data() + offset, value);
    }
    void w32(size_t offset, uint32_t value) {
        beStore32(data.data() + offset, value);
    }
    void w64(size_t offset, uint64_t value) {
        beStore64(data.data() + offset, value);
    }

    void stampCrc(size_t blockOff, size_t length, size_t crcOffset) {
        uint8_t* block = data.data() + blockOff;
        beStore32(block + crcOffset, 0);
        const uint32_t crc =
            crc32cZeroedField(block, length, crcOffset);
        beStore32(block + crcOffset, crc);
    }

    void stampBlockCrc(uint32_t agno, uint32_t agbno, size_t crcOffset) {
        stampCrc(blockOffset(agno, agbno), kBlockSize, crcOffset);
    }

    void stampInodeCrc(uint32_t agno, uint32_t agino) {
        uint8_t* slot = data.data() + inodeSlotOffset(agno, agino);
        beStore32(slot + DINODE_OFF_CRC, 0);
        const uint32_t crc =
            crc32cZeroedField(slot, kInodeSize, DINODE_OFF_CRC);
        beStore32(slot + DINODE_OFF_CRC, crc);
    }
};

inline void writeSuperblock(Image& image) {
    image.w32(SB_OFF_MAGIC, XFS_SB_MAGIC);
    image.w32(SB_OFF_BLOCKSIZE, kBlockSize);
    image.w64(0x08, static_cast<uint64_t>(kAgCount) * kAgBlocks); // dblocks
    image.w64(0x10, 0); // rblocks
    image.w64(0x18, 0); // rextents
    // sb_uuid @0x20 left zero
    image.w64(SB_OFF_ROOTINO, 128);
    image.w32(0x48, 1); // sb_rextsize
    image.w32(SB_OFF_AGBLOCKS, kAgBlocks);
    image.w32(SB_OFF_AGCOUNT, kAgCount);
    image.w32(SB_OFF_IMAX_PCT, 25);
    image.w32(SB_OFF_FEATURES2, XFS_SB_VERSION2_CRCBIT);
    image.w32(SB_OFF_BAD_FEATURES2, XFS_SB_VERSION2_CRCBIT);
    image.w16(SB_OFF_VERSIONNUM, XFS_SB_VERSION_5);
    image.w16(SB_OFF_INODESIZE, kInodeSize);
    image.w16(SB_OFF_INOPBLOCK, kInopblock);
    image.w8(0x9C, 12); // sb_dirblklog (log2(4096))
    image.w8(0x9D, 9);  // sb_logsectlog (log2(512))
    image.w8(0x9F, 2);  // sb_logvers
    const char name[] = "/xfsguard";
    for (size_t i = 0; i < sizeof(name) - 1 && 0xB2 + i < SB_SECTOR_SIZE;
         ++i) {
        image.w8(0xB2 + i, static_cast<uint8_t>(name[i]));
    }
    image.stampCrc(0, SB_SECTOR_SIZE, SB_OFF_CRC);
}

inline void writeAgf(Image& image, uint32_t agno, uint32_t bnoRoot,
                     uint32_t cntRoot) {
    uint8_t* agf = image.block(agno, AG_BLOCK_AGF);
    beStore32(agf + AGF_OFF_MAGIC, XFS_AGF_MAGIC);
    beStore32(agf + AGF_OFF_VERSION, XFS_AGF_VERSION);
    beStore32(agf + AGF_OFF_SEQNO, agno);
    beStore32(agf + AGF_OFF_LENGTH, kAgBlocks);
    beStore32(agf + AGF_OFF_BNO_ROOT, bnoRoot);
    beStore32(agf + AGF_OFF_CNT_ROOT, cntRoot);
    beStore32(agf + AGF_OFF_BNO_LEVEL, 1);
    beStore32(agf + AGF_OFF_CNT_LEVEL, 1);
    image.stampBlockCrc(agno, AG_BLOCK_AGF, AGF_OFF_CRC);
}

inline void writeAgi(Image& image, uint32_t agno, uint32_t inobtRoot,
                     uint32_t allocatedCount) {
    uint8_t* agi = image.block(agno, AG_BLOCK_AGI);
    beStore32(agi + AGI_OFF_MAGIC, XFS_AGI_MAGIC);
    beStore32(agi + AGI_OFF_VERSION, XFS_AGI_VERSION);
    beStore32(agi + AGI_OFF_SEQNO, agno);
    beStore32(agi + AGI_OFF_LENGTH, kAgBlocks);
    beStore32(agi + AGI_OFF_COUNT, allocatedCount);
    beStore32(agi + AGI_OFF_ROOT, inobtRoot);
    beStore32(agi + AGI_OFF_LEVEL, 1);
    beStore32(agi + AGI_OFF_FREECOUNT, 0);
    image.stampBlockCrc(agno, AG_BLOCK_AGI, AGI_OFF_CRC);
}

// Fill a v5 short-header btree block (INOBT / ABT) with null siblings and
// a valid CRC.  Record/key area starts at BTREE_SHORT_CRC_HDR_LEN (64).
inline void writeShortCrcBtreeHeader(Image& image, uint32_t agno,
                                    uint32_t agbno, uint32_t magic,
                                    uint16_t level, uint16_t numrecs,
                                    uint32_t leftSib = XFS_NULL_AGBLOCK,
                                    uint32_t rightSib = XFS_NULL_AGBLOCK,
                                    uint32_t ownerAg = 0) {
    uint8_t* block = image.block(agno, agbno);
    std::memset(block, 0, kBlockSize);
    beStore32(block + BTREE_OFF_MAGIC, magic);
    beStore16(block + BTREE_OFF_LEVEL, level);
    beStore16(block + BTREE_OFF_NUMRECS, numrecs);
    beStore32(block + BTREE_SHORT_OFF_LEFTSIB, leftSib);
    beStore32(block + BTREE_SHORT_OFF_RIGHTSIB, rightSib);
    beStore64(block + 16, static_cast<uint64_t>(agno) * kAgBlocks + agbno);
    beStore64(block + 24, 1); // bb_lsn
    beStore32(block + 48, ownerAg); // bb_owner
    image.stampBlockCrc(agno, agbno, BTREE_SHORT_CRC_OFF_CRC);
}

// Fill a v5 long-header btree block (BMAP) with null 64-bit siblings and
// a valid CRC.  Record/key area starts at BTREE_LONG_CRC_HDR_LEN (72).
inline void writeLongCrcBtreeHeader(Image& image, uint32_t agno,
                                    uint32_t agbno, uint32_t magic,
                                    uint16_t level, uint16_t numrecs,
                                    uint64_t leftSib = XFS_NULL_FSBLOCK,
                                    uint64_t rightSib = XFS_NULL_FSBLOCK) {
    uint8_t* block = image.block(agno, agbno);
    std::memset(block, 0, kBlockSize);
    beStore32(block + BTREE_OFF_MAGIC, magic);
    beStore16(block + BTREE_OFF_LEVEL, level);
    beStore16(block + BTREE_OFF_NUMRECS, numrecs);
    beStore64(block + BTREE_LONG_OFF_LEFTSIB, leftSib);
    beStore64(block + BTREE_LONG_OFF_RIGHTSIB, rightSib);
    beStore64(block + 24, static_cast<uint64_t>(agno) * kAgBlocks + agbno);
    beStore64(block + 32, 1); // bb_lsn
    image.stampBlockCrc(agno, agbno, BTREE_LONG_CRC_OFF_CRC);
}

inline void writeInobtRec(uint8_t* record, uint32_t startino,
                          uint16_t holemask = 0, uint8_t count = 64,
                          uint8_t freecount = 0) {
    beStore32(record + INOBT_REC_OFF_STARTINO, startino);
    beStore16(record + INOBT_REC_OFF_HOLEMASK, holemask);
    record[INOBT_REC_OFF_COUNT] = count;
    record[INOBT_REC_OFF_FREECOUNT] = freecount;
    beStore64(record + 8, 0); // ir_free bitmap
}

struct InodeSpec {
    uint32_t agino = 0;
    uint8_t format = XFS_DINODE_FMT_EXTENTS;
    uint16_t mode = 0x81A4; // S_IFREG | 0644
    uint64_t size = 0;
    uint8_t forkoff = 0;
    uint8_t aformat = 0;
    uint16_t anextents = 0;
    std::vector<ExtentRecord> dataExtents;
    uint16_t bmdrLevel = 1;
    std::vector<std::pair<uint64_t, uint64_t>> bmdrKeysPtrs;
    std::vector<ExtentRecord> bmdrLeafExtents;
    std::vector<ExtentRecord> attrExtents;
};

inline void writeInode(Image& image, uint32_t agno, const InodeSpec& spec) {
    uint8_t* slot = image.data.data() + inodeSlotOffset(agno, spec.agino);
    std::memset(slot, 0, kInodeSize);

    beStore16(slot + DINODE_OFF_MAGIC, XFS_DINODE_MAGIC);
    beStore16(slot + DINODE_OFF_MODE, spec.mode);
    slot[DINODE_OFF_VERSION] = XFS_DINODE_VERSION_3;
    slot[DINODE_OFF_FORMAT] = spec.format;
    beStore64(slot + DINODE_OFF_SIZE, spec.size);
    beStore32(slot + DINODE_OFF_GEN, 1);
    beStore64(slot + DINODE_OFF_CHANGECOUNT, 1);
    slot[DINODE_OFF_FORKOFF] = spec.forkoff;
    slot[DINODE_OFF_AFORMAT] = spec.aformat;
    beStore16(slot + DINODE_OFF_ANEXTENTS, spec.anextents);

    uint8_t* dataFork = slot + DINODE_CORE_SIZE;
    if (spec.format == XFS_DINODE_FMT_EXTENTS) {
        beStore32(slot + DINODE_OFF_NEXTENTS,
                  static_cast<uint32_t>(spec.dataExtents.size()));
        for (size_t i = 0; i < spec.dataExtents.size(); ++i) {
            encodeBmbtRec(dataFork + i * BMBT_REC_SIZE,
                          spec.dataExtents[i]);
        }
    } else if (spec.format == XFS_DINODE_FMT_BTREE) {
        beStore16(dataFork + 0, spec.bmdrLevel);
        if (spec.bmdrLevel == 0) {
            beStore16(dataFork + 2,
                      static_cast<uint16_t>(spec.bmdrLeafExtents.size()));
            for (size_t i = 0; i < spec.bmdrLeafExtents.size(); ++i) {
                encodeBmbtRec(dataFork + 4 + i * BMBT_REC_SIZE,
                              spec.bmdrLeafExtents[i]);
            }
        } else {
            const uint16_t n =
                static_cast<uint16_t>(spec.bmdrKeysPtrs.size());
            beStore16(dataFork + 2, n);
            for (uint16_t i = 0; i < n; ++i) {
                beStore64(dataFork + 4 + static_cast<size_t>(i) * 8,
                          spec.bmdrKeysPtrs[i].first);
            }
            for (uint16_t i = 0; i < n; ++i) {
                beStore64(dataFork + 4 + static_cast<size_t>(n) * 8 +
                              static_cast<size_t>(i) * 8,
                          spec.bmdrKeysPtrs[i].second);
            }
        }
    }

    if (spec.forkoff != 0) {
        uint8_t* attrFork =
            slot + DINODE_CORE_SIZE + static_cast<size_t>(spec.forkoff) * 8;
        if (spec.aformat == XFS_DINODE_FMT_EXTENTS) {
            for (size_t i = 0; i < spec.attrExtents.size(); ++i) {
                encodeBmbtRec(attrFork + i * BMBT_REC_SIZE,
                              spec.attrExtents[i]);
            }
        }
    }

    image.stampInodeCrc(agno, spec.agino);
}

// Build the known-good two-AG XFS v5 image used by the happy-path test.
inline Image buildValidImage() {
    Image image;

    writeSuperblock(image);

    for (uint32_t agno = 0; agno < kAgCount; ++agno) {
        writeAgf(image, agno, 4 /*bno root*/, 5 /*cnt root*/);
        writeAgi(image, agno, 6 /*inobt root*/,
                 agno == 0 ? 3u : 1u /*allocated inodes*/);

        // AGFL block: identifying magic only (the detector does not walk it).
        uint8_t* agfl = image.block(agno, AG_BLOCK_AGFL);
        beStore32(agfl + 0, XFS_AGFL_MAGIC);
        beStore32(agfl + 4, agno);

        // Empty level-0 free-space btree roots (header + CRC only).
        writeShortCrcBtreeHeader(image, agno, 4, XFS_ABTB_CRC_MAGIC, 0, 0,
                                 XFS_NULL_AGBLOCK, XFS_NULL_AGBLOCK, agno);
        writeShortCrcBtreeHeader(image, agno, 5, XFS_ABTC_CRC_MAGIC, 0, 0,
                                 XFS_NULL_AGBLOCK, XFS_NULL_AGBLOCK, agno);

        // INOBT root leaf with one 64-inode chunk starting at agino 128.
        writeShortCrcBtreeHeader(image, agno, 6, XFS_IBT_CRC_MAGIC, 0, 1,
                                 XFS_NULL_AGBLOCK, XFS_NULL_AGBLOCK, agno);
        writeInobtRec(image.block(agno, 6) + BTREE_SHORT_CRC_HDR_LEN, 128);
        image.stampBlockCrc(agno, 6, BTREE_SHORT_CRC_OFF_CRC);
    }

    // AG0 inode 128: root inode, two contiguous data extents in AG0.
    InodeSpec root;
    root.agino = 128;
    root.size = 3 * kBlockSize;
    root.dataExtents = {
        ExtentRecord{false, 0, 32, 2}, // logical [0,2) -> ag0 b[32,34)
        ExtentRecord{false, 2, 34, 1}  // logical [2,3) -> ag0 b[34,35)
    };
    writeInode(image, 0, root);

    // AG0 inode 130: ordinary file with one 4-block extent at b[40,44).
    InodeSpec fileA;
    fileA.agino = 130;
    fileA.size = 4 * kBlockSize;
    fileA.dataExtents = {ExtentRecord{false, 0, 40, 4}};
    writeInode(image, 0, fileA);

    // AG0 inode 132: fragmented file whose data fork is an inline BMAP
    // node root pointing at a long-header leaf block (agbno 48).
    writeLongCrcBtreeHeader(image, 0, 48, XFS_BMAP_CRC_MAGIC, 0, 3);
    uint8_t* bmapLeaf = image.block(0, 48) + BTREE_LONG_CRC_HDR_LEN;
    encodeBmbtRec(bmapLeaf + 0 * BMBT_REC_SIZE,
                  ExtentRecord{false, 0, 50, 3}); // b[50,53)
    encodeBmbtRec(bmapLeaf + 1 * BMBT_REC_SIZE,
                  ExtentRecord{false, 3, 53, 2}); // b[53,55)
    encodeBmbtRec(bmapLeaf + 2 * BMBT_REC_SIZE,
                  ExtentRecord{false, 5, 55, 1}); // b[55,56)
    image.stampBlockCrc(0, 48, BTREE_LONG_CRC_OFF_CRC);

    InodeSpec fileB;
    fileB.agino = 132;
    fileB.format = XFS_DINODE_FMT_BTREE;
    fileB.size = 6 * kBlockSize;
    fileB.bmdrLevel = 1;
    fileB.bmdrKeysPtrs = {{0, blockOffset(0, 48) / kBlockSize}}; // fsb 48
    writeInode(image, 0, fileB);

    // AG1 inode 128: file whose single extent lives in AG1 (fsb 96).
    InodeSpec fileC;
    fileC.agino = 128;
    fileC.size = 2 * kBlockSize;
    fileC.dataExtents = {ExtentRecord{false, 0, kAgBlocks + 32, 2}};
    writeInode(image, 1, fileC);

    return image;
}

// --- Scenario variants used by the negative unit tests / CLI samples ------

inline Image buildForkOverlapImage(bool control = false, bool outOfBounds = false) {
    Image image = buildValidImage();
    InodeSpec spec;
    spec.agino = 130;
    spec.format = XFS_DINODE_FMT_EXTENTS;
    spec.aformat = XFS_DINODE_FMT_LOCAL;
    spec.forkoff = outOfBounds ? 255u : (control ? 24u : 16u);
    spec.size = 10 * kBlockSize;
    const uint32_t blocks[10] = {45, 46, 47, 57, 58, 59, 60, 61, 62, 63};
    for (uint32_t i = 0; i < 10; ++i) {
        spec.dataExtents.push_back(
            ExtentRecord{false, static_cast<uint64_t>(i), blocks[i], 1});
    }
    writeInode(image, 0, spec);
    return image;
}

inline Image buildBitBoundaryImage() {
    Image image = buildValidImage();
    InodeSpec spec;
    spec.agino = 128;
    spec.dataExtents.push_back(ExtentRecord{true, BMBT_STARTOFF_MAX,
                                           BMBT_STARTBLOCK_MAX,
                                           BMBT_BLOCKCOUNT_MAX});
    writeInode(image, 0, spec);
    return image;
}

inline Image buildLogicalOverlapImage() {
    Image image = buildValidImage();
    InodeSpec spec;
    spec.agino = 128;
    spec.dataExtents = {
        ExtentRecord{false, 0, 32, 4},
        ExtentRecord{false, 2, 40, 1}};
    writeInode(image, 0, spec);
    return image;
}

inline Image buildLogicalOrderImage() {
    Image image = buildValidImage();
    InodeSpec spec;
    spec.agino = 128;
    spec.dataExtents = {ExtentRecord{false, 5, 32, 1},
                        ExtentRecord{false, 2, 33, 1}};
    writeInode(image, 0, spec);
    return image;
}

// BMAP sibling ring between leaf A (agbno 48, reached from inode 132's
// inline root) and a crafted leaf B at agbno 49.
inline Image buildBmapSiblingCycleImage(bool mismatch = false) {
    Image image = buildValidImage();

    uint8_t* leafA = image.block(0, 48);
    std::memset(leafA, 0, kBlockSize);
    beStore32(leafA + BTREE_OFF_MAGIC, XFS_BMAP_CRC_MAGIC);
    beStore16(leafA + BTREE_OFF_LEVEL, 0);
    beStore16(leafA + BTREE_OFF_NUMRECS, 1);
    beStore64(leafA + BTREE_LONG_OFF_LEFTSIB,
              mismatch ? XFS_NULL_FSBLOCK : 49);
    beStore64(leafA + BTREE_LONG_OFF_RIGHTSIB, 49);
    beStore64(leafA + 24, 48);
    beStore64(leafA + 32, 1);
    encodeBmbtRec(leafA + BTREE_LONG_CRC_HDR_LEN,
                  ExtentRecord{false, 0, 50, 1});
    image.stampBlockCrc(0, 48, BTREE_LONG_CRC_OFF_CRC);

    uint8_t* leafB = image.block(0, 49);
    // Cycle mode: B points back to A on both links (closed ring).
    // Mismatch mode: B has a null left back-pointer while A points to B.
    writeLongCrcBtreeHeader(
        image, 0, 49, XFS_BMAP_CRC_MAGIC, 0, 1,
        mismatch ? XFS_NULL_FSBLOCK : 48,
        mismatch ? XFS_NULL_FSBLOCK : 48);
    encodeBmbtRec(leafB + BTREE_LONG_CRC_HDR_LEN,
                  ExtentRecord{false, 0, 58, 1});
    image.stampBlockCrc(0, 49, BTREE_LONG_CRC_OFF_CRC);
    return image;
}

// INOBT sibling ring: AG0 INOBT root leaf at agbno 6 points at a crafted
// empty leaf at agbno 7 which points back into a ring.
inline Image buildInobtSiblingCycleImage() {
    Image image = buildValidImage();

    uint8_t* root = image.block(0, 6);
    beStore32(root + BTREE_SHORT_OFF_LEFTSIB, 7);
    beStore32(root + BTREE_SHORT_OFF_RIGHTSIB, 7);
    image.stampBlockCrc(0, 6, BTREE_SHORT_CRC_OFF_CRC);

    writeShortCrcBtreeHeader(image, 0, 7, XFS_IBT_CRC_MAGIC, 0, 0, 6, 6, 0);
    return image;
}

// Inline BMAP root level is inflated to 2 while its child leaf is level 0.
inline Image buildBmapLevelDescentImage() {
    Image image = buildValidImage();
    uint8_t* slot = image.data.data() + inodeSlotOffset(0, 132);
    beStore16(slot + DINODE_CORE_SIZE + 0, 2); // bmdr bb_level
    image.stampInodeCrc(0, 132);
    return image;
}

// Inode 130 points at the exact same AG0 range as inode 128's first extent.
inline Image buildCrossInodeOverlapImage() {
    Image image = buildValidImage();
    InodeSpec spec;
    spec.agino = 130;
    spec.size = 2 * kBlockSize;
    spec.dataExtents = {ExtentRecord{false, 0, 32, 2}};
    writeInode(image, 0, spec);
    return image;
}

// Inode 130 points at AG0 block 1, which is the AGF metadata block.
inline Image buildMetadataOverlapImage() {
    Image image = buildValidImage();
    InodeSpec spec;
    spec.agino = 130;
    spec.size = kBlockSize;
    spec.dataExtents = {ExtentRecord{false, 0, AG_BLOCK_AGF, 1}};
    writeInode(image, 0, spec);
    return image;
}

// Deep BMAP tree: inode 132's inline BMDr root is level 2 and points at an
// external long-header node (agbno 48, level 1, two children) whose leaf
// blocks are at agbno 49/50 with a consistent sibling chain.
inline Image buildBmapDeepTreeImage() {
    Image image = buildValidImage();

    // External BMAP node at agbno 48 (long CRC header, level 1, 2 recs).
    writeLongCrcBtreeHeader(image, 0, 48, XFS_BMAP_CRC_MAGIC, 1, 2);
    uint8_t* node = image.block(0, 48);
    constexpr uint32_t kLongHdr = BTREE_LONG_CRC_HDR_LEN; // 72
    const uint32_t maxRecs = (kBlockSize - kLongHdr) / 16; // 251
    beStore64(node + kLongHdr + 0 * 8, 0);   // key[0] = startoff 0
    beStore64(node + kLongHdr + 1 * 8, 2);   // key[1] = startoff 2
    const size_t ptrBase = kLongHdr + size_t(maxRecs) * 8;
    beStore64(node + ptrBase + 0 * 8, 49);    // child leaf A
    beStore64(node + ptrBase + 1 * 8, 50);   // child leaf B
    image.stampBlockCrc(0, 48, BTREE_LONG_CRC_OFF_CRC);

    // Leaf A at 49: one extent -> data blocks [52,54).
    writeLongCrcBtreeHeader(image, 0, 49, XFS_BMAP_CRC_MAGIC, 0, 1,
                            XFS_NULL_FSBLOCK, 50);
    encodeBmbtRec(image.block(0, 49) + BTREE_LONG_CRC_HDR_LEN,
                  ExtentRecord{false, 0, 52, 2});
    image.stampBlockCrc(0, 49, BTREE_LONG_CRC_OFF_CRC);

    // Leaf B at 50: two extents -> [54,55) and [55,56); back-link to A.
    writeLongCrcBtreeHeader(image, 0, 50, XFS_BMAP_CRC_MAGIC, 0, 2, 49,
                            XFS_NULL_FSBLOCK);
    uint8_t* leafB = image.block(0, 50) + BTREE_LONG_CRC_HDR_LEN;
    encodeBmbtRec(leafB + 0 * BMBT_REC_SIZE,
                  ExtentRecord{false, 2, 54, 1});
    encodeBmbtRec(leafB + 1 * BMBT_REC_SIZE,
                  ExtentRecord{false, 3, 55, 1});
    image.stampBlockCrc(0, 50, BTREE_LONG_CRC_OFF_CRC);

    // Inode 132 inline root becomes a level-2 node pointing at block 48.
    InodeSpec spec;
    spec.agino = 132;
    spec.format = XFS_DINODE_FMT_BTREE;
    spec.size = 4 * kBlockSize;
    spec.bmdrLevel = 2;
    spec.bmdrKeysPtrs = {{0, 48}};
    writeInode(image, 0, spec);
    return image;
}

// Deep INOBT tree in AG0: AGI root block 6 becomes a short-header node
// (level 1, two children at agbno 7/8), each a leaf carrying one chunk
// record (startino 128 and 192).
inline Image buildInobtDeepTreeImage() {
    Image image = buildValidImage();

    uint8_t* agi = image.block(0, AG_BLOCK_AGI);
    beStore32(agi + AGI_OFF_LEVEL, 2); // root bb_level(1) + 1
    image.stampBlockCrc(0, AG_BLOCK_AGI, AGI_OFF_CRC);

    // Root node at agbno 6.
    writeShortCrcBtreeHeader(image, 0, 6, XFS_IBT_CRC_MAGIC, 1, 2);
    uint8_t* root = image.block(0, 6);
    constexpr uint32_t kShortHdr = BTREE_SHORT_CRC_HDR_LEN; // 64
    const uint32_t maxRecs = (kBlockSize - kShortHdr) / 8; // 504
    beStore32(root + kShortHdr + 0 * 4, 128); // key[0]
    beStore32(root + kShortHdr + 1 * 4, 192); // key[1]
    const size_t ptrBase = kShortHdr + size_t(maxRecs) * 4;
    beStore32(root + ptrBase + 0 * 4, 7);
    beStore32(root + ptrBase + 1 * 4, 8);
    image.stampBlockCrc(0, 6, BTREE_SHORT_CRC_OFF_CRC);

    writeShortCrcBtreeHeader(image, 0, 7, XFS_IBT_CRC_MAGIC, 0, 1);
    writeInobtRec(image.block(0, 7) + BTREE_SHORT_CRC_HDR_LEN, 128);
    image.stampBlockCrc(0, 7, BTREE_SHORT_CRC_OFF_CRC);

    writeShortCrcBtreeHeader(image, 0, 8, XFS_IBT_CRC_MAGIC, 0, 1);
    writeInobtRec(image.block(0, 8) + BTREE_SHORT_CRC_HDR_LEN, 192);
    image.stampBlockCrc(0, 8, BTREE_SHORT_CRC_OFF_CRC);

    return image;
}

inline bool writeImageFile(const std::string& path, const Image& image) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(image.data.data()),
              static_cast<std::streamsize>(image.data.size()));
    return static_cast<bool>(out);
}

} // namespace xfsguard_test
