#include "nilfs2_audit/audit.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nilfs2_audit {
namespace {

constexpr std::uint64_t kPrimarySuperblockOffset = 1024U;
constexpr std::uint64_t kSecondarySuperblockSize = 4096U;
constexpr std::size_t kSuperblockMagicOffset = 0x06U;
constexpr std::size_t kSuperblockBytesOffset = 0x08U;
constexpr std::size_t kSuperblockCrcSeedOffset = 0x0cU;
constexpr std::size_t kSuperblockCrcOffset = 0x10U;
constexpr std::size_t kSuperblockLogBlockSizeOffset = 0x14U;
constexpr std::size_t kSuperblockNsegmentsOffset = 0x18U;
constexpr std::size_t kSuperblockDeviceSizeOffset = 0x20U;
constexpr std::size_t kSuperblockFirstDataBlockOffset = 0x28U;
constexpr std::size_t kSuperblockBlocksPerSegmentOffset = 0x30U;
constexpr std::size_t kSuperblockLastCnoOffset = 0x38U;
constexpr std::size_t kSuperblockLastPsegOffset = 0x40U;
constexpr std::size_t kSuperblockLastSeqOffset = 0x48U;
constexpr std::size_t kSuperblockMinimumBytes = 0x50U;
constexpr std::size_t kSuperblockMaximumBytes = 4096U;

constexpr std::size_t kSegmentSummarySize = 64U;
constexpr std::size_t kSegmentSummarySumSumOffset = 0x04U;
constexpr std::size_t kSegmentSummaryMagicOffset = 0x08U;
constexpr std::size_t kSegmentSummaryBytesOffset = 0x0cU;
constexpr std::size_t kSegmentSummarySeqOffset = 0x10U;
constexpr std::size_t kSegmentSummaryNextOffset = 0x20U;
constexpr std::size_t kSegmentSummaryNblocksOffset = 0x28U;
constexpr std::size_t kSegmentSummaryNfinfoOffset = 0x2cU;
constexpr std::size_t kSegmentSummarySumbytesOffset = 0x30U;
constexpr std::size_t kSegmentSummaryCnoOffset = 0x38U;
constexpr std::size_t kFinfoSize = 24U;
constexpr std::size_t kBinfoSize = 16U;
constexpr std::size_t kBtreeHeaderSize = 8U;
constexpr std::size_t kBtreeExtraPadSize = 8U;
constexpr std::size_t kBtreeKeyPointerSize = 16U;
constexpr std::uint8_t kBtreeRootFlag = 0x01U;
constexpr std::size_t kMaxOverlapComparisons = 4000000U;

const std::array<std::uint32_t, 256>& crc_table() {
  static const std::array<std::uint32_t, 256> table = [] {
    std::array<std::uint32_t, 256> values{};
    for (std::uint32_t i = 0; i < values.size(); ++i) {
      std::uint32_t value = i;
      for (unsigned int bit = 0; bit < 8U; ++bit) {
        value = (value & 1U) != 0U ? (value >> 1U) ^ 0xedb88320U : value >> 1U;
      }
      values[i] = value;
    }
    return values;
  }();
  return table;
}

std::uint16_t read_u16(const std::uint8_t* data) {
  return static_cast<std::uint16_t>(data[0]) |
         static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[1]) << 8U);
}

std::uint32_t read_u32(const std::uint8_t* data) {
  return static_cast<std::uint32_t>(data[0]) |
         (static_cast<std::uint32_t>(data[1]) << 8U) |
         (static_cast<std::uint32_t>(data[2]) << 16U) |
         (static_cast<std::uint32_t>(data[3]) << 24U);
}

std::uint64_t read_u64(const std::uint8_t* data) {
  return static_cast<std::uint64_t>(read_u32(data)) |
         (static_cast<std::uint64_t>(read_u32(data + 4)) << 32U);
}

std::string hex_value(std::uint64_t value, unsigned int digits) {
  static const char kDigits[] = "0123456789abcdef";
  std::string result(digits, '0');
  for (unsigned int index = 0U; index < digits; ++index) {
    const unsigned int position = digits - index - 1U;
    result[position] = kDigits[value & 0x0fU];
    value >>= 4U;
  }
  return result;
}

bool checked_add(std::uint64_t left, std::uint64_t right, std::uint64_t& result) {
  if (left > std::numeric_limits<std::uint64_t>::max() - right) {
    return false;
  }
  result = left + right;
  return true;
}

bool checked_mul(std::uint64_t left, std::uint64_t right, std::uint64_t& result) {
  if (left != 0U && right > std::numeric_limits<std::uint64_t>::max() / left) {
    return false;
  }
  result = left * right;
  return true;
}

void add_diagnostic(Report& report, Code code, Severity severity,
                    std::uint64_t offset, std::uint64_t block,
                    std::string message) {
  Diagnostic diagnostic;
  diagnostic.code = code;
  diagnostic.severity = severity;
  diagnostic.offset = offset;
  diagnostic.block = block;
  diagnostic.message = std::move(message);
  report.diagnostics.push_back(std::move(diagnostic));
}

class ImageView {
 public:
  ImageView(const void* data, std::size_t size)
      : data_(static_cast<const std::uint8_t*>(data)), size_(size) {}

  std::uint64_t size() const noexcept {
    return static_cast<std::uint64_t>(size_);
  }

  bool read(std::uint64_t offset, void* destination, std::size_t length) const {
    if (length > size_) {
      return false;
    }
    if (offset > size_ - static_cast<std::uint64_t>(length)) {
      return false;
    }
    if (length != 0U) {
      std::memcpy(destination,
                  data_ + static_cast<std::size_t>(offset),
                  length);
    }
    return true;
  }

 private:
  const std::uint8_t* data_ = nullptr;
  std::size_t size_ = 0;
};

bool block_to_offset(const ImageView& image, std::uint64_t block,
                     std::uint64_t block_size, std::uint64_t& offset) {
  if (block_size == 0U || block > std::numeric_limits<std::uint64_t>::max() / block_size) {
    return false;
  }
  offset = block * block_size;
  return offset <= image.size();
}

std::uint64_t saturating_offset(std::uint64_t block, std::uint64_t block_size,
                                std::uint64_t local) {
  std::uint64_t offset = 0U;
  if (!checked_mul(block, block_size, offset) ||
      !checked_add(offset, local, offset)) {
    return std::numeric_limits<std::uint64_t>::max();
  }
  return offset;
}

