// Test-only helper that synthesizes minimal F2FS images in memory.
// The builder mirrors the on-disk offsets understood by the scanner and lets
// individual tests corrupt one field at a time.

#ifndef F2FSSCAN_TEST_IMAGE_BUILDER_H
#define F2FSSCAN_TEST_IMAGE_BUILDER_H

#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>

#include "f2fsscan/f2fsscan.h"

namespace f2fsscan {
namespace testutil {

inline void wr_u8(std::vector<uint8_t>& image, uint64_t offset, uint8_t v) {
  image[offset] = v;
}

inline void wr_u16(std::vector<uint8_t>& image, uint64_t offset,
                   uint16_t value) {
  image[offset] = static_cast<uint8_t>(value);
  image[offset + 1] = static_cast<uint8_t>(value >> 8);
}

inline void wr_u32(std::vector<uint8_t>& image, uint64_t offset,
                   uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    image[offset + static_cast<uint64_t>(i)] =
        static_cast<uint8_t>(value >> (8 * i));
  }
}

inline void wr_u64(std::vector<uint8_t>& image, uint64_t offset,
                   uint64_t value) {
  for (int i = 0; i < 8; ++i) {
    image[offset + static_cast<uint64_t>(i)] =
        static_cast<uint8_t>(value >> (8 * i));
  }
}

inline uint64_t block_byte(uint32_t block_addr) {
  return static_cast<uint64_t>(block_addr) * disk::kBlockSize;
}

class ImageBuilder {
 public:
  // Minimal geometry: 2 CP + 1 SIT + 1 NAT + 1 SSA + 2 main segments.
  static constexpr uint32_t kCpSegs = 2;
  static constexpr uint32_t kSitSegs = 1;
  static constexpr uint32_t kNatSegs = 1;
  static constexpr uint32_t kSsaSegs = 1;
  static constexpr uint32_t kMainSegs = 2;
  static constexpr uint32_t kTotalSegs =
      kCpSegs + kSitSegs + kNatSegs + kSsaSegs + kMainSegs + 1;
  // Value written into f2fs_super_block.segment_count (the SB segment itself
  // is excluded from the on-disk count).
  static constexpr uint32_t kSbSegmentCount =
      kCpSegs + kSitSegs + kNatSegs + kSsaSegs + kMainSegs - 1;
  static constexpr uint32_t kTotalBlocks =
      (kTotalSegs - 1) * disk::kBlocksPerSegment + 1;

  static constexpr uint32_t kCpAddr = 1;
  static constexpr uint32_t kSitAddr =
      kCpAddr + kCpSegs * disk::kBlocksPerSegment;
  static constexpr uint32_t kNatAddr =
      kSitAddr + kSitSegs * disk::kBlocksPerSegment;
  static constexpr uint32_t kSsaAddr =
      kNatAddr + kNatSegs * disk::kBlocksPerSegment;
  static constexpr uint32_t kMainAddr =
      kSsaAddr + kSsaSegs * disk::kBlocksPerSegment;

  static constexpr uint32_t kRootNodeAddr = kMainAddr;
  static constexpr uint32_t kDefaultChecksumOffset = 4092;

  std::vector<uint8_t> image_;

  ImageBuilder() : image_(static_cast<std::size_t>(kTotalBlocks) *
                          disk::kBlockSize, 0) {}

  std::vector<uint8_t>& bytes() { return image_; }
  const std::vector<uint8_t>& bytes() const { return image_; }

  void write_superblock(uint64_t byte_offset,
                        uint32_t cp_segs = kCpSegs,
                        uint32_t sit_segs = kSitSegs,
                        uint32_t nat_segs = kNatSegs,
                        uint32_t ssa_segs = kSsaSegs,
                        uint32_t main_segs = kMainSegs,
                        uint32_t cp_addr = kCpAddr,
                        uint32_t sit_addr = kSitAddr,
                        uint32_t nat_addr = kNatAddr,
                        uint32_t ssa_addr = kSsaAddr,
                        uint32_t main_addr = kMainAddr) {
    const uint32_t segment_count =
        cp_segs + sit_segs + nat_segs + ssa_segs + main_segs - 1;
    wr_u32(image_, byte_offset + disk::kSbMagic, disk::kMagic);
    wr_u16(image_, byte_offset + disk::kSbLogSectorsize,
           disk::kLogSectorSize);
    wr_u16(image_, byte_offset + disk::kSbLogSectorsPerBlock,
           disk::kLogSectorsPerBlock);
    wr_u16(image_, byte_offset + disk::kSbLogBlocksPerSeg,
           disk::kLogBlocksPerSegment);
    wr_u32(image_, byte_offset + disk::kSbSegmentCount, segment_count);
    wr_u32(image_, byte_offset + disk::kSbSegmentCountCkpt, cp_segs);
    wr_u32(image_, byte_offset + disk::kSbSegmentCountSit, sit_segs);
    wr_u32(image_, byte_offset + disk::kSbSegmentCountNat, nat_segs);
    wr_u32(image_, byte_offset + disk::kSbSegmentCountSsa, ssa_segs);
    wr_u32(image_, byte_offset + disk::kSbSegmentCountMain, main_segs);
    wr_u32(image_, byte_offset + disk::kSbCpBlkaddr, cp_addr);
    wr_u32(image_, byte_offset + disk::kSbSitBlkaddr, sit_addr);
    wr_u32(image_, byte_offset + disk::kSbNatBlkaddr, nat_addr);
    wr_u32(image_, byte_offset + disk::kSbSsaBlkaddr, ssa_addr);
    wr_u32(image_, byte_offset + disk::kSbMainBlkaddr, main_addr);
    wr_u32(image_, byte_offset + disk::kSbRootIno, disk::kRootIno);
    wr_u32(image_, byte_offset + disk::kSbNodeIno, disk::kNodeIno);
    wr_u32(image_, byte_offset + disk::kSbMetaIno, disk::kMetaIno);
    wr_u64(image_, byte_offset + disk::kSbVolumeLength,
           static_cast<uint64_t>(image_.size()));
  }

