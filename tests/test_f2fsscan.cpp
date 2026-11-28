#include <cstring>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

#include "f2fsscan/f2fsscan.h"
#include "test_image_builder.h"

namespace {

using f2fsscan::ScanError;
using f2fsscan::ScanResult;
using f2fsscan::testutil::ImageBuilder;
using f2fsscan::testutil::block_byte;
using f2fsscan::testutil::wr_u16;
using f2fsscan::testutil::wr_u32;
using f2fsscan::testutil::wr_u64;

namespace disk = f2fsscan::disk;

int g_checks = 0;
int g_failures = 0;
std::string g_current_test;

void check(bool condition, const std::string& detail) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::cerr << "  FAIL [" << g_current_test << "]: " << detail << '\n';
  }
}

void expect_ok(const ScanResult& result) {
  check(static_cast<bool>(result),
        "expected success but got " +
            std::string(f2fsscan::scan_error_name(result.error)) + ": " +
            result.message);
}

void expect_error(const ScanResult& result, ScanError expected) {
  check(result.error == expected,
        "expected error " +
            std::string(f2fsscan::scan_error_name(expected)) + " but got " +
            std::string(f2fsscan::scan_error_name(result.error)) + ": " +
            result.message);
}

void run(const std::string& name, const std::function<void()>& body) {
  g_current_test = name;
  std::cout << "[ RUN  ] " << name << '\n';
  body();
  std::cout << "[ DONE ] " << name << '\n';
}

// ---------------------------------------------------------------------------
// CRC32 known-answer tests
// ---------------------------------------------------------------------------

