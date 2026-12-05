#pragma once

#include <cstddef>
#include <cstdint>

namespace ocfs2_audit::layout {

// OCFS2 on-disk signatures.
inline constexpr char kSuperBlockSignature[] = "OCFSV2";
inline constexpr char kInodeSignature[] = "INODE01";
inline constexpr char kExtentBlockSignature[] = "EXBLK01";
inline constexpr char kGroupDescSignature[] = "GROUP01";

inline constexpr uint64_t kSuperBlockBlock = 2;
inline constexpr uint64_t kFirstDataBlock = 3;

// ocfs2_dinode offsets.
inline constexpr std::size_t kDinodeSignature = 0x00;
inline constexpr std::size_t kDinodeGeneration = 0x08;
inline constexpr std::size_t kDinodeXattrInlineSize = 0x12;
inline constexpr std::size_t kDinodeClusters = 0x14;
inline constexpr std::size_t kDinodeSize = 0x20;
inline constexpr std::size_t kDinodeMode = 0x58;
inline constexpr std::size_t kDinodeLinks = 0x5A;
inline constexpr std::size_t kDinodeFlags = 0x5C;
inline constexpr std::size_t kDinodeAttr = 0x70;
inline constexpr std::size_t kDinodeDynFeatures = 0x76;
inline constexpr std::size_t kDinodeCheck = 0x80;
inline constexpr std::size_t kDinodeDxRoot = 0x88;
inline constexpr std::size_t kDinodeRefcountLoc = 0x90;
inline constexpr std::size_t kDinodeSuballocLoc = 0x98;
inline constexpr std::size_t kDinodeLastEb = 0xA0;
inline constexpr std::size_t kDinodeBlkno = 0xA8;
inline constexpr std::size_t kDinodeFsGeneration = 0xB0;
inline constexpr std::size_t kDinodeId2 = 0xC0;

// ocfs2_super_block offsets, relative to ocfs2_dinode.id2.
inline constexpr std::size_t kSuperFeatureCompat = 0x1C;
inline constexpr std::size_t kSuperFeatureIncompat = 0x20;
inline constexpr std::size_t kSuperFeatureRoCompat = 0x24;
inline constexpr std::size_t kSuperRootBlkno = 0x28;
inline constexpr std::size_t kSuperSystemDirBlkno = 0x30;
inline constexpr std::size_t kSuperBlocksizeBits = 0x38;
inline constexpr std::size_t kSuperClustersizeBits = 0x3C;
inline constexpr std::size_t kSuperMaxSlots = 0x40;
inline constexpr std::size_t kSuperFirstClusterGroup = 0x48;

// ocfs2_extent_list and ocfs2_extent_rec offsets.
inline constexpr std::size_t kExtentListTreeDepth = 0x00;
inline constexpr std::size_t kExtentListCount = 0x02;
inline constexpr std::size_t kExtentListNextFree = 0x04;
inline constexpr std::size_t kExtentListHeaderSize = 0x10;
inline constexpr std::size_t kExtentRecordSize = 0x10;
inline constexpr std::size_t kExtentRecCpos = 0x00;
inline constexpr std::size_t kExtentRecClusters = 0x04;
inline constexpr std::size_t kExtentRecBlkno = 0x08;

// ocfs2_extent_block offsets.
inline constexpr std::size_t kExtentBlockSignatureOffset = 0x00;
inline constexpr std::size_t kExtentBlockCheck = 0x08;
inline constexpr std::size_t kExtentBlockSuballocSlot = 0x10;
inline constexpr std::size_t kExtentBlockSuballocBit = 0x12;
inline constexpr std::size_t kExtentBlockFsGeneration = 0x14;
inline constexpr std::size_t kExtentBlockBlkno = 0x18;
inline constexpr std::size_t kExtentBlockNextLeaf = 0x20;
inline constexpr std::size_t kExtentBlockList = 0x28;

// ocfs2_chain_list and ocfs2_chain_rec offsets.
inline constexpr std::size_t kChainListCpg = 0x00;
inline constexpr std::size_t kChainListBpc = 0x02;
inline constexpr std::size_t kChainListCount = 0x04;
inline constexpr std::size_t kChainListNextFree = 0x06;
inline constexpr std::size_t kChainListHeaderSize = 0x10;
inline constexpr std::size_t kChainRecordSize = 0x10;
inline constexpr std::size_t kChainRecFree = 0x00;
inline constexpr std::size_t kChainRecTotal = 0x04;
inline constexpr std::size_t kChainRecBlkno = 0x08;

// ocfs2_inline_data offsets.
inline constexpr std::size_t kInlineDataCount = 0x00;
inline constexpr std::size_t kInlineDataOffset = 0x08;
inline constexpr std::size_t kInlineDataAbs = kDinodeId2 + kInlineDataOffset;

// ocfs2_group_desc offsets.
inline constexpr std::size_t kGroupSignatureOffset = 0x00;
inline constexpr std::size_t kGroupSize = 0x08;
inline constexpr std::size_t kGroupBits = 0x0A;
inline constexpr std::size_t kGroupFreeBitsCount = 0x0C;
inline constexpr std::size_t kGroupChain = 0x0E;
inline constexpr std::size_t kGroupGeneration = 0x10;
inline constexpr std::size_t kGroupNext = 0x18;
inline constexpr std::size_t kGroupParentDinode = 0x20;
inline constexpr std::size_t kGroupBlkno = 0x28;
inline constexpr std::size_t kGroupCheck = 0x30;
inline constexpr std::size_t kGroupBitmap = 0x40;

// Compatibility / incompatibility features used by this scanner.
inline constexpr uint32_t kFeatureIncompatMetaEcc = 0x00000800;
inline constexpr uint32_t kFeatureIncompatRefcountTree = 0x00001000;
inline constexpr uint32_t kFeatureIncompatSparseAlloc = 0x00000010;

// ocfs2_dinode.i_flags.
inline constexpr uint32_t kInodeFlagValid = 0x00000001;
inline constexpr uint32_t kInodeFlagOrphaned = 0x00000004;
inline constexpr uint32_t kInodeFlagSystem = 0x00000010;
inline constexpr uint32_t kInodeFlagSuperBlock = 0x00000020;
inline constexpr uint32_t kInodeFlagLocalAlloc = 0x00000040;
inline constexpr uint32_t kInodeFlagBitmap = 0x00000080;
inline constexpr uint32_t kInodeFlagJournal = 0x00000100;
inline constexpr uint32_t kInodeFlagHeartbeat = 0x00000200;
inline constexpr uint32_t kInodeFlagChain = 0x00000400;
inline constexpr uint32_t kInodeFlagDealloc = 0x00000800;
inline constexpr uint32_t kInodeFlagQuota = 0x00001000;

// ocfs2_dinode.i_dyn_features.
inline constexpr uint16_t kDynInlineData = 0x0001;
inline constexpr uint16_t kDynHasXattr = 0x0002;
inline constexpr uint16_t kDynInlineXattr = 0x0004;
inline constexpr uint16_t kDynIndexedDir = 0x0008;
inline constexpr uint16_t kDynHasRefcount = 0x0010;

inline constexpr uint64_t kMinClusterSize = 4096;
inline constexpr uint64_t kMaxClusterSize = 1024 * 1024;

}  // namespace ocfs2_audit::layout