SuperblockInfo parse_superblock(const ImageView& image, std::uint64_t offset,
                                bool primary, const Options& options,
                                Report& report) {
  SuperblockInfo info;
  info.offset = offset;
  info.present = true;

  std::array<std::uint8_t, kSuperblockMinimumBytes> header{};
  if (offset > image.size() ||
      image.size() - offset < header.size() ||
      !image.read(offset, header.data(), header.size())) {
    info.present = false;
    add_diagnostic(report,
                   primary ? Code::primary_superblock_missing
                           : Code::secondary_superblock_missing,
                   Severity::error, offset, offset / kPrimarySuperblockOffset,
                   primary ? "primary NILFS2 superblock is outside the image"
                           : "secondary NILFS2 superblock is outside the image");
    return info;
  }

  info.revision = read_u32(header.data());
  info.minor_revision = read_u16(header.data() + 0x04U);
  const std::uint16_t magic = read_u16(header.data() + kSuperblockMagicOffset);
  info.magic_ok = magic == kNilfs2SuperblockMagic;
  info.bytes = read_u16(header.data() + kSuperblockBytesOffset);
  info.crc_seed = read_u32(header.data() + kSuperblockCrcSeedOffset);
  info.crc_stored = read_u32(header.data() + kSuperblockCrcOffset);
  info.log_block_size = read_u32(header.data() + kSuperblockLogBlockSizeOffset);
  info.nsegments = read_u64(header.data() + kSuperblockNsegmentsOffset);
  info.device_size = read_u64(header.data() + kSuperblockDeviceSizeOffset);
  info.first_data_block = read_u64(header.data() + kSuperblockFirstDataBlockOffset);
  info.blocks_per_segment =
      read_u32(header.data() + kSuperblockBlocksPerSegmentOffset);
  info.last_cno = read_u64(header.data() + kSuperblockLastCnoOffset);
  info.last_pseg = read_u64(header.data() + kSuperblockLastPsegOffset);
  info.last_seq = read_u64(header.data() + kSuperblockLastSeqOffset);

  const std::string prefix = primary ? "primary superblock" : "secondary superblock";

  if (!info.magic_ok) {
    add_diagnostic(report, Code::bad_superblock_magic, Severity::error, offset,
                   0U,
                   prefix + " has magic 0x" + hex_value(magic, 4U) +
                       ", expected 0x3434");
  }

  bool size_ok = true;
  if (info.bytes < kSuperblockMinimumBytes ||
      info.bytes > kSuperblockMaximumBytes ||
      offset > image.size() ||
      static_cast<std::uint64_t>(info.bytes) > image.size() - offset) {
    size_ok = false;
    add_diagnostic(report, Code::bad_superblock_size, Severity::error, offset,
                   0U,
                   prefix + " declares invalid s_bytes=" +
                       std::to_string(info.bytes));
  }

  if (size_ok && options.verify_superblock_crc) {
    std::vector<std::uint8_t> bytes(info.bytes, 0U);
    if (!image.read(offset, bytes.data(), bytes.size())) {
      add_diagnostic(report, Code::io_error, Severity::error, offset, 0U,
                     "unable to read " + prefix + " for CRC verification");
    } else {
      std::fill(bytes.begin() + kSuperblockCrcOffset,
                bytes.begin() + kSuperblockCrcOffset + 4, 0U);
      info.crc_computed = crc32_le(info.crc_seed, bytes.data(), bytes.size());
      info.crc_ok = info.crc_computed == info.crc_stored;
      if (!info.crc_ok) {
        add_diagnostic(report, Code::bad_superblock_crc, Severity::error,
                       offset, 0U,
                       prefix + " CRC32 mismatch (stored=0x" +
                           hex_value(info.crc_stored, 8U) +
                           ", computed=0x" +
                           hex_value(info.crc_computed, 8U) +
                           ")");
      }
    }
  } else {
    info.crc_ok = !options.verify_superblock_crc;
  }

  bool block_size_ok = true;
  if (info.log_block_size > 6U) {
    block_size_ok = false;
    add_diagnostic(report, Code::invalid_block_size, Severity::error, offset,
                   0U,
                   prefix + " has unsupported s_log_block_size=" +
                       std::to_string(info.log_block_size));
  } else {
    info.block_size = std::uint64_t{1U}
                      << (info.log_block_size + 10U);
    if (info.block_size < kNilfs2MinBlockSize ||
        info.block_size > kNilfs2MaxBlockSize) {
      block_size_ok = false;
      add_diagnostic(report, Code::invalid_block_size, Severity::error, offset,
                     0U, prefix + " block size is outside [1024, 65536]");
    }
  }

  if (info.blocks_per_segment == 0U) {
    add_diagnostic(report, Code::zero_blocks_per_segment, Severity::error,
                   offset, 0U, prefix + " has s_blocks_per_segment=0");
  }
  if (info.nsegments == 0U) {
    add_diagnostic(report, Code::zero_segments, Severity::error, offset, 0U,
                   prefix + " has s_nsegments=0");
  }

  bool geometry_ok = info.magic_ok && size_ok && block_size_ok;
  if (info.blocks_per_segment != 0U && info.nsegments != 0U) {
    if (!checked_mul(info.nsegments, info.blocks_per_segment,
                     info.total_blocks)) {
      geometry_ok = false;
      add_diagnostic(report, Code::superblock_geometry_overflow,
                     Severity::error, offset, 0U,
                     prefix +
                         " s_nsegments * s_blocks_per_segment overflows 64 bits");
    } else if (info.block_size != 0U) {
      const std::uint64_t capacity_blocks = image.size() / info.block_size;
      if (info.total_blocks > capacity_blocks) {
        geometry_ok = false;
        add_diagnostic(report, Code::physical_capacity_exceeded, Severity::error,
                       offset, 0U,
                       prefix + " geometry needs " +
                           std::to_string(info.total_blocks) +
                           " blocks, image capacity is " +
                           std::to_string(capacity_blocks) + " blocks");
      }
    }
  } else {
    geometry_ok = false;
  }

  if (info.block_size != 0U && info.total_blocks != 0U) {
    std::uint64_t geometry_bytes = 0U;
    if (!checked_mul(info.total_blocks, info.block_size, geometry_bytes)) {
      geometry_ok = false;
      add_diagnostic(report, Code::superblock_geometry_overflow,
                     Severity::error, offset, 0U,
                     prefix + " total block bytes overflow 64 bits");
    }
  }

  if (info.first_data_block > info.total_blocks) {
    geometry_ok = false;
    add_diagnostic(report, Code::invalid_first_data_block, Severity::error,
                   offset, 0U,
                   prefix + " has s_first_data_block outside the filesystem");
  }

  if (info.last_cno == 0U) {
    geometry_ok = false;
    add_diagnostic(report, Code::invalid_last_checkpoint, Severity::error,
                   offset, 0U, prefix + " has s_last_cno=0");
  }

  if (info.last_pseg < info.first_data_block ||
      info.last_pseg >= info.total_blocks) {
    geometry_ok = false;
    add_diagnostic(report, Code::invalid_last_pseg, Severity::error, offset,
                   info.last_pseg,
                   prefix + " has s_last_pseg outside filesystem data blocks");
  }

  if (info.device_size > image.size()) {
    geometry_ok = false;
    add_diagnostic(report, Code::physical_capacity_exceeded, Severity::error,
                   offset, 0U,
                   prefix + " declares a device larger than the supplied image");
  } else if (info.device_size != image.size()) {
    add_diagnostic(report, Code::device_size_mismatch, Severity::warning,
                   offset, 0U,
                   prefix + " s_dev_size=" + std::to_string(info.device_size) +
                       " differs from image size=" +
                       std::to_string(image.size()));
  }

  info.geometry_ok = geometry_ok;
  return info;
}

