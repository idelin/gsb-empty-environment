#include "f2fsscan/f2fsscan.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <limits>
#include <unordered_map>
#include <unordered_set>

namespace f2fsscan {
namespace {

using Block = std::array<uint8_t, disk::kBlockSize>;

// ---------------------------------------------------------------------------
// Little-endian field readers (explicit so both endiannesses are supported).
// ---------------------------------------------------------------------------

uint16_t rd_u16(const uint8_t* p) {
  return static_cast<uint16_t>(
      static_cast<uint16_t>(p[0]) |
      static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8));
}

uint32_t rd_u32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) |
         static_cast<uint32_t>(static_cast<uint32_t>(p[1]) << 8) |
         static_cast<uint32_t>(static_cast<uint32_t>(p[2]) << 16) |
         static_cast<uint32_t>(static_cast<uint32_t>(p[3]) << 24);
}

uint64_t rd_u64(const uint8_t* p) {
  uint64_t value = 0;
  for (int i = 7; i >= 0; --i) {
    value = (value << 8) | static_cast<uint64_t>(p[i]);
  }
  return value;
}

// ---------------------------------------------------------------------------
// Image source: turns the user-supplied callback into bounded block reads.
// ---------------------------------------------------------------------------

class ImageReader {
 public:
  ImageReader(ReadCallback read_cb, uint64_t image_size)
      : read_cb_(std::move(read_cb)), image_size_(image_size) {}

  uint64_t size() const noexcept { return image_size_; }

  bool read(uint64_t offset, uint8_t* dst, uint32_t size) const {
    if (size == 0) return true;
    if (offset > image_size_ ||
        static_cast<uint64_t>(size) > image_size_ - offset) {
      return false;
    }
    return read_cb_(offset, dst, size);
  }

  bool read_block(uint32_t block_addr, Block& out) const {
    const uint64_t byte_offset =
        static_cast<uint64_t>(block_addr) * disk::kBlockSize;
    return read(byte_offset, out.data(), disk::kBlockSize);
  }

 private:
  ReadCallback read_cb_;
  uint64_t image_size_;
};

ScanResult fail(ScanError error, std::string message) {
  ScanResult result;
  result.error = error;
  result.message = std::move(message);
  return result;
}

uint64_t blocks_to_bytes(uint32_t blocks) {
  return static_cast<uint64_t>(blocks) * disk::kBlockSize;
}

uint32_t segment_blocks(uint32_t segments) {
  return segments * disk::kBlocksPerSegment;
}

std::string hex32(uint32_t value) {
  char buffer[16];
  std::snprintf(buffer, sizeof(buffer), "%08X", value);
  return std::string(buffer);
}

}  // namespace

// Reflected IEEE CRC-32 matching Linux crc32_le()/zlib crc32().  F2FS feeds
// the superblock magic in as the running seed and keeps the final value, so
// the only XOR is the seed supplied by the caller.  The 256-entry table is
// generated once on first use and is the standard reflected polynomial.
namespace {

struct CrcTable {
  uint32_t entries[256];

  constexpr CrcTable() : entries{} {
    for (uint32_t n = 0; n < 256U; ++n) {
      uint32_t crc = n;
      for (int k = 0; k < 8; ++k) {
        crc = (crc & 1U) != 0U ? (crc >> 1) ^ 0xEDB88320U : crc >> 1;
      }
      entries[n] = crc;
    }
  }
};

}  // namespace

uint32_t crc32(uint32_t seed, const uint8_t* data, std::size_t size) noexcept {
  static constexpr CrcTable kTable;
  uint32_t crc = seed;
  for (std::size_t i = 0; i < size; ++i) {
    const uint32_t index =
        (crc ^ static_cast<uint32_t>(data[i])) & 0xFFU;
    crc = (crc >> 8) ^ kTable.entries[index];
  }
  return crc;
}

