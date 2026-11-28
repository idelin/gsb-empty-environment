// SPDX-License-Identifier: MIT
//
// f2fsscan - offline security validator for untrusted F2FS partition images.
//
// The library performs a static, mount-free audit of the on-disk metadata of
// an F2FS image: dual superblock geometry checks, dual checkpoint CRC32
// verification with version-based selection, NAT mapping integrity, node
// footer chain auditing and SIT valid-block-count validation.
//
// The implementation is C++17, header + static library only, and has no
// third-party dependencies.  All on-disk integers are little-endian; the
// helpers below read them explicitly so the code is endianness independent.

#ifndef F2FSSCAN_F2FSSCAN_H
#define F2FSSCAN_F2FSSCAN_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace f2fsscan {

// ---------------------------------------------------------------------------
// On-disk layout constants (mirrors the Linux kernel f2fs on-disk format).
// ---------------------------------------------------------------------------
namespace disk {

inline constexpr uint32_t kMagic = 0xF2F52010;

inline constexpr uint32_t kBlockSize = 4096;
inline constexpr uint32_t kSectorSize = 512;
inline constexpr uint32_t kBlocksPerSegment = 512;
inline constexpr uint32_t kLogSectorSize = 9;
inline constexpr uint32_t kLogSectorsPerBlock = 3;
inline constexpr uint32_t kLogBlocksPerSegment = 9;

// Fixed F2FS inode numbers.
inline constexpr uint32_t kRootIno = 3;
inline constexpr uint32_t kNodeIno = 1;
inline constexpr uint32_t kMetaIno = 2;

// Superblock copies live at byte offsets 1024 and 5120 (block 1).
inline constexpr uint64_t kSuper1Offset = 1024;
inline constexpr uint64_t kSuper2Offset = 5120;
inline constexpr uint32_t kSuperSize = 4096;

// f2fs_super_block field offsets.
inline constexpr uint32_t kSbMagic = 0;
inline constexpr uint32_t kSbMajorVersion = 4;
inline constexpr uint32_t kSbMinorVersion = 6;
inline constexpr uint32_t kSbLogSectorsize = 8;
inline constexpr uint32_t kSbLogSectorsPerBlock = 10;
inline constexpr uint32_t kSbLogBlocksPerSeg = 12;
inline constexpr uint32_t kSbChecksumOffset = 14;
inline constexpr uint32_t kSbSegmentCount = 16;
inline constexpr uint32_t kSbSectionCount = 20;
inline constexpr uint32_t kSbSegmentCountSec = 24;
inline constexpr uint32_t kSbSegmentCountZoned = 28;
inline constexpr uint32_t kSbCpPayloadStartSegno = 32;
inline constexpr uint32_t kSbCpPayloadSegs = 36;
inline constexpr uint32_t kSbSegmentCountCkpt = 40;
inline constexpr uint32_t kSbSegmentCountSit = 44;
inline constexpr uint32_t kSbSegmentCountNat = 48;
inline constexpr uint32_t kSbSegmentCountSsa = 52;
inline constexpr uint32_t kSbSegmentCountMain = 56;
inline constexpr uint32_t kSbCpBlkaddr = 60;
inline constexpr uint32_t kSbSitBlkaddr = 64;
inline constexpr uint32_t kSbNatBlkaddr = 68;
inline constexpr uint32_t kSbSsaBlkaddr = 72;
inline constexpr uint32_t kSbMainBlkaddr = 76;
inline constexpr uint32_t kSbRootIno = 80;
inline constexpr uint32_t kSbNodeIno = 84;
inline constexpr uint32_t kSbMetaIno = 88;
inline constexpr uint32_t kSbVolumeLength = 92;

// f2fs_checkpoint field offsets (one checkpoint header occupies one block).
inline constexpr uint32_t kCpCheckpointVer = 0;
inline constexpr uint32_t kCpUserBlockCount = 8;
inline constexpr uint32_t kCpValidBlockCount = 16;
inline constexpr uint32_t kCpValidInodeCount = 24;
inline constexpr uint32_t kCpValidNodeCount = 28;
inline constexpr uint32_t kCpValidMetaCount = 32;
inline constexpr uint32_t kCpPrefreeSegno = 36;
inline constexpr uint32_t kCpCpType = 40;
inline constexpr uint32_t kCpCpFlag = 44;
inline constexpr uint32_t kCpAllocType = 48;  // uint8_t[6 * 8]
inline constexpr uint32_t kCpSitNodeBitmap = 96;  // uint32_t[6 * 2]
inline constexpr uint32_t kCpNatNodeBitmap = 144;
inline constexpr uint32_t kCpSsaNodeBitmap = 192;
inline constexpr uint32_t kCpCurNodeSegno = 240;  // uint32_t[5 * 2]
inline constexpr uint32_t kCpCurDataSegno = 280;
inline constexpr uint32_t kCpCurNodeBlkoff = 320;  // uint32_t[5 * 2]
inline constexpr uint32_t kCpCurDataBlkoff = 360;
inline constexpr uint32_t kCpMaxNodeSegno = 400;
inline constexpr uint32_t kCpMaxDataSegno = 404;
inline constexpr uint32_t kCpNextFreeNid = 408;
inline constexpr uint32_t kCpNatVerBitmask = 416;  // uint64_t[SIT_VBLOCK_MAP_SIZE=4]
inline constexpr uint32_t kCpChecksumOffset = 448;
inline constexpr uint32_t kCpReserved = 452;
// Kernel CP_MIN_CHKSUM_OFFSET == offsetof(f2fs_checkpoint,
// sit_nat_version_bitmap); the checksum lives inside the CP payload area and
// must stay inside the 4 KB CP block.
inline constexpr uint32_t kCpHdrMinChecksumOffset = 452;
inline constexpr uint32_t kCpHdrMaxChecksumOffset = 4092;
inline constexpr uint32_t kCpAllocTypeCount = 6 * 8;
inline constexpr uint32_t kCpSegnoCount = 5 * 2;
inline constexpr uint32_t kCpBlkoffCount = 5 * 2;

// f2fs_nat_entry: 9 bytes, 455 entries per NAT block.
inline constexpr uint32_t kNatEntrySize = 9;
inline constexpr uint32_t kNatEntryPerBlock = kBlockSize / kNatEntrySize;  // 455
inline constexpr uint32_t kNatEntryVersion = 0;
inline constexpr uint32_t kNatEntryIno = 1;
inline constexpr uint32_t kNatEntryBlockAddr = 5;

// f2fs_sit_entry: 74 bytes, 55 entries per SIT block.
inline constexpr uint32_t kSitEntrySize = 74;
inline constexpr uint32_t kSitEntryPerBlock = kBlockSize / kSitEntrySize;  // 55
inline constexpr uint32_t kSitEntryVblocks = 0;       // uint16_t, 10 valid bits
inline constexpr uint32_t kSitEntryValidMap = 2;      // uint8_t[64]
inline constexpr uint32_t kSitEntryMtime = 66;        // uint64_t
inline constexpr uint32_t kSitVblocksMask = 0x3FF;
inline constexpr uint32_t kSitVblocksMax = 512;

// f2fs_node_footer: 24 bytes at the tail of every 4 KB node block.
inline constexpr uint32_t kNodeFooterSize = 24;
inline constexpr uint32_t kNodeFooterOffset = kBlockSize - kNodeFooterSize;
inline constexpr uint32_t kNfNid = 0;
inline constexpr uint32_t kNfIno = 4;
inline constexpr uint32_t kNfFlag = 8;
inline constexpr uint32_t kNfBlkaddr = 12;
inline constexpr uint32_t kNfNextBlkaddr = 16;
inline constexpr uint32_t kNfVersion = 20;

// Special NAT block addresses (a mapping with either value is not active).
inline constexpr uint32_t kNullAddr = 0;
inline constexpr uint32_t kNewAddr = 0xFFFFFFFF;

}  // namespace disk

