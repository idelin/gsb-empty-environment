// bfs_format.hpp - Canonical on-disk layout for the BFS-core static profile.
//
// This header is shared by the detection library and the self-contained image
// builder so that parser and fixture generator always agree on byte offsets.
// Every multi-byte field is stored little-endian; no packed struct casts are
// used, which keeps the parser safe on unaligned access and endian-neutral.
#pragma once

#include <cstddef>
#include <cstdint>

namespace bfsdetect::fmt {

// Superblock always lives at byte offset 512 (boot block occupies [0,512)).
constexpr std::size_t kSuperblockOffset = 512;
// Parsed superblock window (the trailing reserved area is ignored).
constexpr std::size_t kSuperblockSize = 256;

constexpr std::uint32_t kSuperblockMagic1 = 0x42465331u; // 'BFS1'
constexpr std::uint32_t kSuperblockMagic2 = 0xdd121031u;
constexpr std::uint32_t kSuperblockMagic3 = 0x15b6830eu;

constexpr std::uint32_t kInodeMagic = 0x3bbe0ad9u;
constexpr std::uint32_t kBTreeHeaderMagic = 0x69f6c2e8u;
// Attribute directory magic: bytes 'A','T','D','1' read little-endian.
constexpr std::uint32_t kAttrDirMagic = 0x31445441u;

constexpr std::size_t kBlockRunSize = 8;

// Superblock field offsets relative to kSuperblockOffset.
constexpr std::size_t SB_MAGIC1 = 0;
constexpr std::size_t SB_MAGIC2 = 4;
constexpr std::size_t SB_MAGIC3 = 8;
constexpr std::size_t SB_BLOCK_SIZE = 12;   // u32
constexpr std::size_t SB_BLOCK_SHIFT = 16;  // u32
constexpr std::size_t SB_NUM_BLOCKS = 20;   // u64
constexpr std::size_t SB_USED_BLOCKS = 28; // u64
constexpr std::size_t SB_INODE_SIZE = 36;   // u32
constexpr std::size_t SB_BLOCKS_PER_AG = 40;// u32
constexpr std::size_t SB_AG_SHIFT = 44;     // u32
constexpr std::size_t SB_NUM_AGS = 48;      // u32
constexpr std::size_t SB_LOG_RUN = 52;       // block_run (8)
constexpr std::size_t SB_ROOT_RUN = 60;      // block_run (8)
constexpr std::size_t SB_INDICES_RUN = 68;  // block_run (8)
constexpr std::size_t SB_FIELD_END = 76;     // one past the last parsed field

// block_run: u32 allocation_group; u16 start; u16 len.
constexpr std::size_t BR_AG = 0;
constexpr std::size_t BR_START = 4;
constexpr std::size_t BR_LEN = 6;

// Inode field offsets relative to the inode start.
constexpr std::size_t IN_MAGIC = 0;
constexpr std::size_t IN_NUM = 4;       // u32 inode number
constexpr std::size_t IN_UID = 8;
constexpr std::size_t IN_GID = 12;
constexpr std::size_t IN_MODE = 16;
constexpr std::size_t IN_FLAGS = 20;
constexpr std::size_t IN_CTIME = 24;     // u64
constexpr std::size_t IN_MTIME = 32;     // u64
constexpr std::size_t IN_DATA_STREAM = 40;

// data_stream offsets relative to IN_DATA_STREAM.
constexpr std::size_t DS_DIRECT = 0;              // 12 block_runs (96 bytes)
constexpr std::size_t DS_DIRECT_COUNT = 12;
constexpr std::size_t DS_MAX_DIRECT_RANGE = 96;    // u64
constexpr std::size_t DS_INDIRECT = 104;          // block_run
constexpr std::size_t DS_MAX_INDIRECT_RANGE = 112;// u64
constexpr std::size_t DS_DOUBLE_INDIRECT = 120;    // block_run
constexpr std::size_t DS_MAX_DOUBLE_RANGE = 128;  // u64
constexpr std::size_t DS_SIZE = 136;               // u64 file size
constexpr std::size_t DS_TOTAL_SIZE = 144;

constexpr std::size_t IN_ATTR_RUN = IN_DATA_STREAM + DS_TOTAL_SIZE; // 184
constexpr std::size_t IN_SMALL_DATA = IN_ATTR_RUN + kBlockRunSize; // 192

// Inline small_data entry: u32 type; u16 name_size; u16 data_size;
// followed by name[name_size] then data[data_size].
constexpr std::size_t SD_TYPE = 0;
constexpr std::size_t SD_NAME_SIZE = 4;
constexpr std::size_t SD_DATA_SIZE = 6;
constexpr std::size_t SD_HEADER_SIZE = 8;

// Attribute directory block: u32 magic; u16 entry_count; u16 reserved;
// entries begin at offset 8.
constexpr std::size_t AD_MAGIC = 0;
constexpr std::size_t AD_ENTRY_COUNT = 4;
constexpr std::size_t AD_RESERVED = 6;
constexpr std::size_t AD_ENTRY_START = 8;

// Attribute directory entry: u16 name_size; u16 data_size; u32 attr_type;
// block_run nested_directory (zero run = no nested attribute directory);
// then name[name_size] and data[data_size].
constexpr std::size_t AE_NAME_SIZE = 0;
constexpr std::size_t AE_DATA_SIZE = 2;
constexpr std::size_t AE_TYPE = 4;
constexpr std::size_t AE_CHILD_RUN = 8;
constexpr std::size_t AE_HEADER_SIZE = 16;

// bplustree_header offsets. All node pointers are absolute image byte
// offsets and must be aligned to node_size.
constexpr std::size_t BH_MAGIC = 0;
constexpr std::size_t BH_NODE_SIZE = 4;
constexpr std::size_t BH_MAX_LEVELS = 8;
constexpr std::size_t BH_RESERVED = 12;
constexpr std::size_t BH_ROOT_NODE_PTR = 16;   // u64
constexpr std::size_t BH_FREE_NODE_PTR = 24;   // u64
constexpr std::size_t BH_SIZE = 32;

// bplustree_node fixed header; the u16 key-offset array starts at 28 and is
// naturally 4-byte aligned. The u64 value array is 8-byte aligned.
constexpr std::size_t BN_LEFT = 0;             // u64 sibling pointer
constexpr std::size_t BN_RIGHT = 8;            // u64 sibling pointer
constexpr std::size_t BN_OVERFLOW = 16;        // u64 overflow chain pointer
constexpr std::size_t BN_KEY_COUNT = 24;       // u16
constexpr std::size_t BN_KEY_LENGTH = 26;      // u16 total key bytes
constexpr std::size_t BN_FIXED_SIZE = 28;

inline std::uint16_t loadLE16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}

inline std::uint32_t loadLE32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

inline std::uint64_t loadLE64(const std::uint8_t* p) {
    return static_cast<std::uint64_t>(loadLE32(p)) |
           (static_cast<std::uint64_t>(loadLE32(p + 4)) << 32);
}

inline void storeLE16(std::uint8_t* p, std::uint16_t v) {
    p[0] = static_cast<std::uint8_t>(v & 0xffu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xffu);
}

inline void storeLE32(std::uint8_t* p, std::uint32_t v) {
    p[0] = static_cast<std::uint8_t>(v & 0xffu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xffu);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xffu);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xffu);
}

inline void storeLE64(std::uint8_t* p, std::uint64_t v) {
    storeLE32(p, static_cast<std::uint32_t>(v & 0xffffffffull));
    storeLE32(p + 4, static_cast<std::uint32_t>((v >> 32) & 0xffffffffull));
}

inline std::size_t alignUp(std::size_t value, std::size_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

} // namespace bfsdetect::fmt