namespace {

// ---------------------------------------------------------------------------
// Superblock
// ---------------------------------------------------------------------------

struct RawSuperblock {
  uint32_t magic;
  uint16_t log_sectorsize;
  uint16_t log_sectors_per_block;
  uint16_t log_blocks_per_seg;
  uint32_t segment_count;
  uint32_t segment_count_ckpt;
  uint32_t segment_count_sit;
  uint32_t segment_count_nat;
  uint32_t segment_count_ssa;
  uint32_t segment_count_main;
  uint32_t cp_blkaddr;
  uint32_t sit_blkaddr;
  uint32_t nat_blkaddr;
  uint32_t ssa_blkaddr;
  uint32_t main_blkaddr;
  uint32_t root_ino;
  uint32_t node_ino;
  uint32_t meta_ino;
  uint64_t volume_length;
};

bool read_superblock(const ImageReader& reader, uint64_t byte_offset,
                     RawSuperblock& sb, std::string& error_message) {
  Block block{};
  if (!reader.read(byte_offset, block.data(), disk::kSuperSize)) {
    error_message = "superblock at byte offset " +
                    std::to_string(byte_offset) + " is not fully readable";
    return false;
  }
  sb.magic = rd_u32(&block[disk::kSbMagic]);
  sb.log_sectorsize = rd_u16(&block[disk::kSbLogSectorsize]);
  sb.log_sectors_per_block = rd_u16(&block[disk::kSbLogSectorsPerBlock]);
  sb.log_blocks_per_seg = rd_u16(&block[disk::kSbLogBlocksPerSeg]);
  sb.segment_count = rd_u32(&block[disk::kSbSegmentCount]);
  sb.segment_count_ckpt = rd_u32(&block[disk::kSbSegmentCountCkpt]);
  sb.segment_count_sit = rd_u32(&block[disk::kSbSegmentCountSit]);
  sb.segment_count_nat = rd_u32(&block[disk::kSbSegmentCountNat]);
  sb.segment_count_ssa = rd_u32(&block[disk::kSbSegmentCountSsa]);
  sb.segment_count_main = rd_u32(&block[disk::kSbSegmentCountMain]);
  sb.cp_blkaddr = rd_u32(&block[disk::kSbCpBlkaddr]);
  sb.sit_blkaddr = rd_u32(&block[disk::kSbSitBlkaddr]);
  sb.nat_blkaddr = rd_u32(&block[disk::kSbNatBlkaddr]);
  sb.ssa_blkaddr = rd_u32(&block[disk::kSbSsaBlkaddr]);
  sb.main_blkaddr = rd_u32(&block[disk::kSbMainBlkaddr]);
  sb.root_ino = rd_u32(&block[disk::kSbRootIno]);
  sb.node_ino = rd_u32(&block[disk::kSbNodeIno]);
  sb.meta_ino = rd_u32(&block[disk::kSbMetaIno]);
  sb.volume_length = rd_u64(&block[disk::kSbVolumeLength]);
  return true;
}

ScanResult validate_superblocks(const ImageReader& reader, Geometry& geo) {
  RawSuperblock primary{};
  RawSuperblock backup{};
  std::string read_error;
  if (!read_superblock(reader, disk::kSuper1Offset, primary, read_error) ||
      !read_superblock(reader, disk::kSuper2Offset, backup, read_error)) {
    return fail(ScanError::kSuperblockMissing, read_error);
  }

  if (primary.magic != disk::kMagic || backup.magic != disk::kMagic) {
    return fail(ScanError::kSuperblockMagic,
                "invalid F2FS magic: primary=0x" + hex32(primary.magic) +
                    " backup=0x" + hex32(backup.magic));
  }

  const RawSuperblock& sb = primary;
  if (sb.log_sectorsize != disk::kLogSectorSize ||
      sb.log_sectors_per_block != disk::kLogSectorsPerBlock ||
      sb.log_blocks_per_seg != disk::kLogBlocksPerSegment) {
    return fail(ScanError::kSuperblockGeometry,
                "unsupported block geometry: log_sectorsize=" +
                    std::to_string(sb.log_sectorsize) +
                    " log_sectors_per_block=" +
                    std::to_string(sb.log_sectors_per_block) +
                    " log_blocks_per_seg=" +
                    std::to_string(sb.log_blocks_per_seg));
  }

  if (sb.root_ino != disk::kRootIno || sb.node_ino != disk::kNodeIno ||
      sb.meta_ino != disk::kMetaIno) {
    return fail(ScanError::kSuperblockGeometry,
                "reserved inode numbers are invalid (root=" +
                    std::to_string(sb.root_ino) + " node=" +
                    std::to_string(sb.node_ino) + " meta=" +
                    std::to_string(sb.meta_ino) + ")");
  }

  if (sb.segment_count_ckpt < 2 || sb.segment_count_sit == 0 ||
      sb.segment_count_nat == 0 || sb.segment_count_ssa == 0 ||
      sb.segment_count_main == 0 || sb.segment_count == 0) {
    return fail(ScanError::kSuperblockGeometry,
                "a metadata/main segment count is zero or the checkpoint "
                "area is smaller than two segments");
  }

  // All region arithmetic stays in uint64_t so a malicious 32-bit geometry
  // cannot wrap around the block address space.
  const uint64_t cp_end =
      static_cast<uint64_t>(sb.cp_blkaddr) +
      segment_blocks(sb.segment_count_ckpt);
  const uint64_t sit_end =
      static_cast<uint64_t>(sb.sit_blkaddr) +
      segment_blocks(sb.segment_count_sit);
  const uint64_t nat_end =
      static_cast<uint64_t>(sb.nat_blkaddr) +
      segment_blocks(sb.segment_count_nat);
  const uint64_t ssa_end =
      static_cast<uint64_t>(sb.ssa_blkaddr) +
      segment_blocks(sb.segment_count_ssa);
  const uint64_t main_end =
      static_cast<uint64_t>(sb.main_blkaddr) +
      segment_blocks(sb.segment_count_main);

  const uint64_t max_block_address =
      static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()) + 1ULL;
  for (uint64_t end : {cp_end, sit_end, nat_end, ssa_end, main_end}) {
    if (end > max_block_address) {
      return fail(ScanError::kRegionOverflow,
                  "metadata region end address exceeds the 32-bit block "
                  "address space");
    }
  }

