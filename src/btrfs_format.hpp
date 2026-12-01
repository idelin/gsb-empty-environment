#pragma once

// Exact on-disk constants for the Btrfs superblock, tree nodes and chunk
// structures. Offsets are relative to the start of the containing structure
// unless noted otherwise. Reference: Linux fs/btrfs/btrfs_disk_format.h and
// the Btrfs on-disk format documentation.

#include <cstddef>
#include <cstdint>

namespace btrfs_guard::fmt {

// Primary superblock lives at physical byte 0x10000 and is 4096 bytes long.
constexpr std::uint64_t kSuperblockPhysical = 0x10000ULL;
constexpr std::size_t kSuperblockSize = 0x1000U;

constexpr std::size_t kCsumSize = 32;
// The superblock checksum covers everything after the 32-byte csum field up
// to the end of the 4096-byte superblock.
constexpr std::size_t kSuperblockCsumStart = 0x20U;
constexpr std::size_t kSuperblockCsumEnd = 0x1000U;

constexpr std::size_t kSuperblockMagicOffset = 0x40U;
constexpr std::size_t kMagicSize = 8;
inline constexpr char kSuperblockMagic[kMagicSize] = {'_', 'B', 'H', 'R',
                                                     'f', 'S', '_', 'M'};

// Superblock field offsets.
constexpr std::size_t kSbCsum = 0x000U;                 // u8[32]
constexpr std::size_t kSbFsUuid = 0x020U;              // u8[16]
constexpr std::size_t kSbBytenr = 0x030U;             // le64
constexpr std::size_t kSbFlags = 0x038U;              // le64
constexpr std::size_t kSbGeneration = 0x048U;         // le64
constexpr std::size_t kSbRoot = 0x050U;               // le64 root tree root
constexpr std::size_t kSbChunkRoot = 0x058U;         // le64 chunk tree root
constexpr std::size_t kSbTotalBytes = 0x068U;        // le64
constexpr std::size_t kSbNumDevices = 0x080U;        // le64
constexpr std::size_t kSbSectorsize = 0x088U;        // le32
constexpr std::size_t kSbNodesize = 0x08CU;          // le32
constexpr std::size_t kSbLeafsize = 0x090U;          // le32
constexpr std::size_t kSbStripesize = 0x094U;        // le32
constexpr std::size_t kSbSysChunkArraySize = 0x098U; // le32
constexpr std::size_t kSbSysChunkArray = 0x09CU;    // u8[2048]
constexpr std::size_t kSbCsumType = 0x8BCU;          // le16
constexpr std::size_t kSbRootLevel = 0x8BEU;         // u8
constexpr std::size_t kSbChunkRootLevel = 0x8BFU;    // u8
constexpr std::size_t kSbDevItem = 0x8C0U;            // btrfs_dev_item
constexpr std::size_t kSbDevItemDevid = 0x8C0U;      // le64
constexpr std::size_t kSbDevItemTotalBytes = 0x8C8U; // le64

constexpr std::uint32_t kMinBlockSize = 4096U;
constexpr std::uint32_t kMaxBlockSize = 65536U;
constexpr std::uint32_t kMaxSysChunkArraySize = 2048U;

// Every tree block starts with the packed 101-byte btrfs_header.
constexpr std::size_t kHeaderSize = 101U;
constexpr std::size_t kHeaderCsum = 0x00U;       // u8[32]
constexpr std::size_t kHeaderFsUuid = 0x20U;     // u8[16]
constexpr std::size_t kHeaderBytenr = 0x30U;     // le64
constexpr std::size_t kHeaderFlags = 0x38U;      // le64
constexpr std::size_t kHeaderGeneration = 0x50U;  // le64
constexpr std::size_t kHeaderOwner = 0x58U;      // le64
constexpr std::size_t kHeaderNritems = 0x60U;    // le32
constexpr std::size_t kHeaderLevel = 0x64U;      // u8

// struct btrfs_disk_key { le64 objectid; u8 type; le64 offset; } packed.
constexpr std::size_t kDiskKeySize = 17U;
constexpr std::size_t kKeyObjectid = 0x00U; // le64
constexpr std::size_t kKeyType = 0x08U;     // u8
constexpr std::size_t kKeyOffset = 0x09U;   // le64

// struct btrfs_item { disk_key key; le32 offset; le32 size; } packed.
constexpr std::size_t kItemSize = 25U;
constexpr std::size_t kItemDataOffset = 17U; // le32, absolute in node
constexpr std::size_t kItemDataSize = 21U;   // le32

// struct btrfs_key_ptr { disk_key key; le64 blockptr; le64 generation; } packed.
constexpr std::size_t kKeyPtrSize = 33U;
constexpr std::size_t kKeyPtrBlockptr = 17U;    // le64
constexpr std::size_t kKeyPtrGeneration = 25U;  // le64

// struct btrfs_chunk fixed prefix before btrfs_stripe stripes[].
constexpr std::size_t kChunkLength = 0x00U;       // le64 (logical length)
constexpr std::size_t kChunkOwner = 0x08U;       // le64
constexpr std::size_t kChunkStripeLen = 0x10U;   // le64
constexpr std::size_t kChunkType = 0x18U;        // le64 block group flags
constexpr std::size_t kChunkIoAlign = 0x20U;     // le32
constexpr std::size_t kChunkNumStripes = 0x24U;  // le16
constexpr std::size_t kChunkSubStripes = 0x26U;  // le16
constexpr std::size_t kChunkFixedSize = 40U;

// struct btrfs_stripe { le64 devid; le64 offset; } packed.
constexpr std::size_t kStripeSize = 16U;
constexpr std::size_t kStripeDevid = 0x00U;
constexpr std::size_t kStripePhysicalOffset = 0x08U;

constexpr std::uint8_t kKeyTypeChunkItem = 200U; // BTRFS_CHUNK_ITEM_KEY
constexpr std::uint8_t kKeyTypeDevItem = 216U;   // BTRFS_DEV_ITEM_KEY

// BTRFS_BLOCK_GROUP_* flag bits.
constexpr std::uint64_t kBlockGroupData = 1ULL << 0;
constexpr std::uint64_t kBlockGroupSystem = 1ULL << 1;
constexpr std::uint64_t kBlockGroupMetadata = 1ULL << 2;
constexpr std::uint64_t kBlockGroupRaid0 = 1ULL << 3;
constexpr std::uint64_t kBlockGroupRaid1 = 1ULL << 4;
constexpr std::uint64_t kBlockGroupDup = 1ULL << 5;
constexpr std::uint64_t kBlockGroupRaid10 = 1ULL << 6;
constexpr std::uint64_t kBlockGroupRaid5 = 1ULL << 7;
constexpr std::uint64_t kBlockGroupRaid6 = 1ULL << 8;

// The verifier accepts levels 0..7; level >= 8 is rejected per policy.
constexpr unsigned kMaxAcceptedLevel = 7U;

// Hard backstop for the iterative tree walk; the visited-coloring already
// guarantees termination, this bounds retained frame work on huge images.
constexpr std::size_t kMaxWalkDepth = 64U;

} // namespace btrfs_guard::fmt