void test_crc32_known_answers() {
  const uint8_t sample[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
  // The classic check value 0xCBF43926 uses init=0xFFFFFFFF plus a final XOR.
  // F2FS instead seeds crc32_le with the superblock magic and keeps the raw
  // value, so validate the routine itself with the zlib convention here.
  const uint32_t crc =
      f2fsscan::crc32(0xFFFFFFFFU, sample, sizeof(sample)) ^ 0xFFFFFFFFU;
  check(crc == 0xCBF43926U, "CRC32(\"123456789\") must be 0xCBF43926");

  check(f2fsscan::crc32(disk::kMagic, nullptr, 0) == disk::kMagic,
        "CRC32 of an empty region must return the seed");
}

// ---------------------------------------------------------------------------
// Happy path
// ---------------------------------------------------------------------------

void test_valid_minimal_image() {
  ImageBuilder builder;
  builder.build_default();
  const ScanResult result = builder.scan();
  expect_ok(result);
  check(result.geometry.segment_count == ImageBuilder::kSbSegmentCount,
        "segment_count populated (got " +
            std::to_string(result.geometry.segment_count) + ")");
  check(result.geometry.main_blkaddr == ImageBuilder::kMainAddr,
        "main_blkaddr populated");
  check(result.checkpoint.checkpoint_ver == 100,
        "checkpoint version populated");
  check(result.active_nat_entries == 1, "one active NAT entry");
  check(result.audited_node_blocks == 1, "one audited node block");
}

void test_streaming_callback() {
  ImageBuilder builder;
  builder.build_default();
  const auto& image = builder.bytes();
  f2fsscan::ReadCallback cb = [&](uint64_t offset, uint8_t* dst,
                                  uint32_t length) {
    if (offset + static_cast<uint64_t>(length) > image.size()) return false;
    std::memcpy(dst, image.data() + offset, length);
    return true;
  };
  expect_ok(f2fsscan::scan(cb, static_cast<uint64_t>(image.size())));
}

void test_image_too_small() {
  std::vector<uint8_t> tiny(1024, 0);
  expect_error(f2fsscan::scan(tiny.data(), tiny.size()),
               ScanError::kImageTooSmall);
}

// ---------------------------------------------------------------------------
// Superblock attacks
// ---------------------------------------------------------------------------

void test_bad_magic() {
  ImageBuilder builder;
  builder.build_default();
  wr_u32(builder.bytes(), disk::kSuper1Offset + disk::kSbMagic, 0xDEADBEEF);
  expect_error(builder.scan(), ScanError::kSuperblockMagic);
}

void test_bad_geometry_logs() {
  ImageBuilder builder;
  builder.build_default();
  wr_u16(builder.bytes(), disk::kSuper1Offset + disk::kSbLogBlocksPerSeg, 8);
  wr_u16(builder.bytes(), disk::kSuper2Offset + disk::kSbLogBlocksPerSeg, 8);
  expect_error(builder.scan(), ScanError::kSuperblockGeometry);
}

void test_superblock_copies_diverge() {
  ImageBuilder builder;
  builder.build_default();
  wr_u32(builder.bytes(), disk::kSuper2Offset + disk::kSbSegmentCountMain,
         ImageBuilder::kMainSegs + 1);
  expect_error(builder.scan(), ScanError::kSuperblockMismatch);
}

void test_region_overlap() {
  ImageBuilder builder;
  // NAT start pulled one segment earlier so NAT overlaps the SIT region.
  const uint32_t overlapping_nat = ImageBuilder::kSitAddr;
  for (uint64_t sb_offset :
       {disk::kSuper1Offset, disk::kSuper2Offset}) {
    builder.write_superblock(
        sb_offset, ImageBuilder::kCpSegs, ImageBuilder::kSitSegs,
        ImageBuilder::kNatSegs, ImageBuilder::kSsaSegs,
        ImageBuilder::kMainSegs, ImageBuilder::kCpAddr,
        ImageBuilder::kSitAddr, overlapping_nat, ImageBuilder::kSsaAddr,
        ImageBuilder::kMainAddr);
  }
  expect_error(builder.scan(), ScanError::kRegionOverlap);
}

void test_region_out_of_image() {
  ImageBuilder builder;
  builder.build_default();
  const uint32_t inflated_main = ImageBuilder::kMainSegs + 1;
  for (uint64_t sb_offset :
       {disk::kSuper1Offset, disk::kSuper2Offset}) {
    builder.write_superblock(
        sb_offset, ImageBuilder::kCpSegs, ImageBuilder::kSitSegs,
        ImageBuilder::kNatSegs, ImageBuilder::kSsaSegs, inflated_main);
  }
  expect_error(builder.scan(), ScanError::kRegionOutOfImage);
}

// ---------------------------------------------------------------------------
// Checkpoint attacks / selection
// ---------------------------------------------------------------------------

void test_dual_cp_newer_wins() {
  ImageBuilder builder;
  builder.build_default();
  builder.write_checkpoint(
      ImageBuilder::kCpAddr + disk::kBlocksPerSegment, 101);
  const ScanResult result = builder.scan();
  expect_ok(result);
  check(result.checkpoint.block_index ==
            ImageBuilder::kCpAddr + disk::kBlocksPerSegment,
        "newer CP2 must be selected as active");
  check(result.checkpoint.checkpoint_ver == 101,
        "selected checkpoint version is 101");
}

void test_cp_crc_tamper_rejected() {
  ImageBuilder builder;
  builder.build_default();
  // Tamper CP1 payload without repairing its CRC; CP2 stays intact.
  const uint64_t cp1 = block_byte(ImageBuilder::kCpAddr);
  wr_u64(builder.bytes(), cp1 + disk::kCpValidBlockCount, 0);
  ScanResult result = builder.scan();
  expect_ok(result);
  check(result.checkpoint.block_index ==
            ImageBuilder::kCpAddr + disk::kBlocksPerSegment,
        "surviving CP2 selected after CP1 CRC tampering");

  // Corrupt CP2 as well: both copies now fail CRC and the image is rejected.
  const uint64_t cp2 =
      block_byte(ImageBuilder::kCpAddr + disk::kBlocksPerSegment);
  wr_u64(builder.bytes(), cp2 + disk::kCpValidBlockCount, 0);
  expect_error(builder.scan(), ScanError::kCheckpointSelection);
}

void test_cp_checksum_offset_illegal() {
  ImageBuilder builder;
  builder.build_default();
  // 4094 is inside the block but neither 4-byte aligned nor <= 4092, so both
  // copies must be rejected.
  builder.write_checkpoint(ImageBuilder::kCpAddr, 100, 4094);
  builder.write_checkpoint(
      ImageBuilder::kCpAddr + disk::kBlocksPerSegment, 100, 4094);
  expect_error(builder.scan(), ScanError::kCheckpointSelection);
}

void test_cp1_checksum_coexists_with_backup_superblock() {
  // The kernel default CP_CHKSUM_OFFSET (4092) lives in CP1's block, which
  // also hosts the backup superblock; this documented layout must validate.
  ImageBuilder builder;
  builder.build_default();
  builder.write_checkpoint(
      ImageBuilder::kCpAddr, 100,
      ImageBuilder::kDefaultChecksumOffset /* == 4092 */);
  const ScanResult result = builder.scan();
  expect_ok(result);
  check(result.checkpoint.checksum_offset == 4092,
        "default 4092 checksum offset accepted on CP1");
}

void test_cp_checksum_offset_below_header_rejected() {
  ImageBuilder builder;
  builder.build_default();
  // 448 precedes CP_MIN_CHKSUM_OFFSET (452) and would collide with header.
  builder.write_checkpoint(ImageBuilder::kCpAddr, 100, 448);
  builder.write_checkpoint(
      ImageBuilder::kCpAddr + disk::kBlocksPerSegment, 100, 448);
  expect_error(builder.scan(), ScanError::kCheckpointSelection);
}

void test_same_version_conflicting_cps_rejected() {
  ImageBuilder builder;
  builder.build_default();
  // Same version, but CP1 content changes and its CRC is repaired.
  const uint64_t cp1 = block_byte(ImageBuilder::kCpAddr);
  wr_u32(builder.bytes(), cp1 + disk::kCpValidInodeCount, 2);
  const uint32_t crc = f2fsscan::crc32(
      disk::kMagic, builder.bytes().data() + cp1,
      ImageBuilder::kDefaultChecksumOffset);
  wr_u32(builder.bytes(), cp1 + ImageBuilder::kDefaultChecksumOffset, crc);
  expect_error(builder.scan(), ScanError::kCheckpointSelection);
}

void test_cp_valid_block_count_overflow() {
  ImageBuilder builder;
  builder.build_default();
  const uint64_t cp1 = block_byte(ImageBuilder::kCpAddr);
  const uint64_t user =
      static_cast<uint64_t>(ImageBuilder::kMainSegs) *
      disk::kBlocksPerSegment;
  wr_u64(builder.bytes(), cp1 + disk::kCpValidBlockCount, user + 1);
  const uint32_t crc = f2fsscan::crc32(
      disk::kMagic, builder.bytes().data() + cp1,
      ImageBuilder::kDefaultChecksumOffset);
  wr_u32(builder.bytes(), cp1 + ImageBuilder::kDefaultChecksumOffset, crc);
  // CP2 remains valid and becomes the selected survivor.
  expect_ok(builder.scan());
}

// ---------------------------------------------------------------------------
// NAT / node / SIT attacks
// ---------------------------------------------------------------------------

void test_nat_entry_points_into_cp_area() {
  ImageBuilder builder;
  builder.build_default();
  builder.write_nat_entry(ImageBuilder::kNatAddr, disk::kRootIno, 1,
                          disk::kRootIno, ImageBuilder::kCpAddr);
  expect_error(builder.scan(), ScanError::kNatEntryOutOfMain);
}

void test_two_nids_share_one_block() {
  ImageBuilder builder;
  builder.build_default();
  builder.write_nat_entry(ImageBuilder::kNatAddr, 4, 1, 4,
                          ImageBuilder::kRootNodeAddr);
  expect_error(builder.scan(), ScanError::kNatBlockCollision);
}

void test_root_nat_missing() {
  ImageBuilder builder;
  builder.build_default();
  builder.write_nat_entry(ImageBuilder::kNatAddr, disk::kRootIno, 0,
                          disk::kRootIno, disk::kNullAddr);
  expect_error(builder.scan(), ScanError::kNatRootMissing);
}

void test_node_footer_wrong_nid() {
  ImageBuilder builder;
  builder.build_default();
  builder.write_node_footer(ImageBuilder::kRootNodeAddr, 999);
  expect_error(builder.scan(), ScanError::kNodeFooterNid);
}

void test_node_chain_loop() {
  ImageBuilder builder;
  builder.build_default();
  const uint32_t second_node = ImageBuilder::kMainAddr + 1;
  builder.write_node_footer(ImageBuilder::kRootNodeAddr, disk::kRootIno,
                            second_node);
  builder.write_node_footer(second_node, disk::kRootIno,
                            ImageBuilder::kRootNodeAddr);
  expect_error(builder.scan(), ScanError::kNodeChainLoop);
}

void test_node_chain_escapes_main_area() {
  ImageBuilder builder;
  builder.build_default();
  builder.write_node_footer(ImageBuilder::kRootNodeAddr, disk::kRootIno,
                            ImageBuilder::kNatAddr);
  expect_error(builder.scan(), ScanError::kNodeChainOutOfBounds);
}

void test_sit_vblocks_overflow() {
  ImageBuilder builder;
  builder.build_default();
  builder.write_sit_entry(ImageBuilder::kSitAddr, 0, 513);
  expect_error(builder.scan(), ScanError::kSitVblocksOverflow);
}

void test_sit_vblocks_boundary_512_ok() {
  ImageBuilder builder;
  builder.build_default();
  builder.write_sit_entry(ImageBuilder::kSitAddr, 0, 512);
  expect_ok(builder.scan());
}

}  // namespace