  // The five physical regions must be strictly ordered and tightly adjacent,
  // which simultaneously proves they never overlap one another.
  if (sb.cp_blkaddr == 0 ||
      static_cast<uint64_t>(sb.sit_blkaddr) != cp_end ||
      static_cast<uint64_t>(sb.nat_blkaddr) != sit_end ||
      static_cast<uint64_t>(sb.ssa_blkaddr) != nat_end ||
      static_cast<uint64_t>(sb.main_blkaddr) != ssa_end) {
    return fail(ScanError::kRegionOverlap,
                "cp/sit/nat/ssa/main regions are not strictly adjacent in "
                "the required order");
  }

  const uint64_t counted_segments =
      static_cast<uint64_t>(sb.segment_count_ckpt) +
      static_cast<uint64_t>(sb.segment_count_sit) +
      static_cast<uint64_t>(sb.segment_count_nat) +
      static_cast<uint64_t>(sb.segment_count_ssa) +
      static_cast<uint64_t>(sb.segment_count_main);
  if (counted_segments != static_cast<uint64_t>(sb.segment_count) + 1ULL) {
    return fail(ScanError::kSuperblockGeometry,
                "segment_count does not match the five region segments plus "
                "the superblock segment");
  }

  const uint64_t total_blocks = main_end;
  if (blocks_to_bytes(sb.cp_blkaddr) > reader.size() ||
      total_blocks > reader.size() / disk::kBlockSize) {
    return fail(ScanError::kRegionOutOfImage,
                "declared geometry (" + std::to_string(total_blocks) +
                    " blocks) does not fit inside the image (" +
                    std::to_string(reader.size() / disk::kBlockSize) +
                    " blocks)");
  }

  // Primary/backup superblocks must agree on every geometry field.
  const bool same_geometry =
      primary.log_sectorsize == backup.log_sectorsize &&
      primary.log_sectors_per_block == backup.log_sectors_per_block &&
      primary.log_blocks_per_seg == backup.log_blocks_per_seg &&
      primary.segment_count == backup.segment_count &&
      primary.segment_count_ckpt == backup.segment_count_ckpt &&
      primary.segment_count_sit == backup.segment_count_sit &&
      primary.segment_count_nat == backup.segment_count_nat &&
      primary.segment_count_ssa == backup.segment_count_ssa &&
      primary.segment_count_main == backup.segment_count_main &&
      primary.cp_blkaddr == backup.cp_blkaddr &&
      primary.sit_blkaddr == backup.sit_blkaddr &&
      primary.nat_blkaddr == backup.nat_blkaddr &&
      primary.ssa_blkaddr == backup.ssa_blkaddr &&
      primary.main_blkaddr == backup.main_blkaddr &&
      primary.root_ino == backup.root_ino &&
      primary.node_ino == backup.node_ino &&
      primary.meta_ino == backup.meta_ino &&
      primary.volume_length == backup.volume_length;
  if (!same_geometry) {
    return fail(ScanError::kSuperblockMismatch,
                "primary and backup superblock geometry fields differ");
  }