std::vector<std::string> geometry_mismatches(const SuperblockInfo& left,
                                             const SuperblockInfo& right) {
  std::vector<std::string> mismatches;
  if (left.block_size != right.block_size) {
    mismatches.push_back("block size");
  }
  if (left.blocks_per_segment != right.blocks_per_segment) {
    mismatches.push_back("blocks per segment");
  }
  if (left.nsegments != right.nsegments) {
    mismatches.push_back("segment count");
  }
  if (left.first_data_block != right.first_data_block) {
    mismatches.push_back("first data block");
  }
  if (left.last_cno != right.last_cno) {
    mismatches.push_back("last checkpoint number");
  }
  if (left.last_pseg != right.last_pseg) {
    mismatches.push_back("last partial segment");
  }
  if (left.last_seq != right.last_seq) {
    mismatches.push_back("last sequence number");
  }
  return mismatches;
}

bool claims_compatible(const BlockClaim& left, const BlockClaim& right) {
  if (left.source == ClaimSource::segment_summary ||
      left.source == ClaimSource::primary_superblock ||
      left.source == ClaimSource::secondary_superblock ||
      right.source == ClaimSource::segment_summary ||
      right.source == ClaimSource::primary_superblock ||
      right.source == ClaimSource::secondary_superblock) {
    return left.source == right.source &&
           left.physical_block == right.physical_block &&
           left.block_count == right.block_count &&
           left.label == right.label;
  }
  return left.owner_inode == right.owner_inode &&
         left.virtual_block == right.virtual_block;
}

bool claim_range(const BlockClaim& claim, std::uint64_t& start,
                 std::uint64_t& end) {
  start = claim.physical_block;
  if (claim.block_count == 0U ||
      !checked_add(start, claim.block_count, end)) {
    return false;
  }
  return true;
}

void analyze_overlaps(Report& report, const Options& options) {
  (void)options;
  struct RangeClaim {
    std::uint64_t start = 0U;
    std::uint64_t end = 0U;
    std::size_t index = 0U;
  };

  std::vector<RangeClaim> ranges;
  ranges.reserve(report.claims.size());
  for (std::size_t index = 0; index < report.claims.size(); ++index) {
    std::uint64_t start = 0U;
    std::uint64_t end = 0U;
    if (!claim_range(report.claims[index], start, end)) {
      add_diagnostic(report, Code::block_overlap, Severity::error, 0U,
                     report.claims[index].physical_block,
                     "invalid block claim range for " +
                         report.claims[index].label);
      continue;
    }
    ranges.push_back(RangeClaim{start, end, index});
  }

  std::sort(ranges.begin(), ranges.end(),
            [](const RangeClaim& left, const RangeClaim& right) {
              if (left.start != right.start) {
                return left.start < right.start;
              }
              return left.index < right.index;
            });

  std::vector<std::size_t> active;
  std::set<std::pair<std::size_t, std::size_t>> conflicts;
  std::map<std::uint64_t, std::vector<std::size_t>> conflict_claims;
  std::size_t comparisons = 0U;
  bool limit_reported = false;

  for (const RangeClaim& current : ranges) {
    active.erase(
        std::remove_if(active.begin(), active.end(),
                       [&](std::size_t index) {
                         return ranges[index].end <= current.start;
                       }),
        active.end());

    for (std::size_t active_index : active) {
      const RangeClaim& other = ranges[active_index];
      if (current.start >= other.end) {
        continue;
      }
      const BlockClaim& left = report.claims[other.index];
      const BlockClaim& right = report.claims[current.index];
      if (claims_compatible(left, right)) {
        continue;
      }
      if (++comparisons > kMaxOverlapComparisons) {
        if (!limit_reported) {
          limit_reported = true;
          add_diagnostic(report, Code::audit_limit_exceeded,
                         Severity::warning, 0U, current.start,
                         "block overlap comparison limit reached");
        }
        continue;
      }

      const std::pair<std::size_t, std::size_t> pair =
          std::minmax(other.index, current.index);
      if (!conflicts.insert(pair).second) {
        continue;
      }

      const std::uint64_t conflict_block =
          std::max(left.physical_block, right.physical_block);
      add_diagnostic(report, Code::block_overlap, Severity::error, 0U,
                     conflict_block,
                     "physical block " + std::to_string(conflict_block) +
                         " is claimed by " + left.label + " and " +
                         right.label);
      std::vector<std::size_t>& owners = conflict_claims[conflict_block];
      if (std::find(owners.begin(), owners.end(), other.index) == owners.end()) {
        owners.push_back(other.index);
      }
      if (std::find(owners.begin(), owners.end(), current.index) == owners.end()) {
        owners.push_back(current.index);
      }
    }
    active.push_back(current.index);
  }

  for (auto& entry : conflict_claims) {
    BlockConflict conflict;
    conflict.physical_block = entry.first;
    for (std::size_t index : entry.second) {
      conflict.claims.push_back(report.claims[index]);
    }
    report.block_conflicts.push_back(std::move(conflict));
  }
}

struct ParsedReference {
  std::uint64_t physical_block = 0U;
  std::uint64_t owner_inode = 0U;
  std::uint64_t virtual_block = 0U;
  std::uint64_t block_offset = 0U;
  std::uint64_t btree_level = 0U;
};

struct SegmentParseResult {
  bool valid = false;
  std::uint64_t summary_blocks = 0U;
  std::vector<ParsedReference> references;
};

struct AuditContext {
  const ImageView& image;
  const SuperblockInfo& superblock;
  const Options& options;
  Report& report;
  std::vector<ParsedReference> metadata_references;
  std::unordered_map<std::uint64_t, std::uint64_t> virtual_blocks;
  std::unordered_set<std::uint64_t> ambiguous_virtual_blocks;
};

bool segment_boundaries(const SuperblockInfo& superblock, std::uint64_t block,
                        std::uint64_t& segment_number,
                        std::uint64_t& segment_start,
                        std::uint64_t& segment_end) {
  if (superblock.blocks_per_segment == 0U ||
      block < superblock.first_data_block) {
    return false;
  }
  const std::uint64_t delta = block - superblock.first_data_block;
  segment_number = delta / superblock.blocks_per_segment;
  if (!checked_mul(segment_number, superblock.blocks_per_segment,
                   segment_start) ||
      !checked_add(superblock.first_data_block, segment_start,
                   segment_start) ||
      !checked_add(segment_start, superblock.blocks_per_segment,
                   segment_end)) {
    return false;
  }
  segment_end = std::min(segment_end, superblock.total_blocks);
  return true;
}

void add_claim(Report& report, BlockClaim claim) {
  report.claims.push_back(std::move(claim));
}

void record_virtual_block(AuditContext& context, std::uint64_t inode,
                          std::uint64_t virtual_block,
                          std::uint64_t physical_block) {
  if (inode == kNilfs2DatInode) {
    return;
  }
  const auto [iterator, inserted] =
      context.virtual_blocks.emplace(virtual_block, physical_block);
  if (inserted) {
    return;
  }
  if (iterator->second != physical_block) {
    context.ambiguous_virtual_blocks.insert(virtual_block);
    add_diagnostic(context.report, Code::virtual_block_conflict,
                   Severity::error,
                   saturating_offset(physical_block,
                                     context.superblock.block_size, 0U),
                   physical_block,
                   "virtual block " + std::to_string(virtual_block) +
                       " maps to both physical blocks " +
                       std::to_string(iterator->second) + " and " +
                       std::to_string(physical_block));
  }
}

