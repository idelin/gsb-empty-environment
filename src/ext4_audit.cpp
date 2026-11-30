#include "ext4_audit.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace ext4_audit {
namespace {

constexpr std::uint32_t kCrc32cPolynomial = 0x82F63B78U;
constexpr std::uint32_t kCrc32cSeed = 0xFFFFFFFFU;
constexpr std::uint64_t kNoGroup = std::numeric_limits<std::uint64_t>::max();

constexpr std::uint32_t kSbBlocksCountLo = 0x004U;
constexpr std::uint32_t kSbFreeBlocksCountLo = 0x00CU;
constexpr std::uint32_t kSbFirstDataBlock = 0x014U;
constexpr std::uint32_t kSbLogBlockSize = 0x018U;
constexpr std::uint32_t kSbBlocksPerGroup = 0x020U;
constexpr std::uint32_t kSbInodesPerGroup = 0x028U;
constexpr std::uint32_t kSbMagic = 0x038U;
constexpr std::uint32_t kSbInodeSize = 0x058U;
constexpr std::uint32_t kSbFeatureCompat = 0x05CU;
constexpr std::uint32_t kSbFeatureIncompat = 0x060U;
constexpr std::uint32_t kSbFeatureRoCompat = 0x064U;
constexpr std::uint32_t kSbUuid = 0x068U;
constexpr std::uint32_t kSbBlocksCountHi = 0x154U;
constexpr std::uint32_t kSbFreeBlocksCountHi = 0x15CU;
constexpr std::uint32_t kSbMmpBlock = 0x16CU;
constexpr std::uint32_t kSbBackupBgs = 0x24CU;
constexpr std::uint32_t kSbDescSize = 0xFEU;
constexpr std::uint32_t kSbChecksumType = 0x179U;
constexpr std::uint32_t kSbChecksum = 0x3FCU;

constexpr std::uint32_t kGdBlockBitmapLo = 0x00U;
constexpr std::uint32_t kGdInodeBitmapLo = 0x04U;
constexpr std::uint32_t kGdInodeTableLo = 0x08U;
constexpr std::uint32_t kGdFreeBlocksCountLo = 0x0CU;
constexpr std::uint32_t kGdBlockBitmapCsumLo = 0x18U;
constexpr std::uint32_t kGdChecksum = 0x1EU;
constexpr std::uint32_t kGdBlockBitmapHi = 0x20U;
constexpr std::uint32_t kGdInodeBitmapHi = 0x24U;
constexpr std::uint32_t kGdInodeTableHi = 0x28U;
constexpr std::uint32_t kGdFreeBlocksCountHi = 0x2CU;
constexpr std::uint32_t kGdBlockBitmapCsumHi = 0x38U;

constexpr std::uint32_t kMmpMagic = 0x00U;
constexpr std::uint32_t kMmpSeq = 0x04U;
constexpr std::uint32_t kMmpNodeName = 0x10U;
constexpr std::size_t kMmpNodeNameSize = 64U;
constexpr std::uint32_t kMmpBdevName = 0x50U;
constexpr std::size_t kMmpBdevNameSize = 32U;
constexpr std::uint32_t kMmpCheckInterval = 0x70U;
constexpr std::uint32_t kMmpChecksum = 0x3FCU;
constexpr std::uint32_t kMmpChecksumDataSize = 1020U;

struct Crc32cTable {
  std::array<std::uint32_t, 256U> values{};