  void write_both_superblocks() {
    write_superblock(disk::kSuper1Offset);
    write_superblock(disk::kSuper2Offset);
  }

  void write_nat_entry(uint32_t nat_block_addr, uint32_t slot,
                       uint8_t version, uint32_t ino, uint32_t block_addr) {
    const uint64_t base =
        block_byte(nat_block_addr) +
        static_cast<uint64_t>(slot) * disk::kNatEntrySize;
    wr_u8(image_, base + disk::kNatEntryVersion, version);
    wr_u32(image_, base + disk::kNatEntryIno, ino);
    wr_u32(image_, base + disk::kNatEntryBlockAddr, block_addr);
  }

  void write_default_nat() {
    // The single NAT segment's block 511 is the version bitmap; block 0 holds
    // the first 455 nids, so nid 3 lands in slot 3.
    write_nat_entry(kNatAddr, disk::kRootIno, 1, disk::kRootIno,
                    kRootNodeAddr);
  }

  void write_node_footer(uint32_t node_block_addr, uint32_t nid,
                         uint32_t next_blkaddr = disk::kNullAddr) {
    const uint64_t footer =
        block_byte(node_block_addr) + disk::kNodeFooterOffset;
    wr_u32(image_, footer + disk::kNfNid, nid);
    wr_u32(image_, footer + disk::kNfIno, nid);
    wr_u32(image_, footer + disk::kNfFlag, 0);
    wr_u32(image_, footer + disk::kNfBlkaddr, node_block_addr);
    wr_u32(image_, footer + disk::kNfNextBlkaddr, next_blkaddr);
    wr_u32(image_, footer + disk::kNfVersion, 1);
  }

  void write_sit_entry(uint32_t sit_block_addr, uint32_t slot,
                       uint16_t vblocks) {
    const uint64_t base =
        block_byte(sit_block_addr) +
        static_cast<uint64_t>(slot) * disk::kSitEntrySize;
    wr_u16(image_, base + disk::kSitEntryVblocks, vblocks);
  }

  void write_default_sit() {
    // Segment 0 of the main area contains the audited root node block.
    write_sit_entry(kSitAddr, 0, 1);
  }

  void write_checkpoint(uint32_t cp_block_addr, uint64_t version,
                        uint32_t checksum_offset = kDefaultChecksumOffset,
                        bool fix_crc = true) {
    const uint64_t base = block_byte(cp_block_addr);
    wr_u64(image_, base + disk::kCpCheckpointVer, version);
    wr_u64(image_, base + disk::kCpUserBlockCount,
            static_cast<uint64_t>(kMainSegs) * disk::kBlocksPerSegment);
    wr_u64(image_, base + disk::kCpValidBlockCount, 1);
    wr_u32(image_, base + disk::kCpValidInodeCount, 1);
    wr_u32(image_, base + disk::kCpValidNodeCount, 1);
    wr_u32(image_, base + disk::kCpValidMetaCount, 0);
    wr_u32(image_, base + disk::kCpChecksumOffset, checksum_offset);
    if (fix_crc) {
      const uint32_t crc = crc32(
          disk::kMagic, image_.data() + base,
          static_cast<std::size_t>(checksum_offset));
      wr_u32(image_, base + checksum_offset, crc);
    }
  }

  void build_default() {
    write_both_superblocks();
    write_checkpoint(kCpAddr, 100);
    write_checkpoint(kCpAddr + disk::kBlocksPerSegment, 100);
    write_default_nat();
    write_node_footer(kRootNodeAddr, disk::kRootIno);
    write_default_sit();
  }

  ScanResult scan() const {
    return f2fsscan::scan(image_.data(), image_.size());
  }
};

}  // namespace testutil
}  // namespace f2fsscan

#endif  // F2FSSCAN_TEST_IMAGE_BUILDER_H