SegmentParseResult parse_segment(AuditContext& context, std::uint64_t block,
                                 std::uint64_t segment_number) {
  SegmentParseResult result;
  const std::uint64_t block_size = context.superblock.block_size;
  std::uint64_t block_offset = 0U;
  if (!block_to_offset(context.image, block, block_size, block_offset) ||
      context.image.size() - block_offset < kSegmentSummarySize) {
    add_diagnostic(context.report, Code::missing_segment_summary,
                   Severity::error, block_offset, block,
                   "segment summary at block " + std::to_string(block) +
                       " is outside the image");
    return result;
  }

  std::array<std::uint8_t, kSegmentSummarySize> header{};
  if (!context.image.read(block_offset, header.data(), header.size())) {
    add_diagnostic(context.report, Code::io_error, Severity::error,
                   block_offset, block, "unable to read segment summary");
    return result;
  }

  SegmentSummaryInfo info;
  info.block = block;
  info.segment_number = segment_number;
  info.sequence = read_u64(header.data() + kSegmentSummarySeqOffset);
  info.checkpoint = read_u64(header.data() + kSegmentSummaryCnoOffset);
  info.next = read_u64(header.data() + kSegmentSummaryNextOffset);
  info.nblocks = read_u32(header.data() + kSegmentSummaryNblocksOffset);
  info.nfinfo = read_u32(header.data() + kSegmentSummaryNfinfoOffset);
  info.sumbytes = read_u32(header.data() + kSegmentSummarySumbytesOffset);
  info.stored_crc = read_u32(header.data() + kSegmentSummarySumSumOffset);

  const std::uint32_t magic =
      read_u32(header.data() + kSegmentSummaryMagicOffset);
  if (magic != kNilfs2SegmentSummaryMagic) {
    context.report.segments.push_back(info);
    add_diagnostic(context.report, Code::bad_segment_summary_magic,
                   Severity::error, block_offset, block,
                   "segment summary at block " + std::to_string(block) +
                       " has bad magic");
    return result;
  }

  const std::uint16_t summary_size =
      read_u16(header.data() + kSegmentSummaryBytesOffset);
  if (summary_size < kSegmentSummarySize) {
    add_diagnostic(context.report, Code::bad_segment_summary_size,
                   Severity::error, block_offset, block,
                   "segment summary header size is smaller than 64 bytes");
  } else if (summary_size != kSegmentSummarySize) {
    add_diagnostic(context.report, Code::bad_segment_summary_size,
                   Severity::error, block_offset, block,
                   "segment summary header size " +
                       std::to_string(summary_size) +
                       " differs from the on-disk header size 64");
  }

  if (info.nblocks == 0U) {
    add_diagnostic(context.report, Code::segment_blocks_overflow,
                   Severity::error, block_offset, block,
                   "segment summary declares ss_nblocks=0");
  }
  if (info.nblocks > context.superblock.blocks_per_segment) {
    add_diagnostic(context.report, Code::segment_blocks_overflow,
                   Severity::error, block_offset, block,
                   "ss_nblocks exceeds s_blocks_per_segment");
  }

  std::uint64_t segment_start = 0U;
  std::uint64_t segment_end = 0U;
  std::uint64_t ignored_segment_number = 0U;
  if (!segment_boundaries(context.superblock, block, ignored_segment_number,
                          segment_start, segment_end)) {
    add_diagnostic(context.report, Code::invalid_segment_start,
                   Severity::error, block_offset, block,
                   "cannot compute segment boundary for summary block");
    context.report.segments.push_back(info);
    return result;
  }

  std::uint64_t summary_end_block = 0U;
  if (!checked_add(block, info.nblocks, summary_end_block)) {
    add_diagnostic(context.report, Code::segment_blocks_overflow,
                   Severity::error, block_offset, block,
                   "ss_nblocks overflows physical block arithmetic");
  } else {
    if (summary_end_block > segment_end ||
        summary_end_block > context.superblock.total_blocks) {
      add_diagnostic(context.report, Code::segment_blocks_overflow,
                     Severity::error, block_offset, block,
                     "segment summary range crosses the segment or image end");
    }
  }

  if (info.sumbytes < kSegmentSummarySize) {
    add_diagnostic(context.report, Code::segment_summary_overflow,
                   Severity::error, block_offset, block,
                   "ss_sumbytes is smaller than the segment summary header");
    context.report.segments.push_back(info);
    return result;
  }

  if (info.sumbytes > context.options.max_summary_bytes) {
    add_diagnostic(context.report, Code::audit_limit_exceeded,
                   Severity::error, block_offset, block,
                   "ss_sumbytes exceeds the configured summary-size limit");
    context.report.segments.push_back(info);
    return result;
  }

  std::uint64_t summary_limit = 0U;
  if (!checked_mul(info.nblocks, block_size, summary_limit)) {
    add_diagnostic(context.report, Code::segment_summary_overflow,
                   Severity::error, block_offset, block,
                   "ss_nblocks * block size overflows 64 bits");
    context.report.segments.push_back(info);
    return result;
  }
  if (info.sumbytes > summary_limit) {
    add_diagnostic(context.report, Code::segment_summary_overflow,
                   Severity::error, block_offset, block,
                   "ss_sumbytes exceeds ss_nblocks * block size");
    context.report.segments.push_back(info);
    return result;
  }
  if (info.sumbytes > context.image.size() - block_offset) {
    add_diagnostic(context.report, Code::segment_summary_overflow,
                   Severity::error, block_offset, block,
                   "ss_sumbytes crosses the image end");
    context.report.segments.push_back(info);
    return result;
  }

  const std::uint64_t summary_blocks =
      static_cast<std::uint64_t>(info.sumbytes / block_size) +
      (info.sumbytes % block_size != 0U ? 1U : 0U);
  if (summary_blocks > info.nblocks ||
      summary_blocks > context.superblock.total_blocks - block) {
    add_diagnostic(context.report, Code::segment_summary_overflow,
                   Severity::error, block_offset, block,
                   "summary blocks do not fit in ss_nblocks");
    context.report.segments.push_back(info);
    return result;
  }
  result.summary_blocks = summary_blocks;

  std::vector<std::uint8_t> summary(info.sumbytes, 0U);
  if (!context.image.read(block_offset, summary.data(), summary.size())) {
    add_diagnostic(context.report, Code::io_error, Severity::error,
                   block_offset, block, "unable to read segment summary bytes");
    context.report.segments.push_back(info);
    return result;
  }

  if (context.options.verify_segment_crc) {
    info.computed_crc =
        crc32_le(context.superblock.crc_seed, summary.data() + 8U,
                 summary.size() - 8U);
    info.crc_ok = info.computed_crc == info.stored_crc;
    if (!info.crc_ok) {
      add_diagnostic(context.report, Code::bad_segment_summary_crc,
                     Severity::error, block_offset, block,
                     "segment summary CRC32 mismatch at block " +
                         std::to_string(block));
    }
  } else {
    info.crc_ok = true;
  }

  BlockClaim summary_claim;
  summary_claim.physical_block = block;
  summary_claim.block_count = summary_blocks;
  summary_claim.source = ClaimSource::segment_summary;
  summary_claim.label = "segment-summary@" + std::to_string(block);
  add_claim(context.report, std::move(summary_claim));

  std::uint64_t payload_start = 0U;
  if (!checked_add(block, summary_blocks, payload_start)) {
    add_diagnostic(context.report, Code::segment_summary_overflow,
                   Severity::error, block_offset, block,
                   "payload start block overflows");
    context.report.segments.push_back(info);
    return result;
  }
  const std::uint64_t payload_capacity =
      static_cast<std::uint64_t>(info.nblocks) - summary_blocks;

  const std::uint64_t max_finfo =
      (summary.size() - kSegmentSummarySize) / kFinfoSize;
  if (info.nfinfo > max_finfo) {
    add_diagnostic(context.report, Code::segment_finfo_count,
                   Severity::error, block_offset, block,
                   "ss_nfinfo cannot fit in ss_sumbytes");
    context.report.segments.push_back(info);
    return result;
  }

  std::size_t cursor = kSegmentSummarySize;
  std::uint64_t payload_index = 0U;
  bool parse_ok = true;
  for (std::uint32_t file_index = 0U; file_index < info.nfinfo; ++file_index) {
    if (cursor + kFinfoSize > summary.size()) {
      add_diagnostic(context.report, Code::segment_finfo_overflow,
                     Severity::error,
                     saturating_offset(block, block_size,
                                       static_cast<std::uint64_t>(cursor)),
                     block, "finfo header crosses ss_sumbytes");
      parse_ok = false;
      break;
    }

    const std::uint8_t* finfo = summary.data() + cursor;
    const std::uint64_t inode = read_u64(finfo);
    const std::uint64_t checkpoint = read_u64(finfo + 8U);
    const std::uint32_t file_blocks = read_u32(finfo + 16U);
    const std::uint32_t data_blocks = read_u32(finfo + 20U);
    cursor += kFinfoSize;

    if (file_blocks > payload_capacity - payload_index) {
      add_diagnostic(context.report, Code::segment_payload_overflow,
                     Severity::error, block_offset, block,
                     "finfo inode " + std::to_string(inode) +
                         " references more payload blocks than ss_nblocks");
      parse_ok = false;
      break;
    }
    if (data_blocks > file_blocks) {
      add_diagnostic(context.report, Code::segment_finfo_overflow,
                     Severity::error, block_offset, block,
                     "finfo fi_ndatablk exceeds fi_nblocks");
      parse_ok = false;
      break;
    }

    std::uint64_t binfo_bytes = 0U;
    if (!checked_mul(file_blocks, kBinfoSize, binfo_bytes) ||
        binfo_bytes > summary.size() - cursor) {
      add_diagnostic(context.report, Code::segment_finfo_overflow,
                     Severity::error, block_offset, block,
                     "binfo array crosses ss_sumbytes");
      parse_ok = false;
      break;
    }

    for (std::uint32_t block_index = 0U; block_index < file_blocks;
         ++block_index) {
      const std::uint8_t* binfo = summary.data() + cursor;
      std::uint64_t virtual_block = 0U;
      std::uint64_t block_offset_or_level = 0U;
      std::uint64_t btree_level = 0U;
      if (inode == kNilfs2DatInode) {
        block_offset_or_level = read_u64(binfo);
        btree_level = read_u64(binfo + 8U);
      } else {
        virtual_block = read_u64(binfo);
        block_offset_or_level = read_u64(binfo + 8U);
      }
      cursor += kBinfoSize;

      std::uint64_t physical_block = 0U;
      if (!checked_add(payload_start, payload_index, physical_block) ||
          physical_block >= context.superblock.total_blocks) {
        add_diagnostic(context.report, Code::segment_payload_overflow,
                       Severity::error, block_offset, block,
                       "payload block number is outside the filesystem");
        parse_ok = false;
        break;
      }

      ParsedReference reference;
      reference.physical_block = physical_block;
      reference.owner_inode = inode;
      reference.virtual_block =
          inode == kNilfs2DatInode ? block_offset_or_level : virtual_block;
      reference.block_offset = block_offset_or_level;
      reference.btree_level = btree_level;
      result.references.push_back(reference);
      if (inode >= kNilfs2DatInode && inode <= kNilfs2IfileInode) {
        context.metadata_references.push_back(reference);
      }

      BlockClaim payload_claim;
      payload_claim.physical_block = physical_block;
      payload_claim.block_count = 1U;
      payload_claim.owner_inode = inode;
      payload_claim.virtual_block = reference.virtual_block;
      payload_claim.source = ClaimSource::payload;
      payload_claim.label =
          "payload:ino=" + std::to_string(inode) +
          ":v=" + std::to_string(reference.virtual_block) +
          ":cno=" + std::to_string(checkpoint);
      add_claim(context.report, std::move(payload_claim));
      record_virtual_block(context, inode, reference.virtual_block,
                           physical_block);
      ++payload_index;
    }
    if (!parse_ok) {
      break;
    }
  }

  context.report.segments.push_back(info);
  result.valid = parse_ok;
  return result;
}

