#include "ext4_audit.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

constexpr std::uint32_t kBlockSize = 1024U;
constexpr std::uint32_t kBlocksPerGroup = 1024U;
constexpr std::uint32_t kFirstDataBlock = 1U;
constexpr std::uint32_t kInodesPerGroup = 64U;
constexpr std::uint32_t kInodeSize = 128U;
constexpr std::uint64_t kInodeTableBlocks = 8U;
constexpr std::uint64_t kBlocksCount =
    static_cast<std::uint64_t>(kFirstDataBlock) +
    3U * static_cast<std::uint64_t>(kBlocksPerGroup) - 73U;
constexpr std::uint64_t kMmpBlock = 2800U;
constexpr std::uint32_t kSuperblockOffset = 1024U;
constexpr std::uint32_t kGroupDescriptorOffset = 2U * kBlockSize;
constexpr std::uint32_t kDescriptorSize = 64U;

constexpr std::array<std::uint32_t, 3U> kBlockBitmaps{3U, 13U, 23U};
constexpr std::array<std::uint32_t, 3U> kInodeBitmaps{4U, 14U, 24U};
constexpr std::array<std::uint32_t, 3U> kInodeTables{5U, 15U, 25U};
constexpr std::array<std::uint8_t, 16U> kUuid{
    0x21U, 0x43U, 0x65U, 0x87U, 0xA9U, 0xCBU, 0xEDU, 0x0FU,
    0x10U, 0x32U, 0x54U, 0x76U, 0x98U, 0xBAU, 0xDCU, 0xFEU};

int g_failures = 0;

void check(bool condition, const std::string& message) {
  if (!condition) {
    ++g_failures;
    std::cerr << "FAIL: " << message << '\n';
  }
}

void put_le16(std::vector<std::uint8_t>& image, std::uint64_t offset,
              std::uint16_t value) {
  image[static_cast<std::size_t>(offset)] =
      static_cast<std::uint8_t>(value & 0xFFU);
  image[static_cast<std::size_t>(offset + 1U)] =
      static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
}

