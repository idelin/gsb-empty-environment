#ifndef NILFS2_AUDIT_AUDIT_HPP
#define NILFS2_AUDIT_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nilfs2_audit {

inline constexpr std::uint16_t kNilfs2SuperblockMagic = 0x3434U;
inline constexpr std::uint32_t kNilfs2SegmentSummaryMagic = 0x1eaffa11U;
inline constexpr std::uint64_t kNilfs2PrimarySuperblockOffset = 1024U;
inline constexpr std::uint64_t kNilfs2SecondarySuperblockAlignment = 4096U;
inline constexpr std::uint32_t kNilfs2MinBlockSize = 1024U;
inline constexpr std::uint32_t kNilfs2MaxBlockSize = 65536U;
inline constexpr std::uint64_t kNilfs2NilSegment = UINT64_MAX;

inline constexpr std::uint64_t kNilfs2DatInode = 3U;
inline constexpr std::uint64_t kNilfs2CpfileInode = 4U;
inline constexpr std::uint64_t kNilfs2SufileInode = 5U;
inline constexpr std::uint64_t kNilfs2IfileInode = 6U;

enum class Severity {
  warning,
  error
};

enum class Code {
  io_error,
  input_too_small,
  primary_superblock_missing,
  secondary_superblock_missing,
  bad_superblock_magic,
  bad_superblock_size,
  bad_superblock_crc,
  invalid_block_size,
  zero_blocks_per_segment,
  zero_segments,
  superblock_geometry_overflow,
  physical_capacity_exceeded,
  invalid_first_data_block,
  invalid_last_checkpoint,
  invalid_last_pseg,
  superblock_geometry_conflict,
  device_size_mismatch,
  invalid_segment_start,
  missing_segment_summary,
  bad_segment_summary_magic,
  bad_segment_summary_size,
  bad_segment_summary_crc,
  segment_blocks_overflow,
  segment_summary_overflow,
  segment_finfo_overflow,
  segment_finfo_count,
  segment_payload_overflow,
  segment_chain_loop,
  segment_chain_too_long,
  invalid_segment_next,
  virtual_block_conflict,
  btree_depth_exceeded,
  btree_node_out_of_range,
  btree_node_loop,
  btree_shared_node,
  btree_key_out_of_order,
  btree_child_count,
  btree_level_mismatch,
  btree_malformed,
  block_overlap,
  audit_limit_exceeded
};

const char* code_name(Code code) noexcept;
const char* severity_name(Severity severity) noexcept;

struct Diagnostic {
  Code code = Code::io_error;
  Severity severity = Severity::error;
  std::uint64_t offset = 0;
  std::uint64_t block = 0;
  std::string message;
};

struct SuperblockInfo {
  bool present = false;
  bool magic_ok = false;
  bool crc_ok = false;
  bool geometry_ok = false;
  std::uint64_t offset = 0;
  std::uint32_t revision = 0;
  std::uint16_t minor_revision = 0;
  std::uint16_t bytes = 0;
  std::uint32_t crc_seed = 0;
  std::uint32_t crc_stored = 0;
  std::uint32_t crc_computed = 0;
  std::uint32_t log_block_size = 0;
  std::uint64_t block_size = 0;
  std::uint64_t nsegments = 0;
  std::uint64_t device_size = 0;
  std::uint64_t first_data_block = 0;
  std::uint32_t blocks_per_segment = 0;
  std::uint64_t last_cno = 0;
  std::uint64_t last_pseg = 0;
  std::uint64_t last_seq = 0;
  std::uint64_t total_blocks = 0;
};

struct SegmentSummaryInfo {
  std::uint64_t block = 0;
  std::uint64_t segment_number = 0;
  std::uint64_t next = 0;
  std::uint64_t sequence = 0;
  std::uint64_t checkpoint = 0;
  std::uint32_t nblocks = 0;
  std::uint32_t nfinfo = 0;
  std::uint32_t sumbytes = 0;
  std::uint32_t stored_crc = 0;
  std::uint32_t computed_crc = 0;
  bool crc_ok = false;
};

enum class ClaimSource {
  primary_superblock,
  secondary_superblock,
  segment_summary,
  payload
};

struct BlockClaim {
  std::uint64_t physical_block = 0;
  std::uint64_t block_count = 1;
  std::uint64_t owner_inode = 0;
  std::uint64_t virtual_block = 0;
  ClaimSource source = ClaimSource::payload;
  std::string label;
};

struct BlockConflict {
  std::uint64_t physical_block = 0;
  std::vector<BlockClaim> claims;
};

struct BtreeNodeInfo {
  std::uint64_t block = 0;
  std::uint64_t owner_inode = 0;
  std::uint64_t virtual_block = 0;
  std::uint8_t flags = 0;
  std::uint8_t level = 0;
  std::uint16_t nchildren = 0;
  bool root = false;
  std::vector<std::uint64_t> keys;
  std::vector<std::uint64_t> pointers;
};

struct MetadataFileInfo {
  std::uint64_t inode = 0;
  std::uint64_t blocks = 0;
  std::uint64_t btree_nodes = 0;
  std::uint64_t direct_blocks = 0;
};

struct Options {
  std::uint64_t max_btree_level = 7;
  std::uint64_t max_btree_nodes = 1000000;
  std::uint64_t max_segment_chain = 1000000;
  std::uint64_t max_summary_bytes = 64U * 1024U * 1024U;
  bool verify_superblock_crc = true;
  bool verify_segment_crc = true;
  bool verify_secondary_superblock = true;
  bool allow_absolute_btree_pointers = true;
};

struct Report {
  std::vector<Diagnostic> diagnostics;
  SuperblockInfo primary;
  SuperblockInfo secondary;
  std::vector<SegmentSummaryInfo> segments;
  std::vector<BlockClaim> claims;
  std::vector<BlockConflict> block_conflicts;
  std::vector<BtreeNodeInfo> btree_nodes;
  std::vector<MetadataFileInfo> metadata_files;

  bool valid() const noexcept;
  bool has(Code code) const noexcept;
  std::size_t count(Severity severity) const noexcept;
};

std::uint32_t crc32_le(std::uint32_t seed, const void* data, std::size_t size);

Report audit(const void* image, std::size_t image_size, const Options& options = {});
Report audit(const std::vector<std::uint8_t>& image, const Options& options = {});
Report audit_file(const std::string& path, const Options& options = {});

Report detect_block_overlaps(const std::vector<BlockClaim>& claims,
                             const Options& options = {});

}  // namespace nilfs2_audit

#endif