void audit_segment_chain(AuditContext& context) {
  const SuperblockInfo& superblock = context.superblock;
  std::uint64_t current = superblock.last_pseg;
  std::unordered_set<std::uint64_t> visited_blocks;
  std::unordered_set<std::uint64_t> visited_segments;
  std::uint64_t steps = 0U;

  while (current != 0U && current != kNilfs2NilSegment) {
    if (steps++ >= context.options.max_segment_chain) {
      add_diagnostic(context.report, Code::segment_chain_too_long,
                     Severity::error,
                     saturating_offset(current, superblock.block_size, 0U),
                     current, "segment chain exceeds max_segment_chain");
      break;
    }
    if (current < superblock.first_data_block ||
        current >= superblock.total_blocks) {
      add_diagnostic(context.report, Code::invalid_segment_start,
                     Severity::error,
                     saturating_offset(current, superblock.block_size, 0U),
                     current, "segment chain points outside the filesystem");
      break;
    }

    if (!visited_blocks.insert(current).second) {
      add_diagnostic(context.report, Code::segment_chain_loop,
                     Severity::error,
                     saturating_offset(current, superblock.block_size, 0U),
                     current,
                     "closed segment chain loop revisited block " +
                         std::to_string(current));
      break;
    }

    std::uint64_t segment_number = 0U;
    std::uint64_t segment_start = 0U;
    std::uint64_t segment_end = 0U;
    if (!segment_boundaries(superblock, current, segment_number,
                            segment_start, segment_end)) {
      add_diagnostic(context.report, Code::invalid_segment_start,
                     Severity::error,
                     saturating_offset(current, superblock.block_size, 0U),
                     current, "unable to derive segment number");
      break;
    }
    if (!visited_segments.insert(segment_number).second) {
      add_diagnostic(context.report, Code::segment_chain_loop,
                     Severity::error,
                     saturating_offset(current, superblock.block_size, 0U),
                     current,
                     "segment chain revisited segment " +
                         std::to_string(segment_number));
      break;
    }

    SegmentParseResult parsed =
        parse_segment(context, current, segment_number);
    if (!parsed.valid) {
      break;
    }

    const std::uint64_t next =
        context.report.segments.empty()
            ? 0U
            : context.report.segments.back().next;
    if (next == 0U || next == kNilfs2NilSegment) {
      break;
    }
    if (next < superblock.first_data_block ||
        next >= superblock.total_blocks) {
      add_diagnostic(context.report, Code::invalid_segment_next,
                     Severity::error,
                     saturating_offset(next, superblock.block_size, 0U),
                     next, "ss_next lies outside filesystem data blocks");
      break;
    }
    current = next;
  }
}

