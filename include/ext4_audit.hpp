#ifndef EXT4_AUDIT_HPP
#define EXT4_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ext4_audit {

inline constexpr std::uint32_t kExt4SuperblockOffset = 1024U;
inline constexpr std::uint32_t kExt4SuperblockSize = 1024U;
inline constexpr std::uint32_t kExt4Magic = 0xEF53U;

inline constexpr std::uint32_t kExt4FeatureIncompat64Bit = 0x0080U;
inline constexpr std::uint32_t kExt4FeatureIncompatMmp = 0x0100U;
inline constexpr std::uint32_t kExt4FeatureIncompatMetaBg = 0x0010U;
inline constexpr std::uint32_t kExt4FeatureRoCompatSparseSuper = 0x0001U;
inline constexpr std::uint32_t kExt4FeatureRoCompatBigalloc = 0x0200U;
inline constexpr std::uint32_t kExt4FeatureRoCompatMetadataCsum = 0x0400U;
inline constexpr std::uint32_t kExt4FeatureCompatSparseSuper2 = 0x0200U;

inline constexpr std::uint32_t kExt4ChecksumTypeCrc32c = 1U;
inline constexpr std::uint32_t kExt4MmpMagic = 0x004D4D50U;
inline constexpr std::uint32_t kExt4MmpSeqClean = 0xFF4D4D50U;
inline constexpr std::uint32_t kExt4MmpSeqFsck = 0xE24D4D50U;
inline constexpr std::uint32_t kExt4MmpSeqActiveMax = 0xE24D4D4FU;
inline constexpr std::uint16_t kExt4MmpMinCheckInterval = 3U;
inline constexpr std::uint16_t kExt4MmpMaxCheckInterval = 300U;

enum class ErrorCode : std::uint32_t {
  IMAGE_TOO_SMALL = 1,
  SUPERBLOCK_MAGIC_INVALID,
  SUPERBLOCK_GEOMETRY_INVALID,
  UNSUPPORTED_LAYOUT,
  UNSUPPORTED_DESCRIPTOR_SIZE,
  UNSUPPORTED_CHECKSUM_TYPE,
  SUPERBLOCK_CSUM_MISMATCH,
  GDT_OUT_OF_RANGE,
  GROUP_METADATA_OUT_OF_RANGE,
  GROUP_METADATA_OVERLAP,
  GDT_CSUM_MISMATCH,
  MMP_BLOCK_OUT_OF_RANGE,
  MMP_BLOCK_OVERLAP,
  MMP_MAGIC_INVALID,
  MMP_SEQ_INVALID,
  MMP_ACTIVE_OR_DIRTY_MOUNT,
  MMP_CHECK_INTERVAL_INVALID,
  MMP_NAME_INVALID,
  MMP_CSUM_MISMATCH,
  BITMAP_OUT_OF_RANGE,
  BITMAP_CSUM_MISMATCH,
  FREE_BLOCK_COUNT_INCONSISTENT
};

const char* error_code_name(ErrorCode code) noexcept;

struct AuditFinding {
  ErrorCode code;
  std::uint64_t group_index;
  std::uint64_t block;
  std::string detail;
};

struct AuditReport {
  std::vector<AuditFinding> findings;
  std::uint64_t block_size = 0;
  std::uint64_t blocks_count = 0;
  std::uint64_t free_blocks_total = 0;
  std::uint64_t group_count = 0;
  bool metadata_csum = false;
  bool mmp = false;

  bool safe_to_mount() const noexcept { return findings.empty(); }
};

// Computes the ext4-style CRC32C state. The initial value is fed directly and
// no final XOR is applied, matching the Linux kernel's ext4 checksum usage.
std::uint32_t crc32c(std::uint32_t seed, const void* data,
                     std::size_t length) noexcept;

// Returns crc32c(~0U, uuid, 16), the seed used by ext4 metadata checksums.
std::uint32_t ext4_csum_seed(const std::uint8_t uuid[16]) noexcept;

// Performs a read-only safety audit of a complete ext4 image held in memory.
// The result is safe only when no findings were recorded.
AuditReport audit_ext4_image(const std::uint8_t* image, std::size_t size);

inline AuditReport audit_ext4_image(
    const std::vector<std::uint8_t>& image) {
  return audit_ext4_image(image.data(), image.size());
}

}  // namespace ext4_audit

#endif  // EXT4_AUDIT_HPP