  geo.segment_count = sb.segment_count;
  geo.segment_count_ckpt = sb.segment_count_ckpt;
  geo.segment_count_sit = sb.segment_count_sit;
  geo.segment_count_nat = sb.segment_count_nat;
  geo.segment_count_ssa = sb.segment_count_ssa;
  geo.segment_count_main = sb.segment_count_main;
  geo.cp_blkaddr = sb.cp_blkaddr;
  geo.sit_blkaddr = sb.sit_blkaddr;
  geo.nat_blkaddr = sb.nat_blkaddr;
  geo.ssa_blkaddr = sb.ssa_blkaddr;
  geo.main_blkaddr = sb.main_blkaddr;
  geo.root_ino = sb.root_ino;
  geo.node_ino = sb.node_ino;
  geo.meta_ino = sb.meta_ino;
  geo.total_blocks = total_blocks;
  geo.main_blocks = segment_blocks(sb.segment_count_main);
  return {};
}

// ---------------------------------------------------------------------------
// Checkpoint
// ---------------------------------------------------------------------------

struct CheckpointInfo {
  Block raw{};
  uint32_t block_index = 0;
  uint64_t version = 0;
  uint64_t user_block_count = 0;
  uint64_t valid_block_count = 0;
  uint32_t valid_inode_count = 0;
  uint32_t checksum_offset = 0;
  bool valid = false;
  ScanError error = ScanError::kOk;
  std::string error_message;
};