struct ParsedBtreeNode {
  BtreeNodeInfo info;
  std::size_t capacity = 0U;
};

bool inspect_btree_node(AuditContext& context,
                        const ParsedReference& reference,
                        ParsedBtreeNode& parsed) {
  const std::uint64_t block_size = context.superblock.block_size;
  std::uint64_t block_offset = 0U;
  if (!block_to_offset(context.image, reference.physical_block, block_size,
                       block_offset) ||
      block_size > context.image.size() - block_offset) {
    add_diagnostic(context.report, Code::btree_node_out_of_range,
                   Severity::error,
                   saturating_offset(reference.physical_block, block_size, 0U),
                   reference.physical_block,
                   "B-tree node is outside the image");
    return false;
  }

  std::vector<std::uint8_t> block(static_cast<std::size_t>(block_size), 0U);
  if (!context.image.read(block_offset, block.data(), block.size())) {
    add_diagnostic(context.report, Code::io_error, Severity::error,
                   block_offset, reference.physical_block,
                   "unable to read B-tree node");
    return false;
  }
  if (block.size() < kBtreeHeaderSize) {
    return false;
  }

  const std::uint8_t flags = block[0];
  const std::uint8_t level = block[1];
  const std::uint16_t nchildren = read_u16(block.data() + 2U);
  const std::uint32_t padding = read_u32(block.data() + 4U);
  if (level == 0U || (flags & static_cast<std::uint8_t>(~kBtreeRootFlag)) != 0U ||
      padding != 0U || nchildren == 0U) {
    return false;
  }

  const bool root = (flags & kBtreeRootFlag) != 0U;
  if (level > context.options.max_btree_level) {
    add_diagnostic(context.report, Code::btree_depth_exceeded,
                   Severity::error, block_offset, reference.physical_block,
                   "B-tree node level " + std::to_string(level) +
                       " exceeds max_btree_level");
  }

  const std::size_t key_offset =
      root ? kBtreeHeaderSize
           : kBtreeHeaderSize + kBtreeExtraPadSize;
  if (key_offset > block.size()) {
    add_diagnostic(context.report, Code::btree_malformed, Severity::error,
                   block_offset, reference.physical_block,
                   "B-tree node has no room for keys");
    return false;
  }
  const std::size_t capacity =
      (block.size() - key_offset) / kBtreeKeyPointerSize;
  const std::size_t pointer_offset =
      key_offset + capacity * sizeof(std::uint64_t);
  if (nchildren > capacity) {
    add_diagnostic(context.report, Code::btree_child_count, Severity::error,
                   block_offset, reference.physical_block,
                   "B-tree node declares " + std::to_string(nchildren) +
                       " children, capacity is " +
                       std::to_string(capacity));
  }
  if (nchildren == 0U) {
    add_diagnostic(context.report, Code::btree_child_count, Severity::error,
                   block_offset, reference.physical_block,
                   "non-leaf B-tree node has zero children");
  }

  const std::size_t parsed_children =
      std::min<std::size_t>(nchildren, capacity);
  parsed.info.block = reference.physical_block;
  parsed.info.owner_inode = reference.owner_inode;
  parsed.info.virtual_block = reference.virtual_block;
  parsed.info.flags = flags;
  parsed.info.level = level;
  parsed.info.nchildren = nchildren;
  parsed.info.root = root;
  parsed.info.keys.reserve(parsed_children);
  parsed.info.pointers.reserve(parsed_children);
  parsed.capacity = capacity;

  for (std::size_t index = 0U; index < parsed_children; ++index) {
    const std::size_t key_position =
        key_offset + index * sizeof(std::uint64_t);
    const std::size_t pointer_position =
        pointer_offset + index * sizeof(std::uint64_t);
    if (pointer_position + sizeof(std::uint64_t) > block.size()) {
      add_diagnostic(context.report, Code::btree_malformed, Severity::error,
                     block_offset, reference.physical_block,
                     "B-tree pointer array crosses the block end");
      break;
    }
    parsed.info.keys.push_back(read_u64(block.data() + key_position));
    parsed.info.pointers.push_back(read_u64(block.data() + pointer_position));
  }

  for (std::size_t index = 1U; index < parsed.info.keys.size(); ++index) {
    if (parsed.info.keys[index - 1U] >= parsed.info.keys[index]) {
      add_diagnostic(context.report, Code::btree_key_out_of_order,
                     Severity::error,
                     saturating_offset(reference.physical_block, block_size,
                                       key_offset +
                                           index * sizeof(std::uint64_t)),
                     reference.physical_block,
                     "B-tree keys are not strictly increasing at child index " +
                         std::to_string(index));
      break;
    }
  }

  context.report.btree_nodes.push_back(parsed.info);
  return true;
}

std::optional<std::uint64_t> resolve_btree_pointer(
    const AuditContext& context, std::uint64_t pointer) {
  if (context.ambiguous_virtual_blocks.count(pointer) != 0U) {
    return std::nullopt;
  }
  const auto mapping = context.virtual_blocks.find(pointer);
  if (mapping != context.virtual_blocks.end()) {
    if (mapping->second >= context.superblock.first_data_block &&
        mapping->second < context.superblock.total_blocks) {
      return mapping->second;
    }
    return std::nullopt;
  }
  if (context.options.allow_absolute_btree_pointers &&
      pointer >= context.superblock.first_data_block &&
      pointer < context.superblock.total_blocks) {
    return pointer;
  }
  return std::nullopt;
}

using BtreeNodeKey = std::pair<std::uint64_t, std::uint64_t>;

struct BtreeTraversalState {
  std::set<std::string> emitted;
  std::size_t visits = 0U;
  bool limit_reported = false;
  std::uint64_t block_size = 0U;
};

void emit_btree_once(BtreeTraversalState& state, Report& report, Code code,
                     std::uint64_t block, const std::string& tag,
                     std::string message) {
  const std::string key = std::to_string(static_cast<int>(code)) + ":" +
                          std::to_string(block) + ":" + tag;
  if (!state.emitted.insert(key).second) {
    return;
  }
  add_diagnostic(report, code, Severity::error,
                 saturating_offset(block, state.block_size, 0U),
                 block, std::move(message));
}