void put_le32(std::vector<std::uint8_t>& image, std::uint64_t offset,
              std::uint32_t value) {
  image[static_cast<std::size_t>(offset)] =
      static_cast<std::uint8_t>(value & 0xFFU);
  image[static_cast<std::size_t>(offset + 1U)] =
      static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
  image[static_cast<std::size_t>(offset + 2U)] =
      static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
  image[static_cast<std::size_t>(offset + 3U)] =
      static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

void put_le64(std::vector<std::uint8_t>& image, std::uint64_t offset,
              std::uint64_t value) {
  put_le32(image, offset, static_cast<std::uint32_t>(value & 0xFFFFFFFFU));
  put_le32(image, offset + 4U, static_cast<std::uint32_t>(value >> 32U));
}

std::uint32_t csum_seed(const std::vector<std::uint8_t>& image) {
  return ext4_audit::ext4_csum_seed(
      image.data() + kSuperblockOffset + 0x68U);
}

std::uint32_t descriptor_size(const std::vector<std::uint8_t>& image) {
  return static_cast<std::uint32_t>(
             image[static_cast<std::size_t>(kSuperblockOffset + 0xFEU)]) |
         (static_cast<std::uint32_t>(
              image[static_cast<std::size_t>(kSuperblockOffset + 0xFFU)])
          << 8U);
}

void refresh_superblock_csum(std::vector<std::uint8_t>& image) {
  const std::uint32_t checksum = ext4_audit::crc32c(
      0xFFFFFFFFU, image.data() + kSuperblockOffset, 1020U);
  put_le32(image, kSuperblockOffset + 0x3FCU, checksum);
}

void refresh_mmp_csum(std::vector<std::uint8_t>& image) {
  const std::uint64_t offset = kMmpBlock * kBlockSize;
  const std::uint32_t checksum =
      ext4_audit::crc32c(csum_seed(image), image.data() + offset, 1020U);
  put_le32(image, offset + 0x3FCU, checksum);
}

void refresh_group_descriptor_csum(std::vector<std::uint8_t>& image,
                                   std::uint32_t group) {
  const std::uint32_t size = descriptor_size(image);
  const std::uint64_t offset =
      static_cast<std::uint64_t>(kGroupDescriptorOffset) +
      static_cast<std::uint64_t>(group) * size;
  std::array<std::uint8_t, 64U> descriptor{};
  std::memcpy(descriptor.data(), image.data() + offset,
              static_cast<std::size_t>(size));
  descriptor[0x1EU] = 0U;
  descriptor[0x1FU] = 0U;

  std::array<std::uint8_t, 4U> group_bytes{};
  group_bytes[0] = static_cast<std::uint8_t>(group & 0xFFU);
  group_bytes[1] = static_cast<std::uint8_t>((group >> 8U) & 0xFFU);
  group_bytes[2] = static_cast<std::uint8_t>((group >> 16U) & 0xFFU);
  group_bytes[3] = static_cast<std::uint8_t>((group >> 24U) & 0xFFU);
  std::uint32_t checksum =
      ext4_audit::crc32c(csum_seed(image), group_bytes.data(),
                         group_bytes.size());
  checksum =
      ext4_audit::crc32c(checksum, descriptor.data(), size);
  put_le16(image, offset + 0x1EU,
           static_cast<std::uint16_t>(checksum & 0xFFFFU));
}

void refresh_bitmap_checksums(std::vector<std::uint8_t>& image,
                              std::uint32_t group) {
  const std::uint32_t size = descriptor_size(image);
  const std::uint64_t descriptor_offset =
      static_cast<std::uint64_t>(kGroupDescriptorOffset) +
      static_cast<std::uint64_t>(group) * size;
  const std::uint64_t bitmap_offset =
      static_cast<std::uint64_t>(kBlockBitmaps[group]) * kBlockSize;
  const std::uint32_t checksum =
      ext4_audit::crc32c(csum_seed(image), image.data() + bitmap_offset,
                         kBlocksPerGroup / 8U);
  put_le16(image, descriptor_offset + 0x18U,
           static_cast<std::uint16_t>(checksum & 0xFFFFU));
  if (size >= kDescriptorSize) {
    put_le16(image, descriptor_offset + 0x38U,
             static_cast<std::uint16_t>((checksum >> 16U) & 0xFFFFU));
  }
}

std::uint64_t group_start(std::uint32_t group) {
  return static_cast<std::uint64_t>(kFirstDataBlock) +
         static_cast<std::uint64_t>(group) * kBlocksPerGroup;
}

void mark_free(std::vector<std::uint8_t>& bitmap, std::uint64_t bit) {
  const std::uint64_t byte_index = bit / 8U;
  const std::uint8_t mask = static_cast<std::uint8_t>(
      1U << static_cast<unsigned int>(bit & 7U));
  bitmap[static_cast<std::size_t>(byte_index)] &=
      static_cast<std::uint8_t>(~mask);
}

std::vector<std::uint8_t> make_valid_image() {
  std::vector<std::uint8_t> image(
      static_cast<std::size_t>(kBlocksCount * kBlockSize), 0U);
  std::vector<bool> reserved(static_cast<std::size_t>(kBlocksCount), false);
  std::memcpy(image.data() + kSuperblockOffset + 0x68U, kUuid.data(),
              kUuid.size());
  put_le16(image, kSuperblockOffset + 0x0FEU, kDescriptorSize);

  const auto reserve = [&reserved](std::uint64_t begin, std::uint64_t length) {
    for (std::uint64_t block = begin; block < begin + length; ++block) {
      reserved[static_cast<std::size_t>(block)] = true;
    }
  };

  // sparse_super places backups in groups 0 and 1 for this small image.
  reserve(group_start(0U), 1U);
  reserve(group_start(0U) + 1U, 1U);
  reserve(group_start(1U), 1U);
  reserve(group_start(1U) + 1U, 1U);

  for (std::uint32_t group = 0U; group < 3U; ++group) {
    reserve(kBlockBitmaps[group], 1U);
    reserve(kInodeBitmaps[group], 1U);
    reserve(kInodeTables[group], kInodeTableBlocks);
  }
  reserve(kMmpBlock, 1U);

  std::array<std::uint32_t, 3U> free_counts{};
  for (std::uint32_t group = 0U; group < 3U; ++group) {
    const std::uint64_t start = group_start(group);
    const std::uint64_t valid_blocks = std::min<std::uint64_t>(
        kBlocksPerGroup, kBlocksCount - start);
    std::vector<std::uint8_t> bitmap(
        static_cast<std::size_t>(kBlocksPerGroup / 8U), 0xFFU);
    std::uint32_t free_count = 0U;
    for (std::uint64_t bit = 0U; bit < valid_blocks; ++bit) {
      if (!reserved[static_cast<std::size_t>(start + bit)]) {
        mark_free(bitmap, bit);
        ++free_count;
      }
    }
    free_counts[group] = free_count;
    std::memcpy(image.data() + kBlockBitmaps[group] * kBlockSize,
                bitmap.data(), bitmap.size());
  }

  for (std::uint32_t group = 0U; group < 3U; ++group) {
    const std::uint64_t descriptor_offset =
        static_cast<std::uint64_t>(kGroupDescriptorOffset) +
        static_cast<std::uint64_t>(group) * kDescriptorSize;
    put_le32(image, descriptor_offset + 0x00U, kBlockBitmaps[group]);
    put_le32(image, descriptor_offset + 0x04U, kInodeBitmaps[group]);
    put_le32(image, descriptor_offset + 0x08U, kInodeTables[group]);
    put_le16(image, descriptor_offset + 0x0CU,
             static_cast<std::uint16_t>(free_counts[group]));
    put_le16(image, descriptor_offset + 0x0EU,
             static_cast<std::uint16_t>(kInodesPerGroup));
    put_le32(image, descriptor_offset + 0x20U, 0U);
    put_le32(image, descriptor_offset + 0x24U, 0U);
    put_le32(image, descriptor_offset + 0x28U, 0U);
    refresh_bitmap_checksums(image, group);
    refresh_group_descriptor_csum(image, group);
  }

  const std::uint64_t mmp_offset = kMmpBlock * kBlockSize;
  put_le32(image, mmp_offset + 0x00U, ext4_audit::kExt4MmpMagic);
  put_le32(image, mmp_offset + 0x04U, ext4_audit::kExt4MmpSeqClean);
  put_le64(image, mmp_offset + 0x08U, 0x1122334455667788ULL);
  const char node_name[] = "audit-node";
  const char device_name[] = "/dev/vdb";
  std::memcpy(image.data() + mmp_offset + 0x10U, node_name,
              sizeof(node_name));
  std::memcpy(image.data() + mmp_offset + 0x50U, device_name,
              sizeof(device_name));
  put_le16(image, mmp_offset + 0x70U, 5U);
  refresh_mmp_csum(image);

  put_le32(image, kSuperblockOffset + 0x000U,
           kInodesPerGroup * 3U);
  put_le32(image, kSuperblockOffset + 0x004U,
           static_cast<std::uint32_t>(kBlocksCount));
  put_le32(image, kSuperblockOffset + 0x00CU,
           free_counts[0] + free_counts[1] + free_counts[2]);
  put_le32(image, kSuperblockOffset + 0x014U, kFirstDataBlock);
  put_le32(image, kSuperblockOffset + 0x018U, 0U);
  put_le32(image, kSuperblockOffset + 0x020U, kBlocksPerGroup);
  put_le32(image, kSuperblockOffset + 0x028U, kInodesPerGroup);
  put_le16(image, kSuperblockOffset + 0x038U, ext4_audit::kExt4Magic);
  put_le32(image, kSuperblockOffset + 0x04CU, 1U);
  put_le16(image, kSuperblockOffset + 0x058U,
           static_cast<std::uint16_t>(kInodeSize));
  put_le32(image, kSuperblockOffset + 0x060U,
           ext4_audit::kExt4FeatureIncompat64Bit |
               ext4_audit::kExt4FeatureIncompatMmp);
  put_le32(image, kSuperblockOffset + 0x064U,
           ext4_audit::kExt4FeatureRoCompatSparseSuper |
               ext4_audit::kExt4FeatureRoCompatMetadataCsum);
  put_le32(image, kSuperblockOffset + 0x154U, 0U);
  put_le32(image, kSuperblockOffset + 0x15CU, 0U);
  put_le64(image, kSuperblockOffset + 0x16CU, kMmpBlock);
  put_le16(image, kSuperblockOffset + 0x0FEU, kDescriptorSize);
  image[static_cast<std::size_t>(kSuperblockOffset + 0x179U)] = 1U;
  refresh_superblock_csum(image);

  return image;
}

bool has_code(const ext4_audit::AuditReport& report,
              ext4_audit::ErrorCode code) {
  return std::any_of(
      report.findings.begin(), report.findings.end(),
      [code](const ext4_audit::AuditFinding& finding) {
        return finding.code == code;
      });
}

void print_report_if_failed(const ext4_audit::AuditReport& report,
                            const std::string& test_name) {
  if (report.findings.empty()) {
    return;
  }
  std::cerr << test_name << " findings:";
  for (const ext4_audit::AuditFinding& finding : report.findings) {
    std::cerr << " [" << ext4_audit::error_code_name(finding.code) << ": "
              << finding.detail << "]";
  }
  std::cerr << '\n';
}

void expect_valid(const std::vector<std::uint8_t>& image,
                  const std::string& test_name) {
  const ext4_audit::AuditReport report = ext4_audit::audit_ext4_image(image);
  print_report_if_failed(report, test_name);
  check(report.safe_to_mount(), test_name + " should be safe");
  check(report.group_count == 3U, test_name + " group count");
  check(report.block_size == kBlockSize, test_name + " block size");
  check(report.blocks_count == kBlocksCount, test_name + " block count");
  check(report.metadata_csum, test_name + " metadata checksum flag");
  check(report.mmp, test_name + " MMP flag");
}

void expect_code(const std::vector<std::uint8_t>& image,
                 ext4_audit::ErrorCode code, const std::string& test_name) {
  const ext4_audit::AuditReport report = ext4_audit::audit_ext4_image(image);
  print_report_if_failed(report, test_name);
  check(!report.safe_to_mount(), test_name + " should be rejected");
  check(has_code(report, code),
        test_name + " should report " + ext4_audit::error_code_name(code));
}

void test_crc32c_vector() {
  const char text[] = "123456789";
  const std::uint32_t checksum =
      ext4_audit::crc32c(0xFFFFFFFFU, text, 9U);
  check(checksum == 0x1CF96D7CU,
        "ext4-style CRC32C without final XOR");
}

void test_valid_image() {
  expect_valid(make_valid_image(), "valid 64-bit image");
}

void test_32_bit_metadata_csum_image() {
  std::vector<std::uint8_t> image = make_valid_image();
  std::array<std::array<std::uint8_t, 32U>, 3U> packed{};
  for (std::uint32_t group = 0U; group < 3U; ++group) {
    const std::uint64_t offset =
        static_cast<std::uint64_t>(kGroupDescriptorOffset) +
        static_cast<std::uint64_t>(group) * kDescriptorSize;
    std::memcpy(packed[group].data(), image.data() + offset,
                packed[group].size());
  }
  for (std::uint32_t group = 0U; group < 3U; ++group) {
    const std::uint64_t offset =
        static_cast<std::uint64_t>(kGroupDescriptorOffset) +
        static_cast<std::uint64_t>(group) * 32U;
    std::memcpy(image.data() + offset, packed[group].data(),
                packed[group].size());
  }
  put_le32(image, kSuperblockOffset + 0x060U,
           ext4_audit::kExt4FeatureIncompatMmp);
  put_le16(image, kSuperblockOffset + 0x0FEU, 32U);
  for (std::uint32_t group = 0U; group < 3U; ++group) {
    refresh_group_descriptor_csum(image, group);
  }
  refresh_superblock_csum(image);
  expect_valid(image, "valid 32-bit image");
}

void test_superblock_csum_tamper() {
  std::vector<std::uint8_t> image = make_valid_image();
  image[static_cast<std::size_t>(kSuperblockOffset + 0x78U)] ^= 0x01U;
  expect_code(image, ext4_audit::ErrorCode::SUPERBLOCK_CSUM_MISMATCH,
              "superblock checksum tamper");
}

void test_superblock_magic_tamper_also_fails_csum() {
  std::vector<std::uint8_t> image = make_valid_image();
  image[static_cast<std::size_t>(kSuperblockOffset + 0x38U)] ^= 0x01U;
  const ext4_audit::AuditReport report =
      ext4_audit::audit_ext4_image(image);
  print_report_if_failed(report, "superblock magic tamper");
  check(has_code(report, ext4_audit::ErrorCode::SUPERBLOCK_MAGIC_INVALID),
        "superblock magic tamper should report invalid magic");
  check(has_code(report, ext4_audit::ErrorCode::SUPERBLOCK_CSUM_MISMATCH),
        "superblock magic tamper should also report checksum mismatch");
}

void test_unsupported_meta_bg_layout() {
  std::vector<std::uint8_t> image = make_valid_image();
  const std::uint32_t incompatible =
      static_cast<std::uint32_t>(
          image[static_cast<std::size_t>(kSuperblockOffset + 0x60U)]) |
      (static_cast<std::uint32_t>(
           image[static_cast<std::size_t>(kSuperblockOffset + 0x61U)])
       << 8U) |
      (static_cast<std::uint32_t>(
           image[static_cast<std::size_t>(kSuperblockOffset + 0x62U)])
       << 16U) |
      (static_cast<std::uint32_t>(
           image[static_cast<std::size_t>(kSuperblockOffset + 0x63U)])
       << 24U);
  put_le32(image, kSuperblockOffset + 0x60U,
           incompatible | ext4_audit::kExt4FeatureIncompatMetaBg);
  refresh_superblock_csum(image);
  expect_code(image, ext4_audit::ErrorCode::UNSUPPORTED_LAYOUT,
              "meta_bg layout rejection");
}

void test_metadata_csum_feature_clear_detected() {
  std::vector<std::uint8_t> image = make_valid_image();
  image[static_cast<std::size_t>(kSuperblockOffset + 0x65U)] &=
      static_cast<std::uint8_t>(~0x04U);
  expect_code(image, ext4_audit::ErrorCode::SUPERBLOCK_CSUM_MISMATCH,
              "metadata_csum feature-bit clear");
}

void test_mmp_csum_tamper() {
  std::vector<std::uint8_t> image = make_valid_image();
  image[static_cast<std::size_t>(kMmpBlock * kBlockSize + 8U)] ^= 0x01U;
  expect_code(image, ext4_audit::ErrorCode::MMP_CSUM_MISMATCH,
              "MMP checksum tamper");
}

void test_mmp_overlaps_block_bitmap() {
  std::vector<std::uint8_t> image = make_valid_image();
  put_le64(image, kSuperblockOffset + 0x16CU, kBlockBitmaps[1]);
  refresh_superblock_csum(image);
  expect_code(image, ext4_audit::ErrorCode::MMP_BLOCK_OVERLAP,
              "MMP block overlaps block bitmap");
}

void test_mmp_active_sequence() {
  std::vector<std::uint8_t> image = make_valid_image();
  put_le32(image, kMmpBlock * kBlockSize + 0x04U, 1U);
  refresh_mmp_csum(image);
  expect_code(image, ext4_audit::ErrorCode::MMP_ACTIVE_OR_DIRTY_MOUNT,
              "active MMP sequence");
}

void test_mmp_fsck_sequence() {
  std::vector<std::uint8_t> image = make_valid_image();
  put_le32(image, kMmpBlock * kBlockSize + 0x04U,
           ext4_audit::kExt4MmpSeqFsck);
  refresh_mmp_csum(image);
  expect_code(image, ext4_audit::ErrorCode::MMP_ACTIVE_OR_DIRTY_MOUNT,
              "fsck MMP sequence");
}

void test_mmp_invalid_sequence() {
  std::vector<std::uint8_t> image = make_valid_image();
  put_le32(image, kMmpBlock * kBlockSize + 0x04U, 0U);
  refresh_mmp_csum(image);
  expect_code(image, ext4_audit::ErrorCode::MMP_SEQ_INVALID,
              "invalid MMP sequence");
}

void test_mmp_sequence_gap() {
  std::vector<std::uint8_t> image = make_valid_image();
  put_le32(image, kMmpBlock * kBlockSize + 0x04U,
           ext4_audit::kExt4MmpSeqActiveMax + 2U);
  refresh_mmp_csum(image);
  expect_code(image, ext4_audit::ErrorCode::MMP_SEQ_INVALID,
              "MMP sequence outside the defined states");
}

void test_mmp_bad_name() {
  std::vector<std::uint8_t> image = make_valid_image();
  image[static_cast<std::size_t>(kMmpBlock * kBlockSize + 0x10U)] = 0x01U;
  refresh_mmp_csum(image);
  expect_code(image, ext4_audit::ErrorCode::MMP_NAME_INVALID,
              "MMP control character in node name");
}

void test_group_overlapping_inode_tables() {
  std::vector<std::uint8_t> image = make_valid_image();
  const std::uint64_t descriptor_offset =
      kGroupDescriptorOffset + 1U * kDescriptorSize;
  put_le32(image, descriptor_offset + 0x08U, kInodeTables[0]);
  put_le32(image, descriptor_offset + 0x28U, 0U);
  refresh_group_descriptor_csum(image, 1U);
  expect_code(image, ext4_audit::ErrorCode::GROUP_METADATA_OVERLAP,
              "overlapping inode tables");
}

void test_group_overlapping_block_bitmaps() {
  std::vector<std::uint8_t> image = make_valid_image();
  const std::uint64_t descriptor_offset =
      kGroupDescriptorOffset + 2U * kDescriptorSize;
  put_le32(image, descriptor_offset + 0x00U, kBlockBitmaps[1]);
  put_le32(image, descriptor_offset + 0x20U, 0U);
  refresh_group_descriptor_csum(image, 2U);
  expect_code(image, ext4_audit::ErrorCode::GROUP_METADATA_OVERLAP,
              "overlapping block bitmaps");
}

void test_gdt_csum_tamper() {
  std::vector<std::uint8_t> image = make_valid_image();
  image[static_cast<std::size_t>(kGroupDescriptorOffset + 0x3CU)] ^= 0x01U;
  expect_code(image, ext4_audit::ErrorCode::GDT_CSUM_MISMATCH,
              "GDT checksum tamper");
}

void test_bitmap_csum_tamper() {
  std::vector<std::uint8_t> image = make_valid_image();
  const std::uint64_t bitmap_offset =
      static_cast<std::uint64_t>(kBlockBitmaps[0]) * kBlockSize;
  image[static_cast<std::size_t>(bitmap_offset)] ^= 0x08U;
  expect_code(image, ext4_audit::ErrorCode::BITMAP_CSUM_MISMATCH,
              "block bitmap checksum tamper");
}

void test_bitmap_free_count_mismatch() {
  std::vector<std::uint8_t> image = make_valid_image();
  const std::uint64_t descriptor_offset =
      kGroupDescriptorOffset + 1U * kDescriptorSize;
  const std::uint16_t free_count =
      static_cast<std::uint16_t>(image[static_cast<std::size_t>(
                                     descriptor_offset + 0x0CU)] |
                                 (static_cast<std::uint16_t>(
                                      image[static_cast<std::size_t>(
                                          descriptor_offset + 0x0DU)])
                                  << 8U));
  put_le16(image, descriptor_offset + 0x0CU,
           static_cast<std::uint16_t>(free_count - 1U));
  refresh_group_descriptor_csum(image, 1U);

  const std::uint32_t superblock_free =
      static_cast<std::uint32_t>(image[kSuperblockOffset + 0x0CU]) |
      (static_cast<std::uint32_t>(
           image[kSuperblockOffset + 0x0DU])
       << 8U) |
      (static_cast<std::uint32_t>(
           image[kSuperblockOffset + 0x0EU])
       << 16U) |
      (static_cast<std::uint32_t>(
           image[kSuperblockOffset + 0x0FU])
       << 24U);
  put_le32(image, kSuperblockOffset + 0x0CU, superblock_free - 1U);
  refresh_superblock_csum(image);

  expect_code(image, ext4_audit::ErrorCode::FREE_BLOCK_COUNT_INCONSISTENT,
              "bitmap free count mismatch");
}

}  // namespace

int main() {
  test_crc32c_vector();
  test_valid_image();
  test_32_bit_metadata_csum_image();
  test_superblock_csum_tamper();
  test_superblock_magic_tamper_also_fails_csum();
  test_unsupported_meta_bg_layout();
  test_metadata_csum_feature_clear_detected();
  test_mmp_csum_tamper();
  test_mmp_overlaps_block_bitmap();
  test_mmp_active_sequence();
  test_mmp_fsck_sequence();
  test_mmp_invalid_sequence();
  test_mmp_sequence_gap();
  test_mmp_bad_name();
  test_group_overlapping_inode_tables();
  test_group_overlapping_block_bitmaps();
  test_gdt_csum_tamper();
  test_bitmap_csum_tamper();
  test_bitmap_free_count_mismatch();

  if (g_failures != 0) {
    std::cerr << g_failures << " test assertion(s) failed\n";
    return 1;
  }
  std::cout << "all ext4 safety audit tests passed\n";
  return 0;
}