CheckpointInfo parse_checkpoint(const ImageReader& reader,
                                uint32_t block_addr,
                                const Geometry& geo) {
  CheckpointInfo cp;
  cp.block_index = block_addr;
  if (!reader.read_block(block_addr, cp.raw)) {
    cp.error = ScanError::kReadFailed;
    cp.error_message =
        "checkpoint block " + std::to_string(block_addr) + " is unreadable";
    return cp;
  }

  const uint8_t* base = cp.raw.data();
  cp.version = rd_u64(base + disk::kCpCheckpointVer);
  cp.user_block_count = rd_u64(base + disk::kCpUserBlockCount);
  cp.valid_block_count = rd_u64(base + disk::kCpValidBlockCount);
  cp.valid_inode_count = rd_u32(base + disk::kCpValidInodeCount);
  cp.checksum_offset = rd_u32(base + disk::kCpChecksumOffset);

  auto reject = [&](ScanError error, std::string message) {
    cp.error = error;
    cp.error_message = std::move(message);
    return cp;
  };

  if (cp.user_block_count != geo.main_blocks) {
    return reject(ScanError::kCheckpointHeader,
                  "checkpoint user_block_count (" +
                      std::to_string(cp.user_block_count) +
                      ") does not match main area block count (" +
                      std::to_string(geo.main_blocks) + ")");
  }
  if (cp.valid_block_count > cp.user_block_count) {
    return reject(ScanError::kCheckpointHeader,
                  "checkpoint valid_block_count exceeds user_block_count");
  }
  if (static_cast<uint64_t>(cp.valid_inode_count) > cp.user_block_count) {
    return reject(ScanError::kCheckpointHeader,
                  "checkpoint valid_inode_count exceeds user_block_count");
  }

  const uint32_t cksum = cp.checksum_offset;
  if (cksum < disk::kCpHdrMinChecksumOffset ||
      cksum > disk::kCpHdrMaxChecksumOffset || (cksum % 4U) != 0U) {
    return reject(ScanError::kCheckpointChecksumOffset,
                  "checksum_offset " + std::to_string(cksum) +
                      " must be 4-byte aligned and within [" +
                      std::to_string(disk::kCpHdrMinChecksumOffset) + ", " +
                      std::to_string(disk::kCpHdrMaxChecksumOffset) + "]");
  }

  // alloc_type[] entries must name a known allocation policy.
  for (uint32_t i = 0; i < disk::kCpAllocTypeCount; ++i) {
    const uint8_t alloc_type = base[disk::kCpAllocType + i];
    if (alloc_type > 2U) {
      return reject(ScanError::kCheckpointHeader,
                    "checkpoint alloc_type[" + std::to_string(i) +
                        "]=" + std::to_string(alloc_type) + " is out of range");
    }
  }

  // Current segment numbers must reference segments inside the main area.
  for (uint32_t i = 0; i < disk::kCpSegnoCount; ++i) {
    const uint32_t node_segno =
        rd_u32(base + disk::kCpCurNodeSegno + i * 4U);
    const uint32_t data_segno =
        rd_u32(base + disk::kCpCurDataSegno + i * 4U);
    if (node_segno >= geo.segment_count_main ||
        data_segno >= geo.segment_count_main) {
      return reject(ScanError::kCheckpointHeader,
                    "checkpoint current segment number escapes the main area");
    }
  }

  // Block offsets are constrained to one segment (0..511).
  for (uint32_t i = 0; i < disk::kCpBlkoffCount; ++i) {
    const uint32_t node_off =
        rd_u32(base + disk::kCpCurNodeBlkoff + i * 4U);
    const uint32_t data_off =
        rd_u32(base + disk::kCpCurDataBlkoff + i * 4U);
    if (node_off >= disk::kBlocksPerSegment ||
        data_off >= disk::kBlocksPerSegment) {
      return reject(ScanError::kCheckpointHeader,
                    "checkpoint current block offset escapes its segment");
    }
  }

  // The NAT/SIT/SSA validity bitmaps live in [452, checksum_offset).  Each
  // bitmap is 6 * uint32_t == 24 bytes (one dword per active log pair).
  const uint32_t bitmap_bytes = 3U * 6U * 4U;
  if (disk::kCpReserved + bitmap_bytes > cksum) {
    return reject(ScanError::kCheckpointBitmapOverflow,
                  "checkpoint validity bitmaps overflow checksum_offset");
  }

  const uint32_t stored_crc = rd_u32(base + cksum);
  const uint32_t actual_crc =
      crc32(disk::kMagic, base, static_cast<std::size_t>(cksum));
  if (stored_crc != actual_crc) {
    return reject(ScanError::kCheckpointCrc,
                  "checkpoint CRC32 mismatch at block " +
                      std::to_string(block_addr) + ": stored=0x" +
                      hex32(stored_crc) + " computed=0x" + hex32(actual_crc));
  }

  cp.valid = true;
  return cp;
}

ScanResult select_checkpoint(const ImageReader& reader, const Geometry& geo,
                             ActiveCheckpoint& active) {
  // Two consecutive segments hold CP1 and CP2 (one header block each).
  const uint32_t cp1_addr = geo.cp_blkaddr;
  const uint32_t cp2_addr = geo.cp_blkaddr + disk::kBlocksPerSegment;

  CheckpointInfo cp1 = parse_checkpoint(reader, cp1_addr, geo);
  CheckpointInfo cp2 = parse_checkpoint(reader, cp2_addr, geo);

  if (!cp1.valid && !cp2.valid) {
    return fail(ScanError::kCheckpointSelection,
                "both checkpoint copies are rejected; first error: " +
                    cp1.error_message);
  }
  if (!cp1.valid || !cp2.valid) {
    // One corrupt copy still leaves a single authoritative checkpoint, which
    // mirrors the kernel recovery path selecting the surviving copy.
    const CheckpointInfo& survivor = cp1.valid ? cp1 : cp2;
    active.checkpoint_ver = survivor.version;
    active.block_index = survivor.block_index;
    active.user_block_count = survivor.user_block_count;
    active.valid_block_count = survivor.valid_block_count;
    active.valid_inode_count = survivor.valid_inode_count;
    active.checksum_offset = survivor.checksum_offset;
    return {};
  }

  if (cp1.version == cp2.version) {
    // Compare the checkpoint header (including its checksum) while skipping
    // the backup-superblock window [1024, 5120) that only exists inside CP1's
    // block; that area is superblock storage, not checkpoint content.
    const std::size_t comparable =
        static_cast<std::size_t>(cp1.checksum_offset) + sizeof(uint32_t);
    const std::size_t prefix =
        comparable < 1024U ? comparable : static_cast<std::size_t>(1024U);
    bool conflicts =
        std::memcmp(cp1.raw.data(), cp2.raw.data(), prefix) != 0;
    if (!conflicts && comparable > 5120U) {
      const std::size_t suffix_len = comparable - static_cast<std::size_t>(5120U);
      conflicts = std::memcmp(cp1.raw.data() + 5120U, cp2.raw.data() + 5120U,
                              suffix_len) != 0;
    }
    if (conflicts) {
      return fail(ScanError::kCheckpointSelection,
                  "checkpoint copies share checkpoint_ver but contain "
                  "conflicting data");
    }
  }

  const CheckpointInfo& chosen =
      cp1.version >= cp2.version ? cp1 : cp2;
  active.checkpoint_ver = chosen.version;
  active.block_index = chosen.block_index;
  active.user_block_count = chosen.user_block_count;
  active.valid_block_count = chosen.valid_block_count;
  active.valid_inode_count = chosen.valid_inode_count;
  active.checksum_offset = chosen.checksum_offset;
  return {};
}