void traverse_btree(AuditContext& context,
                    const std::vector<ParsedBtreeNode>& nodes,
                    const std::map<BtreeNodeKey, std::size_t>& node_index,
                    std::size_t node_index_value, int depth,
                    int expected_level,
                    std::vector<BtreeNodeKey>& path,
                    std::set<BtreeNodeKey>& path_set,
                    std::set<BtreeNodeKey>& seen,
                    BtreeTraversalState& state) {
  const ParsedBtreeNode& node = nodes[node_index_value];
  const BtreeNodeKey key{node.info.owner_inode, node.info.block};

  if (path_set.count(key) != 0U) {
    emit_btree_once(state, context.report, Code::btree_node_loop,
                    node.info.block, "loop",
                    "B-tree pointer loop re-entered node block " +
                        std::to_string(node.info.block));
    return;
  }
  if (seen.count(key) != 0U) {
    emit_btree_once(state, context.report, Code::btree_shared_node,
                    node.info.block, "shared",
                    "B-tree node block " + std::to_string(node.info.block) +
                        " is reachable through multiple parents");
    return;
  }
  if (++state.visits > context.options.max_btree_nodes) {
    if (!state.limit_reported) {
      state.limit_reported = true;
      add_diagnostic(context.report, Code::audit_limit_exceeded,
                     Severity::warning,
                     saturating_offset(node.info.block,
                                       context.superblock.block_size, 0U),
                     node.info.block, "B-tree traversal node limit reached");
    }
    return;
  }

  path.push_back(key);
  path_set.insert(key);
  seen.insert(key);

  if (expected_level >= 0 &&
      static_cast<int>(node.info.level) != expected_level) {
    emit_btree_once(state, context.report, Code::btree_level_mismatch,
                    node.info.block, "level",
                    "B-tree node level " +
                        std::to_string(node.info.level) +
                        " does not match expected level " +
                        std::to_string(expected_level));
  }
  if (depth > 0 &&
      static_cast<std::uint64_t>(depth) >
          context.options.max_btree_level) {
    emit_btree_once(state, context.report, Code::btree_depth_exceeded,
                    node.info.block, "depth",
                    "B-tree traversal depth exceeds max_btree_level");
    path_set.erase(key);
    path.pop_back();
    return;
  }

  for (std::size_t index = 0U; index < node.info.pointers.size(); ++index) {
    const std::uint64_t pointer = node.info.pointers[index];
    const std::optional<std::uint64_t> target =
        resolve_btree_pointer(context, pointer);
    if (!target.has_value()) {
      emit_btree_once(state, context.report,
                      Code::btree_node_out_of_range, node.info.block,
                      "ptr-" + std::to_string(index),
                      "B-tree child pointer " + std::to_string(pointer) +
                          " is outside the legal physical range");
      continue;
    }
    const BtreeNodeKey child_key{node.info.owner_inode, *target};
    const auto child = node_index.find(child_key);
    if (child == node_index.end()) {
      continue;
    }
    traverse_btree(context, nodes, node_index, child->second, depth + 1,
                   static_cast<int>(node.info.level) - 1, path, path_set,
                   seen, state);
  }

  path_set.erase(key);
  path.pop_back();
}

void audit_btree(AuditContext& context) {
  std::vector<ParsedBtreeNode> nodes;
  std::map<BtreeNodeKey, std::size_t> node_index;

  for (const ParsedReference& reference : context.metadata_references) {
    const BtreeNodeKey key{reference.owner_inode, reference.physical_block};
    if (node_index.count(key) != 0U) {
      continue;
    }
    ParsedBtreeNode parsed;
    if (inspect_btree_node(context, reference, parsed)) {
      node_index.emplace(key, nodes.size());
      nodes.push_back(std::move(parsed));
    }
  }

  std::set<BtreeNodeKey> child_nodes;
  for (const ParsedBtreeNode& node : nodes) {
    for (std::uint64_t pointer : node.info.pointers) {
      const std::optional<std::uint64_t> target =
          resolve_btree_pointer(context, pointer);
      if (!target.has_value()) {
        continue;
      }
      const BtreeNodeKey child_key{node.info.owner_inode, *target};
      if (node_index.count(child_key) != 0U) {
        child_nodes.insert(child_key);
      }
    }
  }

  std::vector<std::size_t> roots;
  for (std::size_t index = 0U; index < nodes.size(); ++index) {
    const BtreeNodeKey key{nodes[index].info.owner_inode,
                           nodes[index].info.block};
    if (nodes[index].info.root || child_nodes.count(key) == 0U) {
      roots.push_back(index);
    }
  }
  if (roots.empty()) {
    for (std::size_t index = 0U; index < nodes.size(); ++index) {
      roots.push_back(index);
    }
  }

  BtreeTraversalState state;
  state.block_size = context.superblock.block_size;
  for (std::size_t root : roots) {
    std::vector<BtreeNodeKey> path;
    std::set<BtreeNodeKey> path_set;
    std::set<BtreeNodeKey> seen;
    traverse_btree(context, nodes, node_index, root, 0, -1, path, path_set,
                   seen, state);
  }

  std::map<std::uint64_t, MetadataFileInfo> metadata;
  for (const ParsedReference& reference : context.metadata_references) {
    MetadataFileInfo& info = metadata[reference.owner_inode];
    info.inode = reference.owner_inode;
    ++info.blocks;
  }
  for (const ParsedBtreeNode& node : nodes) {
    MetadataFileInfo& info = metadata[node.info.owner_inode];
    info.inode = node.info.owner_inode;
    ++info.btree_nodes;
  }
  for (auto& entry : metadata) {
    MetadataFileInfo& info = entry.second;
    info.direct_blocks =
        info.blocks >= info.btree_nodes ? info.blocks - info.btree_nodes : 0U;
    context.report.metadata_files.push_back(info);
  }
}

}  // namespace

const char* code_name(Code code) noexcept {
  switch (code) {
    case Code::io_error:
      return "io_error";
    case Code::input_too_small:
      return "input_too_small";
    case Code::primary_superblock_missing:
      return "primary_superblock_missing";
    case Code::secondary_superblock_missing:
      return "secondary_superblock_missing";
    case Code::bad_superblock_magic:
      return "bad_superblock_magic";
    case Code::bad_superblock_size:
      return "bad_superblock_size";
    case Code::bad_superblock_crc:
      return "bad_superblock_crc";
    case Code::invalid_block_size:
      return "invalid_block_size";
    case Code::zero_blocks_per_segment:
      return "zero_blocks_per_segment";
    case Code::zero_segments:
      return "zero_segments";
    case Code::superblock_geometry_overflow:
      return "superblock_geometry_overflow";
    case Code::physical_capacity_exceeded:
      return "physical_capacity_exceeded";
    case Code::invalid_first_data_block:
      return "invalid_first_data_block";
    case Code::invalid_last_checkpoint:
      return "invalid_last_checkpoint";
    case Code::invalid_last_pseg:
      return "invalid_last_pseg";
    case Code::superblock_geometry_conflict:
      return "superblock_geometry_conflict";
    case Code::device_size_mismatch:
      return "device_size_mismatch";
    case Code::invalid_segment_start:
      return "invalid_segment_start";
    case Code::missing_segment_summary:
      return "missing_segment_summary";
    case Code::bad_segment_summary_magic:
      return "bad_segment_summary_magic";
    case Code::bad_segment_summary_size:
      return "bad_segment_summary_size";
    case Code::bad_segment_summary_crc:
      return "bad_segment_summary_crc";
    case Code::segment_blocks_overflow:
      return "segment_blocks_overflow";
    case Code::segment_summary_overflow:
      return "segment_summary_overflow";
    case Code::segment_finfo_overflow:
      return "segment_finfo_overflow";
    case Code::segment_finfo_count:
      return "segment_finfo_count";
    case Code::segment_payload_overflow:
      return "segment_payload_overflow";
    case Code::segment_chain_loop:
      return "segment_chain_loop";
    case Code::segment_chain_too_long:
      return "segment_chain_too_long";
    case Code::invalid_segment_next:
      return "invalid_segment_next";
    case Code::virtual_block_conflict:
      return "virtual_block_conflict";
    case Code::btree_depth_exceeded:
      return "btree_depth_exceeded";
    case Code::btree_node_out_of_range:
      return "btree_node_out_of_range";
    case Code::btree_node_loop:
      return "btree_node_loop";
    case Code::btree_shared_node:
      return "btree_shared_node";
    case Code::btree_key_out_of_order:
      return "btree_key_out_of_order";
    case Code::btree_child_count:
      return "btree_child_count";
    case Code::btree_level_mismatch:
      return "btree_level_mismatch";
    case Code::btree_malformed:
      return "btree_malformed";
    case Code::block_overlap:
      return "block_overlap";
    case Code::audit_limit_exceeded:
      return "audit_limit_exceeded";
  }
  return "unknown";
}

