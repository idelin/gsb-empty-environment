#pragma once

// Stable machine-readable finding codes shared by the verifier, CLI and tests.
namespace btrfs_guard::codes {

inline constexpr const char* kImageTooSmall = "IMAGE_TOO_SMALL";
inline constexpr const char* kImageIo = "IMAGE_IO_ERROR";

inline constexpr const char* kSbMagic = "SB_MAGIC";
inline constexpr const char* kSbNodesize = "SB_NODESIZE";
inline constexpr const char* kSbSectorsize = "SB_SECTORSIZE";
inline constexpr const char* kSbGeometry = "SB_GEOMETRY";
inline constexpr const char* kSbSysArraySize = "SB_SYS_ARRAY_SIZE";
inline constexpr const char* kSbCsumType = "SB_CSUM_TYPE_UNSUPPORTED";
inline constexpr const char* kSbCsum = "SB_CSUM_MISMATCH";

inline constexpr const char* kSysArrayTruncated = "SYS_ARRAY_TRUNCATED";
inline constexpr const char* kSysArrayKeyType = "SYS_ARRAY_KEY_TYPE";
inline constexpr const char* kSysArrayEmpty = "SYS_ARRAY_EMPTY";

inline constexpr const char* kChunkMalformed = "CHUNK_ITEM_MALFORMED";
inline constexpr const char* kChunkNoStripes = "CHUNK_NO_STRIPES";
inline constexpr const char* kChunkZeroLength = "CHUNK_ZERO_LENGTH";
inline constexpr const char* kChunkLogicalOverflow = "CHUNK_LOGICAL_OVERFLOW";
inline constexpr const char* kChunkLogicalOverlap = "CHUNK_LOGICAL_OVERLAP";
inline constexpr const char* kChunkPhysicalOob = "CHUNK_PHYSICAL_OOB";

inline constexpr const char* kNodeReadOob = "NODE_READ_OOB";
inline constexpr const char* kNodeIo = "NODE_IO_ERROR";
inline constexpr const char* kNodeHeaderTruncated = "NODE_HEADER_TRUNCATED";
inline constexpr const char* kNodeCsum = "NODE_CSUM_MISMATCH";
inline constexpr const char* kNodeFsid = "NODE_FSID_MISMATCH";
inline constexpr const char* kNodeBytenr = "NODE_BYTENR_MISMATCH";
inline constexpr const char* kNodeLevel = "NODE_LEVEL_INVALID";
inline constexpr const char* kNodeLevelSequence = "NODE_LEVEL_SEQUENCE";
inline constexpr const char* kNodeNritemsCapacity = "NODE_NRITEMS_CAPACITY";

inline constexpr const char* kLeafItemOob = "LEAF_ITEM_OUT_OF_BOUNDS";
inline constexpr const char* kLeafItemHeaderOverlap =
    "LEAF_ITEM_HEADER_OVERLAP";
inline constexpr const char* kLeafItemOverlap = "LEAF_ITEM_OVERLAP";

inline constexpr const char* kTreePtrUnmapped = "TREE_PTR_UNMAPPED";
inline constexpr const char* kTreeCycle = "TREE_CYCLE";
inline constexpr const char* kTreeSharedBlock = "TREE_SHARED_BLOCK";
inline constexpr const char* kTreeDepthLimit = "TREE_DEPTH_LIMIT";
inline constexpr const char* kTreeUnsupportedMapping =
    "TREE_UNSUPPORTED_MAPPING";

} // namespace btrfs_guard::codes
