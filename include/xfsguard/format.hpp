// SPDX-License-Identifier: MIT
//
// xfsguard/format.hpp - Canonical on-disk constants for Linux XFS v5.
//
// All multi-byte integer fields on disk are big-endian.  The offsets below
// are byte offsets inside the corresponding on-disk structure and match
// the layouts used by the Linux kernel (fs/xfs/libxfs/xfs_format.h) and
// xfsprogs.  The detector never relies on host struct alignment; every
// field is accessed through explicit big-endian loaders.

#pragma once

#include <cstddef>
#include <cstdint>

namespace xfsguard {

// ---------------------------------------------------------------------------
// Magic numbers (host-order values; compare with be32/be16 decoded fields).
// ---------------------------------------------------------------------------

constexpr uint32_t XFS_SB_MAGIC = 0x58465342u;        // 'XFSB'
constexpr uint16_t XFS_DINODE_MAGIC = 0x494Eu;       // 'IN'
constexpr uint32_t XFS_AGF_MAGIC = 0x58414746u;      // 'XAGF'
constexpr uint32_t XFS_AGI_MAGIC = 0x58414749u;      // 'XAGI'
constexpr uint32_t XFS_AGFL_MAGIC = 0x5841474Cu;     // 'XAFL'
constexpr uint32_t XFS_AGF_VERSION = 1u;
constexpr uint32_t XFS_AGI_VERSION = 1u;

// Allocation-group free-space B+trees (short header, AG-relative pointers).
constexpr uint32_t XFS_ABTB_MAGIC = 0x41425442u;     // 'ABTB' (by block)
constexpr uint32_t XFS_ABTB_CRC_MAGIC = 0x41423342u; // 'AB3B' (v5)
constexpr uint32_t XFS_ABTC_MAGIC = 0x41425443u;     // 'ABTC' (by count)
constexpr uint32_t XFS_ABTC_CRC_MAGIC = 0x41423343u; // 'AB3C' (v5)

// Inode B+tree ("INOBT") and free-inode B+tree (short header).
constexpr uint32_t XFS_IBT_MAGIC = 0x49414254u;      // 'IABT'
constexpr uint32_t XFS_IBT_CRC_MAGIC = 0x49414233u;  // 'IAB3' (v5)
constexpr uint32_t XFS_FIBT_MAGIC = 0x46494254u;     // 'FIBT'
constexpr uint32_t XFS_FIBT_CRC_MAGIC = 0x46494233u; // 'FIB3' (v5)

// Per-inode block-map B+tree.  Uses the LONG header with 64-bit
// filesystem-wide sibling/child pointers.
constexpr uint32_t XFS_BMAP_MAGIC = 0x424D4150u;     // 'BMAP'
constexpr uint32_t XFS_BMAP_CRC_MAGIC = 0x424D4133u; // 'BMA3' (v5)

// Superblock version / feature bits.
constexpr uint16_t XFS_SB_VERSION_NUM_MASK = 0x000Fu;
constexpr uint16_t XFS_SB_VERSION_5 = 5u;
constexpr uint32_t XFS_SB_VERSION2_CRCBIT = 0x00000010u;

// ---------------------------------------------------------------------------
// Superblock (xfs_sb), located at byte 0 of the image; the primary copy is
// one 512-byte sector and the CRC covers those 512 bytes.
// ---------------------------------------------------------------------------

constexpr size_t SB_SECTOR_SIZE = 512;
constexpr size_t SB_OFF_MAGIC = 0x00;        // be32
constexpr size_t SB_OFF_BLOCKSIZE = 0x04;    // be32
constexpr size_t SB_OFF_DBLOCKS = 0x08;     // be64
constexpr size_t SB_OFF_ROOTINO = 0x38;      // be64
constexpr size_t SB_OFF_AGBLOCKS = 0x4C;     // be32 (76)
constexpr size_t SB_OFF_AGCOUNT = 0x50;      // be32 (80)
constexpr size_t SB_OFF_IMAX_PCT = 0x58;     // be32 (88)
constexpr size_t SB_OFF_CRC = 0xA0;          // be32 (160)
constexpr size_t SB_OFF_FEATURES2 = 0xA4;    // be32
constexpr size_t SB_OFF_BAD_FEATURES2 = 0xA8; // be32
constexpr size_t SB_OFF_VERSIONNUM = 0xAC;   // be16
constexpr size_t SB_OFF_INODESIZE = 0xAE;    // be16
constexpr size_t SB_OFF_INOPBLOCK = 0xB0;    // be16

// ---------------------------------------------------------------------------
// Allocation group header block indices (filesystem blocks within an AG).
// ---------------------------------------------------------------------------

constexpr uint32_t AG_BLOCK_SB = 0;
constexpr uint32_t AG_BLOCK_AGF = 1;
constexpr uint32_t AG_BLOCK_AGI = 2;
constexpr uint32_t AG_BLOCK_AGFL = 3;
constexpr uint32_t AG_RESERVED_HEADER_BLOCKS = 4;

// xfs_agf offsets.
constexpr size_t AGF_OFF_MAGIC = 0x00;
constexpr size_t AGF_OFF_VERSION = 0x04;
constexpr size_t AGF_OFF_SEQNO = 0x08;
constexpr size_t AGF_OFF_LENGTH = 0x0C;
constexpr size_t AGF_OFF_BNO_ROOT = 0x10;   // be32 AG-relative block
constexpr size_t AGF_OFF_CNT_ROOT = 0x14;   // be32
constexpr size_t AGF_OFF_SPARE0 = 0x18;
constexpr size_t AGF_OFF_BNO_LEVEL = 0x1C;  // stored height = bb_level + 1
constexpr size_t AGF_OFF_CNT_LEVEL = 0x20;
constexpr size_t AGF_OFF_SPARE1 = 0x24;
constexpr size_t AGF_OFF_FL_FIRST = 0x28;
constexpr size_t AGF_OFF_FL_LAST = 0x2C;
constexpr size_t AGF_OFF_FL_COUNT = 0x30;
constexpr size_t AGF_OFF_FREEBLKS = 0x34;
constexpr size_t AGF_OFF_LONGEST = 0x38;
// Offset of agf_crc in the v5 xfs_agf layout (after the reserved tail).
constexpr size_t AGF_OFF_CRC = 0xD0;

// xfs_agi offsets.
constexpr size_t AGI_OFF_MAGIC = 0x00;
constexpr size_t AGI_OFF_VERSION = 0x04;
constexpr size_t AGI_OFF_SEQNO = 0x08;
constexpr size_t AGI_OFF_LENGTH = 0x0C;
constexpr size_t AGI_OFF_COUNT = 0x10;
constexpr size_t AGI_OFF_ROOT = 0x14;       // inobt root, AG-relative block
constexpr size_t AGI_OFF_LEVEL = 0x18;      // stored height = bb_level + 1
constexpr size_t AGI_OFF_FREECOUNT = 0x1C;
constexpr size_t AGI_OFF_NEWINO = 0x20;
constexpr size_t AGI_OFF_DIRINO = 0x24;
constexpr size_t AGI_OFF_UNLINKED = 0x28;   // be32[64]
constexpr size_t AGI_UNLINKED_ENTRIES = 64;
constexpr size_t AGI_OFF_UUID = 0x128;      // uuid_t[16]
// Offset of agi_crc in the v5 xfs_agi layout.
constexpr size_t AGI_OFF_CRC = 0x138;

// ---------------------------------------------------------------------------
// xfs_dinode (v3 inode core).  The fixed core is 176 (0xB0) bytes; the
// data fork ("literal area") starts immediately after it.  di_forkoff is
// measured in 64-bit (8-byte) words from the start of that literal area.
// ---------------------------------------------------------------------------

constexpr size_t DINODE_CORE_SIZE = 0xB0; // 176
constexpr size_t DINODE_OFF_MAGIC = 0x00;      // be16 == 0x494E
constexpr size_t DINODE_OFF_MODE = 0x02;       // be16
constexpr size_t DINODE_OFF_VERSION = 0x04;    // u8 (3 for v5/CRC)
constexpr size_t DINODE_OFF_FORMAT = 0x05;     // u8
constexpr size_t DINODE_OFF_SIZE = 0x3C;       // be64
constexpr size_t DINODE_OFF_NBLOCKS = 0x44;    // be64
constexpr size_t DINODE_OFF_EXTSIZE = 0x4C;    // be32
constexpr size_t DINODE_OFF_NEXTENTS = 0x50;   // be32 data-fork extents
constexpr size_t DINODE_OFF_ANEXTENTS = 0x54;  // be16 attr-fork extents
constexpr size_t DINODE_OFF_FORKOFF = 0x56;    // u8, units of 8 bytes
constexpr size_t DINODE_OFF_AFORMAT = 0x57;    // u8
constexpr size_t DINODE_OFF_FLAGS = 0x5E;      // be16
constexpr size_t DINODE_OFF_GEN = 0x60;        // be32
constexpr size_t DINODE_OFF_CHANGECOUNT = 0x64;// be64
constexpr size_t DINODE_OFF_CRC = 0x6C;        // be32

constexpr uint8_t XFS_DINODE_VERSION_3 = 3;

// di_format / di_aformat values.
constexpr uint8_t XFS_DINODE_FMT_DEV = 0;
constexpr uint8_t XFS_DINODE_FMT_LOCAL = 1;
constexpr uint8_t XFS_DINODE_FMT_EXTENTS = 2;
constexpr uint8_t XFS_DINODE_FMT_BTREE = 3;
constexpr uint8_t XFS_DINODE_FMT_UUID = 4;

// ---------------------------------------------------------------------------
// Generic B+tree block header (xfs_btree_block / xfs_btree_lblock).
// ---------------------------------------------------------------------------

constexpr size_t BTREE_OFF_MAGIC = 0x00;
constexpr size_t BTREE_OFF_LEVEL = 0x04;   // be16; 0 == leaf
constexpr size_t BTREE_OFF_NUMRECS = 0x06; // be16

// Short header (INOBT / AG free-space trees): be32 siblings at 8/12.
constexpr size_t BTREE_SHORT_OFF_LEFTSIB = 0x08;
constexpr size_t BTREE_SHORT_OFF_RIGHTSIB = 0x0C;
constexpr size_t BTREE_SHORT_CRC_OFF_CRC = 0x34; // 52, bb_crc
constexpr size_t BTREE_SHORT_HDR_LEN = 16;       // legacy header
constexpr size_t BTREE_SHORT_CRC_HDR_LEN = 64;   // v5 header (struct size)

// Long header (BMAP): be64 siblings at 8/16 (filesystem-wide block numbers).
constexpr size_t BTREE_LONG_OFF_LEFTSIB = 0x08;
constexpr size_t BTREE_LONG_OFF_RIGHTSIB = 0x10;
constexpr size_t BTREE_LONG_CRC_OFF_CRC = 0x3C; // 60, bb_crc
constexpr size_t BTREE_LONG_HDR_LEN = 24;       // legacy header
constexpr size_t BTREE_LONG_CRC_HDR_LEN = 72;   // v5 header (struct size)

constexpr uint32_t XFS_NULL_AGBLOCK = 0xFFFFFFFFu;
constexpr uint64_t XFS_NULL_FSBLOCK = 0xFFFFFFFFFFFFFFFFULL;

// xfs_inobt_rec (leaf record of the inode B+tree), 16 bytes.
constexpr size_t INOBT_REC_SIZE = 16;
constexpr size_t INOBT_REC_OFF_STARTINO = 0x00;  // be32, AG-relative chunk start
constexpr size_t INOBT_REC_OFF_HOLEMASK = 0x04; // be16, 16 bits * 4 inodes
constexpr size_t INOBT_REC_OFF_COUNT = 0x06;    // u8
constexpr size_t INOBT_REC_OFF_FREECOUNT = 0x07; // u8
constexpr uint32_t XFS_INODES_PER_CHUNK = 64;
constexpr uint32_t XFS_INOBT_CHUNK_ALIGN = 64;

// 128-bit bit-packed BMAP extent record (xfs_bmbt_rec).
//
//   bit 127      : br_state     (1 = unwritten/preallocated)
//   bits 126..73 : br_startoff  (54 bits, logical block offset)
//   bits 72..21  : br_startblock (52 bits, physical filesystem block)
//   bits 20..0   : br_blockcount (21 bits)
//
// Stored as two big-endian u64 words l0 (bytes 0..7) and l1 (bytes 8..15).
constexpr size_t BMBT_REC_SIZE = 16;
constexpr unsigned BMBT_STATE_BITS = 1;
constexpr unsigned BMBT_STARTOFF_BITS = 54;
constexpr unsigned BMBT_STARTBLOCK_BITS = 52;
constexpr unsigned BMBT_BLOCKCOUNT_BITS = 21;
constexpr uint64_t BMBT_STARTOFF_MAX = (1ULL << 54) - 1;
constexpr uint64_t BMBT_STARTBLOCK_MAX = (1ULL << 52) - 1;
constexpr uint32_t BMBT_BLOCKCOUNT_MAX = (1u << 21) - 1;

// ---------------------------------------------------------------------------
// Sanity limits for untrusted metadata.
// ---------------------------------------------------------------------------

constexpr uint32_t XFS_MIN_BLOCKSIZE = 512;
constexpr uint32_t XFS_MAX_BLOCKSIZE = 65536;
constexpr uint32_t XFS_MIN_INODESIZE = 256;
constexpr uint32_t XFS_MAX_BTREE_LEVEL = 16;
constexpr uint32_t XFS_MAX_AG_COUNT_SCAN = 1u << 16;

// Parsed geometry shared by every check.
struct Geometry {
    uint32_t blockSize = 0;   // sb_blocksize (bytes)
    uint32_t inodeSize = 0;   // sb_inodesize (bytes)
    uint32_t inopblock = 0;   // sb_inopblock (inodes per block)
    uint32_t agBlocks = 0;    // sb_agblocks (filesystem blocks per AG)
    uint32_t agCount = 0;     // sb_agcount
    uint64_t dblocks = 0;     // sb_dblocks
    uint64_t rootIno = 0;     // sb_rootino

    uint64_t inodesPerAg() const {
        return static_cast<uint64_t>(agBlocks) *
               static_cast<uint64_t>(inopblock);
    }

    // Split a linear filesystem block number into (agno, agbno) using the
    // AG geometry.  XFS encodes fs blocks as agno*agBlocks + agbno.
    void splitFsb(uint64_t fsb, uint32_t& agno, uint32_t& agbno) const {
        agno = static_cast<uint32_t>(fsb / agBlocks);
        agbno = static_cast<uint32_t>(fsb % agBlocks);
    }

    uint64_t agBaseBytes(uint32_t agno) const {
        return static_cast<uint64_t>(agno) * agBlocks * blockSize;
    }

    uint64_t agBlockBytes(uint32_t agno, uint32_t agbno) const {
        return agBaseBytes(agno) + static_cast<uint64_t>(agbno) * blockSize;
    }

    uint64_t fsbLinear(uint32_t agno, uint32_t agbno) const {
        return static_cast<uint64_t>(agno) * agBlocks + agbno;
    }
};

} // namespace xfsguard