const char* severity_name(Severity severity) noexcept {
  switch (severity) {
    case Severity::warning:
      return "warning";
    case Severity::error:
      return "error";
  }
  return "unknown";
}

bool Report::valid() const noexcept {
  return count(Severity::error) == 0U;
}

bool Report::has(Code code) const noexcept {
  return std::any_of(diagnostics.begin(), diagnostics.end(),
                     [code](const Diagnostic& diagnostic) {
                       return diagnostic.code == code;
                     });
}

std::size_t Report::count(Severity severity) const noexcept {
  return static_cast<std::size_t>(
      std::count_if(diagnostics.begin(), diagnostics.end(),
                    [severity](const Diagnostic& diagnostic) {
                      return diagnostic.severity == severity;
                    }));
}

std::uint32_t crc32_le(std::uint32_t seed, const void* data, std::size_t size) {
  const std::array<std::uint32_t, 256>& table = crc_table();
  const std::uint8_t* bytes = static_cast<const std::uint8_t*>(data);
  std::uint32_t crc = seed;
  for (std::size_t index = 0U; index < size; ++index) {
    crc = (crc >> 8U) ^ table[(crc ^ bytes[index]) & 0xffU];
  }
  return crc;
}

Report detect_block_overlaps(const std::vector<BlockClaim>& claims,
                             const Options& options) {
  Report report;
  report.claims = claims;
  analyze_overlaps(report, options);
  return report;
}

Report audit(const void* image, std::size_t image_size,
             const Options& options) {
  Report report;
  if (image == nullptr ||
      image_size <
          static_cast<std::size_t>(kPrimarySuperblockOffset +
                                   kSuperblockMinimumBytes)) {
    add_diagnostic(report, Code::input_too_small, Severity::error, 0U, 0U,
                   "image is too small to contain a NILFS2 superblock");
    return report;
  }

  ImageView view(image, image_size);
  report.primary = parse_superblock(view, kPrimarySuperblockOffset, true,
                                    options, report);

  if (options.verify_secondary_superblock) {
    if (view.size() >= kSecondarySuperblockSize * 2U) {
      const std::uint64_t secondary_offset =
          ((view.size() / kSecondarySuperblockSize) - 1U) *
          kSecondarySuperblockSize;
      report.secondary =
          parse_superblock(view, secondary_offset, false, options, report);
    } else {
      add_diagnostic(report, Code::secondary_superblock_missing,
                     Severity::error, 0U, 0U,
                     "image is too small for an aligned secondary superblock");
    }
  }

  if (report.primary.present && report.secondary.present &&
      report.primary.magic_ok && report.secondary.magic_ok) {
    const std::vector<std::string> mismatches =
        geometry_mismatches(report.primary, report.secondary);
    if (!mismatches.empty()) {
      std::string detail;
      for (const std::string& mismatch : mismatches) {
        if (!detail.empty()) {
          detail += ", ";
        }
        detail += mismatch;
      }
      add_diagnostic(report, Code::superblock_geometry_conflict,
                     Severity::error, report.primary.offset,
                     report.primary.last_pseg,
                     "primary and secondary superblocks disagree on " + detail);
    }
  }

  const SuperblockInfo* active = nullptr;
  if (report.primary.magic_ok && report.primary.geometry_ok) {
    active = &report.primary;
  } else if (report.secondary.magic_ok && report.secondary.geometry_ok) {
    active = &report.secondary;
  }
  if (active == nullptr) {
    return report;
  }

  if (report.primary.present && report.primary.magic_ok &&
      active->block_size != 0U) {
    BlockClaim claim;
    claim.physical_block = report.primary.offset / active->block_size;
    claim.block_count = 1U;
    claim.source = ClaimSource::primary_superblock;
    claim.label = "primary-superblock";
    add_claim(report, std::move(claim));
  }
  if (report.secondary.present && report.secondary.magic_ok &&
      active->block_size != 0U) {
    BlockClaim claim;
    claim.physical_block = report.secondary.offset / active->block_size;
    claim.block_count = 1U;
    claim.source = ClaimSource::secondary_superblock;
    claim.label = "secondary-superblock";
    add_claim(report, std::move(claim));
  }

  AuditContext context{view, *active, options, report, {}, {}, {}};
  audit_segment_chain(context);
  audit_btree(context);
  analyze_overlaps(report, options);
  return report;
}

Report audit(const std::vector<std::uint8_t>& image, const Options& options) {
  return audit(image.empty() ? nullptr : image.data(), image.size(), options);
}

Report audit_file(const std::string& path, const Options& options) {
  Report report;
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    add_diagnostic(report, Code::io_error, Severity::error, 0U, 0U,
                   "unable to open image file: " + path);
    return report;
  }

  input.seekg(0, std::ios::end);
  const std::streamoff end_position = input.tellg();
  if (end_position < 0) {
    add_diagnostic(report, Code::io_error, Severity::error, 0U, 0U,
                   "unable to determine image file size: " + path);
    return report;
  }
  if (static_cast<std::uint64_t>(end_position) >
      static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
    add_diagnostic(report, Code::audit_limit_exceeded, Severity::error, 0U, 0U,
                   "image file is too large for this process address space");
    return report;
  }
  if (end_position >
      std::numeric_limits<std::streamsize>::max()) {
    add_diagnostic(report, Code::audit_limit_exceeded, Severity::error, 0U, 0U,
                   "image file is too large for a single stream read");
    return report;
  }

  std::vector<std::uint8_t> image(
      static_cast<std::size_t>(end_position), 0U);
  input.seekg(0, std::ios::beg);
  if (!image.empty()) {
    input.read(reinterpret_cast<char*>(image.data()),
               static_cast<std::streamsize>(image.size()));
    if (!input || static_cast<std::size_t>(input.gcount()) != image.size()) {
      add_diagnostic(report, Code::io_error, Severity::error, 0U, 0U,
                     "unable to read complete image file: " + path);
      return report;
    }
  }
  return audit(image, options);
}

}  // namespace nilfs2_audit