// ---------------------------------------------------------------------------
// NAT / node footer / SIT
// ---------------------------------------------------------------------------

struct NatRecord {
  uint32_t version;
  uint32_t ino;
  uint32_t block_addr;
};

bool is_active_nat_addr(uint32_t block_addr) {
  return block_addr != disk::kNullAddr && block_addr != disk::kNewAddr;
}

bool in_main_area(uint32_t block_addr, const Geometry& geo) {
  return block_addr >= geo.main_blkaddr &&
         static_cast<uint64_t>(block_addr) <
             static_cast<uint64_t>(geo.main_blkaddr) + geo.main_blocks;
}

ScanResult audit_nat(const ImageReader& reader, const Geometry& geo,
                     std::unordered_map<uint32_t, NatRecord>& nat_map,
                     uint64_t& active_count) {
  const uint32_t nat_block_count = segment_blocks(geo.segment_count_nat);

  // nid indexing follows the kernel formula: the last block of every NAT
  // segment is a version bitmap and still consumes a block number, so it is
  // skipped rather than parsed as entries.
  for (uint32_t block_off = 0; block_off < nat_block_count; ++block_off) {
    if ((block_off % disk::kBlocksPerSegment) ==
        disk::kBlocksPerSegment - 1U) {
      continue;
    }
    const uint32_t block_addr = geo.nat_blkaddr + block_off;
    Block block{};
    if (!reader.read_block(block_addr, block)) {
      return fail(ScanError::kReadFailed,
                  "NAT block " + std::to_string(block_addr) +
                      " is unreadable");
    }

    const uint32_t segno = block_off / disk::kBlocksPerSegment;
    const uint32_t index_in_segment = block_off % disk::kBlocksPerSegment;
    const uint64_t first_nid =
        static_cast<uint64_t>(segno) *
            (disk::kBlocksPerSegment - 1U) *
            disk::kNatEntryPerBlock +
        static_cast<uint64_t>(index_in_segment) *
            disk::kNatEntryPerBlock;

    for (uint32_t entry = 0; entry < disk::kNatEntryPerBlock; ++entry) {
      const uint8_t* p =
          &block[static_cast<std::size_t>(entry) * disk::kNatEntrySize];
      NatRecord record;
      record.version = p[disk::kNatEntryVersion];
      record.ino = rd_u32(p + disk::kNatEntryIno);
      record.block_addr = rd_u32(p + disk::kNatEntryBlockAddr);
      // f2fs nid_t is a 32-bit value, so the computed index wraps exactly the
      // same way the kernel indexes NAT entries.
      const uint32_t nid =
          static_cast<uint32_t>(first_nid + static_cast<uint64_t>(entry));

      if (!is_active_nat_addr(record.block_addr)) {
        continue;
      }
      if (!in_main_area(record.block_addr, geo)) {
        return fail(ScanError::kNatEntryOutOfMain,
                    "active NAT entry nid=" + std::to_string(nid) +
                        " points at block " +
                        std::to_string(record.block_addr) +
                        " outside the main area (metadata region overlap)");
      }

      auto existing = nat_map.find(nid);
      if (existing != nat_map.end()) {
        if (existing->second.version != record.version ||
            existing->second.block_addr != record.block_addr ||
            existing->second.ino != record.ino) {
          return fail(ScanError::kNatConflict,
                      "conflicting NAT entries for nid=" +
                          std::to_string(nid));
        }
        continue;
      }
      nat_map.emplace(nid, record);
      ++active_count;
    }
  }

  if (nat_map.find(geo.root_ino) == nat_map.end()) {
    return fail(ScanError::kNatRootMissing,
                "the active root inode nid=" +
                    std::to_string(geo.root_ino) +
                    " has no NAT mapping in the image");
  }

  // Two distinct active nids must never alias the same physical block: such
  // aliasing lets a crafted image turn one write into corruption of another
  // node chain.
  std::unordered_map<uint32_t, uint32_t> block_owner;
  block_owner.reserve(nat_map.size());
  for (const auto& item : nat_map) {
    const uint32_t nid = item.first;
    const uint32_t block_addr = item.second.block_addr;
    auto owner = block_owner.find(block_addr);
    if (owner != block_owner.end() && owner->second != nid) {
      return fail(ScanError::kNatBlockCollision,
                  "nid=" + std::to_string(nid) + " and nid=" +
                      std::to_string(owner->second) +
                      " both map to physical block " +
                      std::to_string(block_addr));
    }
    block_owner.emplace(block_addr, nid);
  }
  return {};
}