// ---------------------------------------------------------------------------
// Result / error types
// ---------------------------------------------------------------------------

enum class ScanError {
  kOk = 0,
  kImageTooSmall,
  kReadFailed,
  kSuperblockMissing,
  kSuperblockMagic,
  kSuperblockGeometry,
  kSuperblockMismatch,
  kRegionOverflow,
  kRegionOverlap,
  kRegionOutOfImage,
  kCheckpointHeader,
  kCheckpointChecksumOffset,
  kCheckpointBitmapOverflow,
  kCheckpointCrc,
  kCheckpointSelection,
  kNatEntryOutOfMain,
  kNatRootMissing,
  kNatConflict,
  kNatBlockCollision,
  kNodeFooterNid,
  kNodeChainOutOfBounds,
  kNodeChainLoop,
  kSitVblocksOverflow,
};

const char* scan_error_name(ScanError error) noexcept;

// Validated superblock geometry.
struct Geometry {
  uint32_t segment_count = 0;
  uint32_t segment_count_ckpt = 0;
  uint32_t segment_count_sit = 0;
  uint32_t segment_count_nat = 0;
  uint32_t segment_count_ssa = 0;
  uint32_t segment_count_main = 0;
  uint32_t cp_blkaddr = 0;
  uint32_t sit_blkaddr = 0;
  uint32_t nat_blkaddr = 0;
  uint32_t ssa_blkaddr = 0;
  uint32_t main_blkaddr = 0;
  uint32_t root_ino = 0;
  uint32_t node_ino = 0;
  uint32_t meta_ino = 0;
  uint64_t total_blocks = 0;
  uint64_t main_blocks = 0;
};

// The checkpoint selected as active after validation.
struct ActiveCheckpoint {
  uint64_t checkpoint_ver = 0;
  uint32_t block_index = 0;  // block address of the CP header inside the image
  uint64_t user_block_count = 0;
  uint64_t valid_block_count = 0;
  uint32_t valid_inode_count = 0;
  uint32_t checksum_offset = 0;
};

struct ScanResult {
  ScanError error = ScanError::kOk;
  std::string message;
  Geometry geometry;
  ActiveCheckpoint checkpoint;
  uint64_t active_nat_entries = 0;
  uint64_t audited_node_blocks = 0;

  explicit operator bool() const noexcept { return error == ScanError::kOk; }
};

// Source of raw image bytes.  Reads must return exactly the requested number
// of bytes or fail; offsets are absolute byte offsets into the image.
using ReadCallback =
    std::function<bool(uint64_t offset, uint8_t* dst, uint32_t size)>;

// Scan an image fully resident in memory.
ScanResult scan(const uint8_t* data, std::size_t size);

// Scan an image through a read callback (streaming / embedded block device).
ScanResult scan(ReadCallback read, uint64_t image_size);

// Reflected IEEE CRC-32 (polynomial 0xEDB88320, matching Linux crc32_le()).
// F2FS feeds it the magic 0xF2F52010 as the running seed and does not XOR the
// final value.
uint32_t crc32(uint32_t seed, const uint8_t* data, std::size_t size) noexcept;

}  // namespace f2fsscan

#endif  // F2FSSCAN_F2FSSCAN_H