int main() {
  run("crc32_known_answers", test_crc32_known_answers);
  run("valid_minimal_image", test_valid_minimal_image);
  run("streaming_callback", test_streaming_callback);
  run("image_too_small", test_image_too_small);
  run("bad_magic", test_bad_magic);
  run("bad_geometry_logs", test_bad_geometry_logs);
  run("superblock_copies_diverge", test_superblock_copies_diverge);
  run("region_overlap", test_region_overlap);
  run("region_out_of_image", test_region_out_of_image);
  run("dual_cp_newer_wins", test_dual_cp_newer_wins);
  run("cp_crc_tamper_rejected", test_cp_crc_tamper_rejected);
  run("cp_checksum_offset_illegal", test_cp_checksum_offset_illegal);
  run("cp1_checksum_coexists_with_backup_superblock",
      test_cp1_checksum_coexists_with_backup_superblock);
  run("cp_checksum_offset_below_header_rejected",
      test_cp_checksum_offset_below_header_rejected);
  run("same_version_conflicting_cps", test_same_version_conflicting_cps_rejected);
  run("cp_valid_block_count_overflow", test_cp_valid_block_count_overflow);
  run("nat_entry_points_into_cp_area", test_nat_entry_points_into_cp_area);
  run("two_nids_share_one_block", test_two_nids_share_one_block);
  run("root_nat_missing", test_root_nat_missing);
  run("node_footer_wrong_nid", test_node_footer_wrong_nid);
  run("node_chain_loop", test_node_chain_loop);
  run("node_chain_escapes_main_area", test_node_chain_escapes_main_area);
  run("sit_vblocks_overflow", test_sit_vblocks_overflow);
  run("sit_vblocks_boundary_512_ok", test_sit_vblocks_boundary_512_ok);

  std::cout << '\n' << g_checks << " checks, " << g_failures << " failures\n";
  return g_failures == 0 ? 0 : 1;
}