  constexpr Crc32cTable() : values{} {
    for (std::uint32_t index = 0U; index < 256U; ++index) {
      std::uint32_t crc = index;
      for (std::uint32_t bit = 0U; bit < 8U; ++bit) {
        crc = (crc & 1U) != 0U
                  ? (crc >> 1U) ^ kCrc32cPolynomial
                  : crc >> 1U;
      }
      values[index] = crc;
    }
  }
};

constexpr Crc32cTable kCrc32cTable{};

std::uint16_t load_le16(const std::uint8_t* data) noexcept {
  return static_cast<std::uint16_t>(
      static_cast<std::uint16_t>(data[0]) |
      static_cast<std::uint16_t>(
          static_cast<std::uint16_t>(data[1]) << 8U));
}

std::uint32_t load_le32(const std::uint8_t* data) noexcept {
  return static_cast<std::uint32_t>(data[0]) |
         (static_cast<std::uint32_t>(data[1]) << 8U) |
         (static_cast<std::uint32_t>(data[2]) << 16U) |
         (static_cast<std::uint32_t>(data[3]) << 24U);
}

std::uint64_t load_le64(const std::uint8_t* data) noexcept {
  return static_cast<std::uint64_t>(load_le32(data)) |
         (static_cast<std::uint64_t>(load_le32(data + 4U)) << 32U);
}

void store_le32(std::uint8_t* data, std::uint32_t value) noexcept {
  data[0] = static_cast<std::uint8_t>(value & 0xFFU);
  data[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
  data[2] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
  data[3] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

bool checked_add(std::uint64_t left, std::uint64_t right,
                 std::uint64_t& result) noexcept {
  if (right > std::numeric_limits<std::uint64_t>::max() - left) {
    return false;
  }
  result = left + right;
  return true;
}

bool checked_mul(std::uint64_t left, std::uint64_t right,
                 std::uint64_t& result) noexcept {
  if (left != 0U &&
      right > std::numeric_limits<std::uint64_t>::max() / left) {
    return false;
  }
  result = left * right;
  return true;
}

std::uint64_t ceil_div(std::uint64_t value, std::uint64_t divisor) noexcept {
  return value / divisor + (value % divisor != 0U ? 1U : 0U);
}

class ImageView {
 public:
  ImageView(const std::uint8_t* data, std::size_t size) noexcept
      : data_(data), size_(static_cast<std::uint64_t>(size)) {}

  const std::uint8_t* bytes(std::uint64_t offset,
                            std::uint64_t length) const noexcept {
    if (data_ == nullptr || offset > size_ || length > size_ - offset) {
      return nullptr;
    }
    return data_ + static_cast<std::size_t>(offset);
  }

  bool block_bytes(std::uint64_t block, std::uint64_t block_size,
                   const std::uint8_t*& result) const noexcept {
    std::uint64_t offset = 0U;
    if (!checked_mul(block, block_size, offset)) {
      return false;
    }
    result = bytes(offset, block_size);
    return result != nullptr;
  }

  std::uint64_t size() const noexcept { return size_; }

 private:
  const std::uint8_t* data_;
  std::uint64_t size_;
};

struct Superblock {
  std::uint64_t blocks_count = 0U;
  std::uint64_t free_blocks_total = 0U;
  std::uint32_t first_data_block = 0U;
  std::uint32_t log_block_size = 0U;
  std::uint64_t block_size = 0U;
  std::uint32_t blocks_per_group = 0U;
  std::uint32_t inodes_per_group = 0U;
  std::uint32_t inode_size = 0U;
  std::uint32_t feature_compat = 0U;
  std::uint32_t feature_incompat = 0U;
  std::uint32_t feature_ro_compat = 0U;
  std::uint32_t desc_size = 0U;
  std::uint8_t checksum_type = 0U;
  std::uint64_t mmp_block = 0U;
  std::array<std::uint8_t, 16U> uuid{};
  std::array<std::uint32_t, 2U> backup_bgs{};
  bool has_64bit = false;
  bool has_metadata_csum = false;
  bool has_mmp = false;
};

struct GroupDescriptor {
  std::uint64_t index = 0U;
  std::uint64_t block_bitmap = 0U;
  std::uint64_t inode_bitmap = 0U;
  std::uint64_t inode_table = 0U;
  std::uint64_t inode_table_blocks = 0U;
  std::uint32_t free_blocks_count = 0U;
  std::uint32_t block_bitmap_csum = 0U;
  bool metadata_valid = false;
};

enum class MetadataKind {
  kSuperblock,
  kGroupDescriptorTable,
  kBlockBitmap,
  kInodeBitmap,
  kInodeTable
};

const char* metadata_kind_name(MetadataKind kind) noexcept {
  switch (kind) {
    case MetadataKind::kSuperblock:
      return "superblock";
    case MetadataKind::kGroupDescriptorTable:
      return "group descriptor table";
    case MetadataKind::kBlockBitmap:
      return "block bitmap";
    case MetadataKind::kInodeBitmap:
      return "inode bitmap";
    case MetadataKind::kInodeTable:
      return "inode table";
  }
  return "metadata";
}

struct MetadataInterval {
  std::uint64_t start = 0U;
  std::uint64_t end = 0U;
  std::uint64_t group = kNoGroup;
  MetadataKind kind = MetadataKind::kSuperblock;
};

void add_finding(AuditReport& report, ErrorCode code, std::uint64_t group,
                 std::uint64_t block, std::string detail) {
  report.findings.push_back(
      AuditFinding{code, group, block, std::move(detail)});
}

bool is_power_of(std::uint64_t value, std::uint64_t base) noexcept {
  if (value < 1U) {
    return false;
  }
  while (value % base == 0U) {
    value /= base;
  }
  return value == 1U;
}

bool group_has_superblock(std::uint64_t group,
                          const Superblock& superblock) noexcept {
  if (group == 0U) {
    return true;
  }

  const bool sparse_super =
      (superblock.feature_ro_compat & kExt4FeatureRoCompatSparseSuper) != 0U;
  const bool sparse_super2 =
      (superblock.feature_compat & kExt4FeatureCompatSparseSuper2) != 0U;

  if (sparse_super2) {
    return group == 0U || group == superblock.backup_bgs[0] ||
           group == superblock.backup_bgs[1];
  }
  if (!sparse_super) {
    return true;
  }
  return group == 1U || is_power_of(group, 3U) ||
         is_power_of(group, 5U) || is_power_of(group, 7U);
}

bool valid_mmp_name(const std::uint8_t* name, std::size_t capacity) noexcept {
  std::size_t length = 0U;
  while (length < capacity && name[length] != 0U) {
    ++length;
  }
  if (length == capacity) {
    return false;
  }
  for (std::size_t index = 0U; index < length; ++index) {
    if (name[index] < 0x20U || name[index] == 0x7FU) {
      return false;
    }
  }
  return true;
}

std::uint32_t group_descriptor_checksum(const std::uint8_t* descriptor,
                                        std::uint32_t descriptor_size,
                                        std::uint32_t seed,
                                        std::uint32_t group) noexcept {
  std::array<std::uint8_t, 4U> group_bytes{};
  store_le32(group_bytes.data(), group);

  std::array<std::uint8_t, 64U> checksum_bytes{};
  std::memcpy(checksum_bytes.data(), descriptor,
              static_cast<std::size_t>(descriptor_size));
  checksum_bytes[kGdChecksum] = 0U;
  checksum_bytes[kGdChecksum + 1U] = 0U;

  std::uint32_t crc =
      crc32c(seed, group_bytes.data(), group_bytes.size());
  crc = crc32c(crc, checksum_bytes.data(),
               static_cast<std::size_t>(descriptor_size));
  return crc & 0xFFFFU;
}

void check_superblock(AuditReport& report, const Superblock& superblock,
                      const std::uint8_t* descriptor_offset_pointer) {
  if ((superblock.feature_ro_compat & kExt4FeatureRoCompatMetadataCsum) != 0U &&
      superblock.checksum_type != kExt4ChecksumTypeCrc32c) {
    add_finding(report, ErrorCode::UNSUPPORTED_CHECKSUM_TYPE, kNoGroup, 0U,
                "METADATA_CSUM requires s_checksum_type == 1");
  }

  const std::uint32_t expected =
      load_le32(descriptor_offset_pointer + kSbChecksum);
  if (superblock.has_metadata_csum ||
      superblock.checksum_type == kExt4ChecksumTypeCrc32c ||
      expected != 0U) {
    const std::uint32_t actual =
        crc32c(kCrc32cSeed, descriptor_offset_pointer, kSbChecksum);
    if (expected != actual) {
      add_finding(report, ErrorCode::SUPERBLOCK_CSUM_MISMATCH, kNoGroup, 0U,
                  "ext4_super_block CRC32C does not match s_checksum");
    }
  }
}

void add_metadata_interval(std::vector<MetadataInterval>& intervals,
                           std::uint64_t start, std::uint64_t length,
                           std::uint64_t group, MetadataKind kind) {
  std::uint64_t end = 0U;
  if (!checked_add(start, length, end)) {
    return;
  }
  intervals.push_back(MetadataInterval{start, end, group, kind});
}

void check_metadata_overlaps(AuditReport& report,
                             std::vector<MetadataInterval> intervals) {
  std::sort(intervals.begin(), intervals.end(),
            [](const MetadataInterval& left,
               const MetadataInterval& right) {
              if (left.start != right.start) {
                return left.start < right.start;
              }
              if (left.end != right.end) {
                return left.end < right.end;
              }
              return left.group < right.group;
            });

  if (intervals.empty()) {
    return;
  }

  MetadataInterval active = intervals.front();
  for (std::size_t index = 1U; index < intervals.size(); ++index) {
    const MetadataInterval& current = intervals[index];
    if (current.start < active.end) {
      std::string detail = std::string(metadata_kind_name(active.kind)) +
                           " (group " + std::to_string(active.group) +
                           ") overlaps " +
                           metadata_kind_name(current.kind) + " (group " +
                           std::to_string(current.group) + ")";
      add_finding(report, ErrorCode::GROUP_METADATA_OVERLAP, current.group,
                  current.start, std::move(detail));
    }
    if (current.end > active.end) {
      active = current;
    }
  }
}

}  // namespace

const char* error_code_name(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::IMAGE_TOO_SMALL:
      return "IMAGE_TOO_SMALL";
    case ErrorCode::SUPERBLOCK_MAGIC_INVALID:
      return "SUPERBLOCK_MAGIC_INVALID";
    case ErrorCode::SUPERBLOCK_GEOMETRY_INVALID:
      return "SUPERBLOCK_GEOMETRY_INVALID";
    case ErrorCode::UNSUPPORTED_LAYOUT:
      return "UNSUPPORTED_LAYOUT";
    case ErrorCode::UNSUPPORTED_DESCRIPTOR_SIZE:
      return "UNSUPPORTED_DESCRIPTOR_SIZE";
    case ErrorCode::UNSUPPORTED_CHECKSUM_TYPE:
      return "UNSUPPORTED_CHECKSUM_TYPE";
    case ErrorCode::SUPERBLOCK_CSUM_MISMATCH:
      return "SUPERBLOCK_CSUM_MISMATCH";
    case ErrorCode::GDT_OUT_OF_RANGE:
      return "GDT_OUT_OF_RANGE";
    case ErrorCode::GROUP_METADATA_OUT_OF_RANGE:
      return "GROUP_METADATA_OUT_OF_RANGE";
    case ErrorCode::GROUP_METADATA_OVERLAP:
      return "GROUP_METADATA_OVERLAP";
    case ErrorCode::GDT_CSUM_MISMATCH:
      return "GDT_CSUM_MISMATCH";
    case ErrorCode::MMP_BLOCK_OUT_OF_RANGE:
      return "MMP_BLOCK_OUT_OF_RANGE";
    case ErrorCode::MMP_BLOCK_OVERLAP:
      return "MMP_BLOCK_OVERLAP";
    case ErrorCode::MMP_MAGIC_INVALID:
      return "MMP_MAGIC_INVALID";
    case ErrorCode::MMP_SEQ_INVALID:
      return "MMP_SEQ_INVALID";
    case ErrorCode::MMP_ACTIVE_OR_DIRTY_MOUNT:
      return "MMP_ACTIVE_OR_DIRTY_MOUNT";
    case ErrorCode::MMP_CHECK_INTERVAL_INVALID:
      return "MMP_CHECK_INTERVAL_INVALID";
    case ErrorCode::MMP_NAME_INVALID:
      return "MMP_NAME_INVALID";
    case ErrorCode::MMP_CSUM_MISMATCH:
      return "MMP_CSUM_MISMATCH";
    case ErrorCode::BITMAP_OUT_OF_RANGE:
      return "BITMAP_OUT_OF_RANGE";
    case ErrorCode::BITMAP_CSUM_MISMATCH:
      return "BITMAP_CSUM_MISMATCH";
    case ErrorCode::FREE_BLOCK_COUNT_INCONSISTENT:
      return "FREE_BLOCK_COUNT_INCONSISTENT";
  }
  return "UNKNOWN";
}

std::uint32_t crc32c(std::uint32_t seed, const void* data,
                     std::size_t length) noexcept {
  if (data == nullptr) {
    return seed;
  }

  const auto* bytes = static_cast<const std::uint8_t*>(data);
  std::uint32_t crc = seed;
  for (std::size_t index = 0U; index < length; ++index) {
    const std::uint32_t table_index =
        (crc ^ static_cast<std::uint32_t>(bytes[index])) & 0xFFU;
    crc = kCrc32cTable.values[table_index] ^ (crc >> 8U);
  }
  return crc;
}

std::uint32_t ext4_csum_seed(const std::uint8_t uuid[16]) noexcept {
  return crc32c(kCrc32cSeed, uuid, 16U);
}

AuditReport audit_ext4_image(const std::uint8_t* image, std::size_t size) {
  AuditReport report;
  ImageView view(image, size);

  const std::uint64_t minimum_size =
      static_cast<std::uint64_t>(kExt4SuperblockOffset) +
      static_cast<std::uint64_t>(kExt4SuperblockSize);
  if (image == nullptr || view.size() < minimum_size) {
    add_finding(report, ErrorCode::IMAGE_TOO_SMALL, kNoGroup, 0U,
                "image does not contain the 1024-byte ext4 superblock");
    return report;
  }

  const std::uint8_t* sb =
      view.bytes(kExt4SuperblockOffset, kExt4SuperblockSize);
  if (sb == nullptr) {
    add_finding(report, ErrorCode::IMAGE_TOO_SMALL, kNoGroup, 0U,
                "superblock range is not readable");
    return report;
  }

  if (load_le16(sb + kSbMagic) != kExt4Magic) {
    add_finding(report, ErrorCode::SUPERBLOCK_MAGIC_INVALID, kNoGroup, 0U,
                "s_magic is not 0xEF53");
    Superblock integrity;
    integrity.feature_ro_compat = load_le32(sb + kSbFeatureRoCompat);
    integrity.checksum_type = sb[kSbChecksumType];
    integrity.has_metadata_csum =
        (integrity.feature_ro_compat &
         kExt4FeatureRoCompatMetadataCsum) != 0U;
    check_superblock(report, integrity, sb);
    return report;
  }

  Superblock superblock;
  superblock.log_block_size = load_le32(sb + kSbLogBlockSize);
  superblock.first_data_block = load_le32(sb + kSbFirstDataBlock);
  superblock.blocks_per_group = load_le32(sb + kSbBlocksPerGroup);
  superblock.inodes_per_group = load_le32(sb + kSbInodesPerGroup);
  superblock.feature_compat = load_le32(sb + kSbFeatureCompat);
  superblock.feature_incompat = load_le32(sb + kSbFeatureIncompat);
  superblock.feature_ro_compat = load_le32(sb + kSbFeatureRoCompat);
  superblock.desc_size = load_le16(sb + kSbDescSize);
  superblock.checksum_type = sb[kSbChecksumType];
  superblock.has_64bit =
      (superblock.feature_incompat & kExt4FeatureIncompat64Bit) != 0U;
  superblock.has_mmp =
      (superblock.feature_incompat & kExt4FeatureIncompatMmp) != 0U;
  superblock.has_metadata_csum =
      (superblock.feature_ro_compat & kExt4FeatureRoCompatMetadataCsum) != 0U;
  std::memcpy(superblock.uuid.data(), sb + kSbUuid,
              superblock.uuid.size());
  superblock.backup_bgs[0] = load_le32(sb + kSbBackupBgs);
  superblock.backup_bgs[1] = load_le32(sb + kSbBackupBgs + 4U);
  check_superblock(report, superblock, sb);

  if ((superblock.feature_incompat & kExt4FeatureIncompatMetaBg) != 0U ||
      (superblock.feature_ro_compat & kExt4FeatureRoCompatBigalloc) != 0U) {
    add_finding(report, ErrorCode::UNSUPPORTED_LAYOUT, kNoGroup, 0U,
                "meta_bg and bigalloc layouts are not supported");
    return report;
  }

  const std::uint32_t blocks_count_lo = load_le32(sb + kSbBlocksCountLo);
  const std::uint32_t blocks_count_hi = load_le32(sb + kSbBlocksCountHi);
  const std::uint32_t free_blocks_lo = load_le32(sb + kSbFreeBlocksCountLo);
  const std::uint32_t free_blocks_hi = load_le32(sb + kSbFreeBlocksCountHi);
  if (superblock.has_64bit) {
    superblock.blocks_count =
        static_cast<std::uint64_t>(blocks_count_lo) |
        (static_cast<std::uint64_t>(blocks_count_hi) << 32U);
    superblock.free_blocks_total =
        static_cast<std::uint64_t>(free_blocks_lo) |
        (static_cast<std::uint64_t>(free_blocks_hi) << 32U);
  } else {
    superblock.blocks_count = blocks_count_lo;
    superblock.free_blocks_total = free_blocks_lo;
  }

  if (superblock.log_block_size > 6U) {
    add_finding(report, ErrorCode::SUPERBLOCK_GEOMETRY_INVALID, kNoGroup, 0U,
                "s_log_block_size exceeds 6");
    return report;
  }
  superblock.block_size =
      static_cast<std::uint64_t>(1024U) << superblock.log_block_size;

  const std::uint16_t raw_inode_size = load_le16(sb + kSbInodeSize);
  superblock.inode_size =
      raw_inode_size == 0U ? 128U : static_cast<std::uint32_t>(raw_inode_size);
  superblock.mmp_block = load_le64(sb + kSbMmpBlock);

  bool geometry_valid = true;
  if (superblock.blocks_per_group == 0U ||
      static_cast<std::uint64_t>(superblock.blocks_per_group) >
          superblock.block_size * 8U) {
    geometry_valid = false;
  }
  if (superblock.inodes_per_group == 0U) {
    geometry_valid = false;
  }
  if (superblock.first_data_block >= superblock.blocks_count) {
    geometry_valid = false;
  }
  if (superblock.inode_size < 128U ||
      static_cast<std::uint64_t>(superblock.inode_size) >
          superblock.block_size) {
    geometry_valid = false;
  }
  if (!geometry_valid) {
    add_finding(report, ErrorCode::SUPERBLOCK_GEOMETRY_INVALID, kNoGroup, 0U,
                "invalid block or inode geometry");
    return report;
  }

  if (superblock.has_64bit) {
    if (superblock.desc_size != 64U) {
      add_finding(report, ErrorCode::UNSUPPORTED_DESCRIPTOR_SIZE, kNoGroup, 0U,
                  "64BIT requires s_desc_size == 64");
      return report;
    }
  } else if (superblock.desc_size != 32U) {
    add_finding(report, ErrorCode::UNSUPPORTED_DESCRIPTOR_SIZE, kNoGroup, 0U,
                "non-64BIT requires s_desc_size == 32");
    return report;
  }

  report.block_size = superblock.block_size;
  report.blocks_count = superblock.blocks_count;
  report.free_blocks_total = superblock.free_blocks_total;
  report.metadata_csum = superblock.has_metadata_csum;
  report.mmp = superblock.has_mmp;

  if (superblock.free_blocks_total > superblock.blocks_count) {
    add_finding(report, ErrorCode::FREE_BLOCK_COUNT_INCONSISTENT, kNoGroup,
                0U, "free_blocks_total exceeds blocks_count");
  }

  const std::uint64_t group_span =
      superblock.blocks_count - superblock.first_data_block;
  const std::uint64_t group_count =
      ceil_div(group_span, superblock.blocks_per_group);
  report.group_count = group_count;

  std::uint64_t gdt_start_block = 0U;
  if (!checked_add(superblock.first_data_block, 1U, gdt_start_block)) {
    add_finding(report, ErrorCode::GDT_OUT_OF_RANGE, kNoGroup, gdt_start_block,
                "primary GDT block number overflowed");
    return report;
  }

  std::uint64_t gdt_bytes = 0U;
  if (!checked_mul(group_count, superblock.desc_size, gdt_bytes)) {
    add_finding(report, ErrorCode::GDT_OUT_OF_RANGE, kNoGroup, gdt_start_block,
                "GDT byte count overflowed");
    return report;
  }
  const std::uint64_t gdt_blocks = ceil_div(gdt_bytes, superblock.block_size);
  std::uint64_t gdt_end_block = 0U;
  if (!checked_add(gdt_start_block, gdt_blocks, gdt_end_block) ||
      gdt_end_block > superblock.blocks_count) {
    add_finding(report, ErrorCode::GDT_OUT_OF_RANGE, kNoGroup, gdt_start_block,
                "primary GDT lies outside the filesystem");
    return report;
  }

  std::uint64_t gdt_offset = 0U;
  if (!checked_mul(gdt_start_block, superblock.block_size, gdt_offset)) {
    add_finding(report, ErrorCode::GDT_OUT_OF_RANGE, kNoGroup, gdt_start_block,
                "GDT byte offset overflowed");
    return report;
  }
  if (view.bytes(gdt_offset, gdt_bytes) == nullptr) {
    add_finding(report, ErrorCode::GDT_OUT_OF_RANGE, kNoGroup, gdt_start_block,
                "GDT is truncated by the image length");
    return report;
  }

  const std::uint32_t csum_seed = ext4_csum_seed(superblock.uuid.data());
  const std::uint64_t inode_table_bytes =
      static_cast<std::uint64_t>(superblock.inodes_per_group) *
      static_cast<std::uint64_t>(superblock.inode_size);
  const std::uint64_t inode_table_blocks =
      ceil_div(inode_table_bytes, superblock.block_size);

  std::vector<GroupDescriptor> groups;
  groups.reserve(static_cast<std::size_t>(group_count));
  std::vector<MetadataInterval> metadata_intervals;
  metadata_intervals.reserve(static_cast<std::size_t>(group_count) * 5U + 1U);

  std::uint64_t free_blocks_declared = 0U;
  bool free_blocks_sum_overflow = false;

  for (std::uint64_t group_index = 0U; group_index < group_count;
       ++group_index) {
    std::uint64_t descriptor_delta = 0U;
    std::uint64_t descriptor_offset = 0U;
    if (!checked_mul(group_index, superblock.desc_size,
                     descriptor_delta) ||
        !checked_add(gdt_offset, descriptor_delta, descriptor_offset)) {
      add_finding(report, ErrorCode::GDT_OUT_OF_RANGE, group_index,
                  gdt_start_block, "group descriptor offset overflowed");
      return report;
    }
    const std::uint8_t* descriptor =
        view.bytes(descriptor_offset, superblock.desc_size);
    if (descriptor == nullptr) {
      add_finding(report, ErrorCode::GDT_OUT_OF_RANGE, group_index,
                  gdt_start_block, "group descriptor is truncated");
      return report;
    }

    GroupDescriptor group;
    group.index = group_index;
    group.block_bitmap = load_le32(descriptor + kGdBlockBitmapLo);
    group.inode_bitmap = load_le32(descriptor + kGdInodeBitmapLo);
    group.inode_table = load_le32(descriptor + kGdInodeTableLo);
    group.free_blocks_count = load_le16(descriptor + kGdFreeBlocksCountLo);
    group.inode_table_blocks = inode_table_blocks;
    if (superblock.has_64bit) {
      group.block_bitmap |=
          static_cast<std::uint64_t>(load_le32(
              descriptor + kGdBlockBitmapHi))
          << 32U;
      group.inode_bitmap |=
          static_cast<std::uint64_t>(load_le32(
              descriptor + kGdInodeBitmapHi))
          << 32U;
      group.inode_table |=
          static_cast<std::uint64_t>(load_le32(
              descriptor + kGdInodeTableHi))
          << 32U;
      group.free_blocks_count |=
          static_cast<std::uint32_t>(load_le16(
              descriptor + kGdFreeBlocksCountHi))
          << 16U;
    }

    group.block_bitmap_csum =
        load_le16(descriptor + kGdBlockBitmapCsumLo);
    if (superblock.has_64bit) {
      group.block_bitmap_csum |=
          static_cast<std::uint32_t>(load_le16(
              descriptor + kGdBlockBitmapCsumHi))
          << 16U;
    }

    if (superblock.has_metadata_csum) {
      const std::uint16_t expected =
          load_le16(descriptor + kGdChecksum);
      const std::uint16_t actual = static_cast<std::uint16_t>(
          group_descriptor_checksum(descriptor, superblock.desc_size,
                                    csum_seed,
                                    static_cast<std::uint32_t>(group_index)));
      if (expected != actual) {
        add_finding(report, ErrorCode::GDT_CSUM_MISMATCH, group_index,
                    gdt_start_block,
                    "ext4_group_desc CRC32C does not match bg_checksum");
      }
    }

    const std::uint64_t inode_table_end =
        group.inode_table + inode_table_blocks;
    bool group_metadata_valid = true;
    if (group.block_bitmap >= superblock.blocks_count ||
        group.inode_bitmap >= superblock.blocks_count ||
        inode_table_end < group.inode_table ||
        inode_table_end > superblock.blocks_count) {
      group_metadata_valid = false;
    }

    if (!group_metadata_valid) {
      add_finding(report, ErrorCode::GROUP_METADATA_OUT_OF_RANGE, group_index,
                  group.block_bitmap,
                  "group bitmap or inode table lies outside [0, blocks_count)");
    } else {
      group.metadata_valid = true;
      add_metadata_interval(metadata_intervals, group.block_bitmap, 1U,
                            group_index, MetadataKind::kBlockBitmap);
      add_metadata_interval(metadata_intervals, group.inode_bitmap, 1U,
                            group_index, MetadataKind::kInodeBitmap);
      add_metadata_interval(metadata_intervals, group.inode_table,
                            inode_table_blocks, group_index,
                            MetadataKind::kInodeTable);
    }

    const std::uint8_t* bitmap = nullptr;
    const bool bitmap_in_image =
        group.block_bitmap < superblock.blocks_count &&
        view.block_bytes(group.block_bitmap, superblock.block_size, bitmap);
    std::uint64_t measured_free = 0U;
    if (!bitmap_in_image) {
      add_finding(report, ErrorCode::BITMAP_OUT_OF_RANGE, group_index,
                  group.block_bitmap,
                  "block bitmap block is outside the image");
    } else {
      const std::uint64_t bitmap_csum_bytes =
          static_cast<std::uint64_t>(superblock.blocks_per_group) / 8U;
      if (bitmap_csum_bytes > superblock.block_size) {
        add_finding(report, ErrorCode::BITMAP_OUT_OF_RANGE, group_index,
                    group.block_bitmap,
                    "block bitmap checksum range exceeds one block");
      } else if (superblock.has_metadata_csum) {
        const std::uint32_t calculated =
            crc32c(csum_seed, bitmap, static_cast<std::size_t>(
                                            bitmap_csum_bytes));
        const std::uint32_t calculated_stored =
            superblock.has_64bit ? calculated : (calculated & 0xFFFFU);
        const std::uint32_t expected =
            superblock.has_64bit
                ? group.block_bitmap_csum
                : (group.block_bitmap_csum & 0xFFFFU);
        if (calculated_stored != expected) {
          add_finding(report, ErrorCode::BITMAP_CSUM_MISMATCH, group_index,
                      group.block_bitmap,
                      "block bitmap CRC32C mismatch (calculated " +
                          std::to_string(calculated_stored) + ", expected " +
                          std::to_string(expected) + ")");
        }
      }

      std::uint64_t group_start = 0U;
      const bool group_start_ok =
          checked_mul(group_index, superblock.blocks_per_group, group_start) &&
          checked_add(group_start, superblock.first_data_block, group_start);
      if (!group_start_ok || group_start >= superblock.blocks_count) {
        add_finding(report, ErrorCode::GROUP_METADATA_OUT_OF_RANGE,
                    group_index, group.block_bitmap,
                    "block group start is outside the filesystem");
      } else {
        const std::uint64_t blocks_in_group = std::min<std::uint64_t>(
            superblock.blocks_per_group,
            superblock.blocks_count - group_start);
        for (std::uint64_t bit = 0U; bit < blocks_in_group; ++bit) {
          const std::size_t byte_index =
              static_cast<std::size_t>(bit / 8U);
          const std::uint8_t mask = static_cast<std::uint8_t>(
              1U << static_cast<unsigned int>(bit & 7U));
          if ((bitmap[byte_index] & mask) == 0U) {
            ++measured_free;
          }
        }
        if (measured_free !=
            static_cast<std::uint64_t>(group.free_blocks_count)) {
          add_finding(report, ErrorCode::FREE_BLOCK_COUNT_INCONSISTENT,
                      group_index, group.block_bitmap,
                      "bitmap free count does not match "
                      "bg_free_blocks_count");
        }
      }
    }

    if (!free_blocks_sum_overflow) {
      std::uint64_t updated = 0U;
      if (checked_add(free_blocks_declared,
                      static_cast<std::uint64_t>(group.free_blocks_count),
                      updated)) {
        free_blocks_declared = updated;
      } else {
        free_blocks_sum_overflow = true;
      }
    }

    groups.push_back(group);
  }

  for (std::uint64_t group_index = 0U; group_index < group_count;
       ++group_index) {
    std::uint64_t group_start = 0U;
    if (!checked_mul(group_index, superblock.blocks_per_group, group_start) ||
        !checked_add(group_start, superblock.first_data_block, group_start) ||
        group_start >= superblock.blocks_count) {
      continue;
    }
    if (group_has_superblock(group_index, superblock)) {
      add_metadata_interval(metadata_intervals, group_start, 1U, group_index,
                            MetadataKind::kSuperblock);
      std::uint64_t backup_gdt_end = 0U;
      if (checked_add(group_start + 1U, gdt_blocks, backup_gdt_end) &&
          backup_gdt_end <= superblock.blocks_count) {
        add_metadata_interval(metadata_intervals, group_start + 1U,
                              gdt_blocks, group_index,
                              MetadataKind::kGroupDescriptorTable);
      }
    }
  }

  check_metadata_overlaps(report, std::move(metadata_intervals));

  if (free_blocks_sum_overflow ||
      free_blocks_declared != superblock.free_blocks_total) {
    add_finding(report, ErrorCode::FREE_BLOCK_COUNT_INCONSISTENT, kNoGroup, 0U,
                "sum of bg_free_blocks_count does not match "
                "free_blocks_total");
  }

  if (superblock.has_mmp) {
    if (superblock.mmp_block <= superblock.first_data_block ||
        superblock.mmp_block >= superblock.blocks_count) {
      add_finding(report, ErrorCode::MMP_BLOCK_OUT_OF_RANGE, kNoGroup,
                  superblock.mmp_block,
                  "s_mmp_block is outside [first_data_block + 1, "
                  "blocks_count)");
    } else {
      for (const GroupDescriptor& group : groups) {
        if (!group.metadata_valid) {
          continue;
        }
        const std::uint64_t intervals[3][2] = {
            {group.block_bitmap, group.block_bitmap + 1U},
            {group.inode_bitmap, group.inode_bitmap + 1U},
            {group.inode_table, group.inode_table + inode_table_blocks}};
        for (std::size_t index = 0U; index < 3U; ++index) {
          if (superblock.mmp_block >= intervals[index][0] &&
              superblock.mmp_block < intervals[index][1]) {
            add_finding(report, ErrorCode::MMP_BLOCK_OVERLAP, group.index,
                        superblock.mmp_block,
                        "s_mmp_block overlaps group metadata");
            break;
          }
        }
      }

      for (std::uint64_t group_index = 0U; group_index < group_count;
           ++group_index) {
        if (!group_has_superblock(group_index, superblock)) {
          continue;
        }
        std::uint64_t group_start = 0U;
        if (!checked_mul(group_index, superblock.blocks_per_group,
                         group_start) ||
            !checked_add(group_start, superblock.first_data_block,
                         group_start)) {
          continue;
        }
        if (superblock.mmp_block == group_start) {
          add_finding(report, ErrorCode::MMP_BLOCK_OVERLAP, group_index,
                      superblock.mmp_block,
                      "s_mmp_block overlaps a superblock");
        }
        std::uint64_t backup_gdt_start = 0U;
        std::uint64_t backup_gdt_end = 0U;
        if (checked_add(group_start, 1U, backup_gdt_start) &&
            checked_add(backup_gdt_start, gdt_blocks, backup_gdt_end) &&
            superblock.mmp_block >= backup_gdt_start &&
            superblock.mmp_block < backup_gdt_end) {
          add_finding(report, ErrorCode::MMP_BLOCK_OVERLAP, group_index,
                      superblock.mmp_block,
                      "s_mmp_block overlaps a group descriptor table");
        }
      }

      const std::uint8_t* mmp = nullptr;
      if (!view.block_bytes(superblock.mmp_block, superblock.block_size,
                            mmp) ||
          superblock.block_size < kExt4SuperblockSize) {
        add_finding(report, ErrorCode::MMP_BLOCK_OUT_OF_RANGE, kNoGroup,
                    superblock.mmp_block,
                    "s_mmp_block is truncated by the image length");
      } else {
        if (load_le32(mmp + kMmpMagic) != kExt4MmpMagic) {
          add_finding(report, ErrorCode::MMP_MAGIC_INVALID, kNoGroup,
                      superblock.mmp_block, "mmp_magic is not 0x004D4D50");
        }

        const std::uint32_t sequence = load_le32(mmp + kMmpSeq);
        if (sequence == 0U || sequence > kExt4MmpSeqClean ||
            (sequence > kExt4MmpSeqActiveMax &&
             sequence != kExt4MmpSeqFsck &&
             sequence != kExt4MmpSeqClean)) {
          add_finding(report, ErrorCode::MMP_SEQ_INVALID, kNoGroup,
                      superblock.mmp_block,
                      "mmp_seq is not CLEAN, FSCK, or an active sequence");
        } else if (sequence != kExt4MmpSeqClean) {
          add_finding(report, ErrorCode::MMP_ACTIVE_OR_DIRTY_MOUNT, kNoGroup,
                      superblock.mmp_block,
                      sequence == kExt4MmpSeqFsck
                          ? "mmp_seq reports an active fsck"
                          : "mmp_seq reports an active mount");
        }

        const std::uint16_t check_interval =
            load_le16(mmp + kMmpCheckInterval);
        if (check_interval < kExt4MmpMinCheckInterval ||
            check_interval > kExt4MmpMaxCheckInterval) {
          add_finding(report, ErrorCode::MMP_CHECK_INTERVAL_INVALID, kNoGroup,
                      superblock.mmp_block,
                      "mmp_check_interval is outside the supported range");
        }

        if (!valid_mmp_name(mmp + kMmpNodeName, kMmpNodeNameSize)) {
          add_finding(report, ErrorCode::MMP_NAME_INVALID, kNoGroup,
                      superblock.mmp_block,
                      "mmp_nodename is unterminated or contains control "
                      "characters");
        }
        if (!valid_mmp_name(mmp + kMmpBdevName, kMmpBdevNameSize)) {
          add_finding(report, ErrorCode::MMP_NAME_INVALID, kNoGroup,
                      superblock.mmp_block,
                      "mmp_bdevname is unterminated or contains control "
                      "characters");
        }

        if (superblock.has_metadata_csum) {
          const std::uint32_t expected =
              load_le32(mmp + kMmpChecksum);
          const std::uint32_t calculated =
              crc32c(csum_seed, mmp, kMmpChecksumDataSize);
          if (expected != calculated) {
            add_finding(report, ErrorCode::MMP_CSUM_MISMATCH, kNoGroup,
                        superblock.mmp_block,
                        "ext4_mmp_struct CRC32C does not match "
                        "mmp_checksum");
          }
        }
      }
    }
  }

  return report;
}

}  // namespace ext4_audit