ScanResult audit_node_chains(
    const ImageReader& reader, const Geometry& geo,
    const std::unordered_map<uint32_t, NatRecord>& nat_map,
    uint64_t& audited_blocks) {
  for (const auto& item : nat_map) {
    const uint32_t nid = item.first;
    uint32_t current = item.second.block_addr;
    std::unordered_set<uint32_t> visited;

    while (true) {
      if (!in_main_area(current, geo)) {
        return fail(ScanError::kNodeChainOutOfBounds,
                    "node chain of nid=" + std::to_string(nid) +
                        " escapes to block " + std::to_string(current) +
                        " outside the main area");
      }
      if (!visited.insert(current).second) {
        return fail(ScanError::kNodeChainLoop,
                    "node chain of nid=" + std::to_string(nid) +
                        " contains a loop at block " +
                        std::to_string(current));
      }

      Block block{};
      if (!reader.read_block(current, block)) {
        return fail(ScanError::kReadFailed,
                    "node block " + std::to_string(current) +
                        " referenced by nid=" + std::to_string(nid) +
                        " is unreadable");
      }
      ++audited_blocks;

      const uint8_t* footer = &block[disk::kNodeFooterOffset];
      const uint32_t footer_nid = rd_u32(footer + disk::kNfNid);
      if (footer_nid != nid) {
        return fail(ScanError::kNodeFooterNid,
                    "node block " + std::to_string(current) +
                        " footer nid=" + std::to_string(footer_nid) +
                        " does not match NAT nid=" + std::to_string(nid));
      }

      const uint32_t next_blkaddr =
          rd_u32(footer + disk::kNfNextBlkaddr);
      if (next_blkaddr == disk::kNullAddr) {
        break;
      }
      if (next_blkaddr == disk::kNewAddr) {
        return fail(ScanError::kNodeChainOutOfBounds,
                    "node chain of nid=" + std::to_string(nid) +
                        " contains NEW_ADDR as next_blkaddr");
      }
      current = next_blkaddr;
    }
  }
  return {};
}

ScanResult audit_sit(const ImageReader& reader, const Geometry& geo) {
  const uint32_t sit_block_count = segment_blocks(geo.segment_count_sit);
  for (uint32_t block_off = 0; block_off < sit_block_count; ++block_off) {
    const uint32_t block_addr = geo.sit_blkaddr + block_off;
    Block block{};
    if (!reader.read_block(block_addr, block)) {
      return fail(ScanError::kReadFailed,
                  "SIT block " + std::to_string(block_addr) +
                      " is unreadable");
    }
    for (uint32_t entry = 0; entry < disk::kSitEntryPerBlock; ++entry) {
      const uint8_t* p =
          &block[static_cast<std::size_t>(entry) * disk::kSitEntrySize];
      const uint32_t vblocks =
          static_cast<uint32_t>(rd_u16(p + disk::kSitEntryVblocks)) &
          disk::kSitVblocksMask;
      if (vblocks > disk::kSitVblocksMax) {
        return fail(ScanError::kSitVblocksOverflow,
                    "SIT entry vblocks=" + std::to_string(vblocks) +
                        " at block " + std::to_string(block_addr) +
                        " entry " + std::to_string(entry) +
                        " exceeds the per-segment limit of 512");
      }
    }
  }
  return {};
}

}  // namespace

const char* scan_error_name(ScanError error) noexcept {
  switch (error) {
    case ScanError::kOk:
      return "ok";
    case ScanError::kImageTooSmall:
      return "image_too_small";
    case ScanError::kReadFailed:
      return "read_failed";
    case ScanError::kSuperblockMissing:
      return "superblock_missing";
    case ScanError::kSuperblockMagic:
      return "superblock_magic";
    case ScanError::kSuperblockGeometry:
      return "superblock_geometry";
    case ScanError::kSuperblockMismatch:
      return "superblock_mismatch";
    case ScanError::kRegionOverflow:
      return "region_overflow";
    case ScanError::kRegionOverlap:
      return "region_overlap";
    case ScanError::kRegionOutOfImage:
      return "region_out_of_image";
    case ScanError::kCheckpointHeader:
      return "checkpoint_header";
    case ScanError::kCheckpointChecksumOffset:
      return "checkpoint_checksum_offset";
    case ScanError::kCheckpointBitmapOverflow:
      return "checkpoint_bitmap_overflow";
    case ScanError::kCheckpointCrc:
      return "checkpoint_crc";
    case ScanError::kCheckpointSelection:
      return "checkpoint_selection";
    case ScanError::kNatEntryOutOfMain:
      return "nat_entry_out_of_main";
    case ScanError::kNatRootMissing:
      return "nat_root_missing";
    case ScanError::kNatConflict:
      return "nat_conflict";
    case ScanError::kNatBlockCollision:
      return "nat_block_collision";
    case ScanError::kNodeFooterNid:
      return "node_footer_nid";
    case ScanError::kNodeChainOutOfBounds:
      return "node_chain_out_of_bounds";
    case ScanError::kNodeChainLoop:
      return "node_chain_loop";
    case ScanError::kSitVblocksOverflow:
      return "sit_vblocks_overflow";
  }
  return "unknown";
}

ScanResult scan(ReadCallback read, uint64_t image_size) {
  if (!read) {
    return fail(ScanError::kReadFailed, "read callback is empty");
  }
  const uint64_t minimum_size =
      disk::kSuper2Offset + disk::kSuperSize;
  if (image_size < minimum_size) {
    return fail(ScanError::kImageTooSmall,
                "image is smaller than the second superblock copy (" +
                    std::to_string(minimum_size) + " bytes)");
  }

  const ImageReader reader(std::move(read), image_size);
  ScanResult result;

  ScanResult sb_result = validate_superblocks(reader, result.geometry);
  if (sb_result.error != ScanError::kOk) {
    return sb_result;
  }

  sb_result =
      select_checkpoint(reader, result.geometry, result.checkpoint);
  if (sb_result.error != ScanError::kOk) {
    return sb_result;
  }

  std::unordered_map<uint32_t, NatRecord> nat_map;
  sb_result = audit_nat(reader, result.geometry, nat_map,
                        result.active_nat_entries);
  if (sb_result.error != ScanError::kOk) {
    return sb_result;
  }

  sb_result = audit_node_chains(reader, result.geometry, nat_map,
                                result.audited_node_blocks);
  if (sb_result.error != ScanError::kOk) {
    return sb_result;
  }

  sb_result = audit_sit(reader, result.geometry);
  if (sb_result.error != ScanError::kOk) {
    return sb_result;
  }

  result.error = ScanError::kOk;
  return result;
}

ScanResult scan(const uint8_t* data, std::size_t size) {
  if (data == nullptr && size != 0) {
    return fail(ScanError::kReadFailed, "image data pointer is null");
  }
  ReadCallback reader = [data](uint64_t offset, uint8_t* dst,
                               uint32_t length) {
    std::memcpy(dst, data + offset, length);
    return true;
  };
  return scan(std::move(reader), static_cast<uint64_t>(size));
}

}  // namespace f2fsscan
