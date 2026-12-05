#include "nilfs2_audit/audit.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr std::uint64_t kBlockSize = 4096U;
constexpr std::uint32_t kCrcSeed = 0x5a17c3e9U;

void store16(std::vector<std::uint8_t>& bytes, std::size_t offset,
             std::uint16_t value) {
  bytes[offset] = static_cast<std::uint8_t>(value & 0xffU);
  bytes[offset + 1U] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
}

void store32(std::vector<std::uint8_t>& bytes, std::size_t offset,
             std::uint32_t value) {
  for (unsigned int index = 0U; index < 4U; ++index) {
    bytes[offset + index] =
        static_cast<std::uint8_t>((value >> (8U * index)) & 0xffU);
  }
}

void store64(std::vector<std::uint8_t>& bytes, std::size_t offset,
             std::uint64_t value) {
  for (unsigned int index = 0U; index < 8U; ++index) {
    bytes[offset + index] =
        static_cast<std::uint8_t>((value >> (8U * index)) & 0xffU);
  }
}

struct SuperblockSpec {
  std::uint64_t nsegments = 5U;
  std::uint32_t blocks_per_segment = 16U;
  std::uint64_t first_data_block = 2U;
  std::uint64_t last_pseg = 8U;
  std::uint64_t last_cno = 1U;
  std::uint64_t last_seq = 1U;
  std::uint32_t log_block_size = 2U;
  std::uint32_t crc_seed = kCrcSeed;
  std::uint64_t device_size = 0U;
};

struct SegmentEntry {
  std::uint64_t first = 0U;
  std::uint64_t second = 0U;
};

struct SegmentFile {
  std::uint64_t inode = 0U;
  std::vector<SegmentEntry> entries;
};

class ImageFixture {
 public:
  explicit ImageFixture(std::uint64_t block_count)
      : block_count_(block_count),
        image_(static_cast<std::size_t>(block_count * kBlockSize), 0U) {
    if (block_count < 2U) {
      throw std::runtime_error("fixture needs at least two blocks");
    }
  }

  std::vector<std::uint8_t>& image() { return image_; }
  const std::vector<std::uint8_t>& image() const { return image_; }
  std::uint64_t block_count() const { return block_count_; }

  std::uint64_t secondary_offset() const {
    return ((block_count_ * kBlockSize / 4096U) - 1U) * 4096U;
  }

  void write_superblock_at(std::uint64_t offset,
                           const SuperblockSpec& spec) {
    if (offset + 1024U > image_.size()) {
      throw std::runtime_error("superblock write outside fixture");
    }
    std::fill(image_.begin() + static_cast<std::ptrdiff_t>(offset),
              image_.begin() + static_cast<std::ptrdiff_t>(offset + 1024U),
              0U);
    store32(image_, static_cast<std::size_t>(offset + 0x00U), 2U);
    store16(image_, static_cast<std::size_t>(offset + 0x04U), 0U);
    store16(image_, static_cast<std::size_t>(offset + 0x06U),
            nilfs2_audit::kNilfs2SuperblockMagic);
    store16(image_, static_cast<std::size_t>(offset + 0x08U), 0x0100U);
    store16(image_, static_cast<std::size_t>(offset + 0x0aU), 0U);
    store32(image_, static_cast<std::size_t>(offset + 0x0cU), spec.crc_seed);
    store32(image_, static_cast<std::size_t>(offset + 0x10U), 0U);
    store32(image_, static_cast<std::size_t>(offset + 0x14U),
            spec.log_block_size);
    store64(image_, static_cast<std::size_t>(offset + 0x18U),
            spec.nsegments);
    store64(image_, static_cast<std::size_t>(offset + 0x20U),
            spec.device_size == 0U ? image_.size() : spec.device_size);
    store64(image_, static_cast<std::size_t>(offset + 0x28U),
            spec.first_data_block);
    store32(image_, static_cast<std::size_t>(offset + 0x30U),
            spec.blocks_per_segment);
    store32(image_, static_cast<std::size_t>(offset + 0x34U), 5U);
    store64(image_, static_cast<std::size_t>(offset + 0x38U), spec.last_cno);
    store64(image_, static_cast<std::size_t>(offset + 0x40U), spec.last_pseg);
    store64(image_, static_cast<std::size_t>(offset + 0x48U), spec.last_seq);

    const std::uint32_t crc = nilfs2_audit::crc32_le(
        spec.crc_seed, image_.data() + static_cast<std::size_t>(offset),
        0x0100U);
    store32(image_, static_cast<std::size_t>(offset + 0x10U), crc);
  }

  void write_superblocks(const SuperblockSpec& spec) {
    write_superblock_at(1024U, spec);
    write_superblock_at(secondary_offset(), spec);
  }

  void write_segment(std::uint64_t block, std::uint64_t next,
                     std::uint64_t cno,
                     const std::vector<SegmentFile>& files) {
    std::size_t sumbytes = 64U;
    std::uint64_t payload_blocks = 0U;
    for (const SegmentFile& file : files) {
      sumbytes += 24U + file.entries.size() * 16U;
      payload_blocks += file.entries.size();
    }
    const std::uint64_t summary_blocks =
        static_cast<std::uint64_t>(sumbytes / kBlockSize) +
        (sumbytes % kBlockSize != 0U ? 1U : 0U);
    const std::uint64_t nblocks = summary_blocks + payload_blocks;
    if (block + nblocks > block_count_) {
      throw std::runtime_error("segment write outside fixture");
    }

    std::vector<std::uint8_t> summary(sumbytes, 0U);
    store32(summary, 0x08U, nilfs2_audit::kNilfs2SegmentSummaryMagic);
    store16(summary, 0x0cU, 64U);
    store16(summary, 0x0eU, 3U);
    store64(summary, 0x10U, block);
    store64(summary, 0x18U, 1000U + block);
    store64(summary, 0x20U, next);
    store32(summary, 0x28U, static_cast<std::uint32_t>(nblocks));
    store32(summary, 0x2cU, static_cast<std::uint32_t>(files.size()));
    store32(summary, 0x30U, static_cast<std::uint32_t>(sumbytes));
    store32(summary, 0x34U, 0U);
    store64(summary, 0x38U, cno);

    std::size_t cursor = 0x40U;
    for (const SegmentFile& file : files) {
      store64(summary, cursor, file.inode);
      store64(summary, cursor + 8U, cno);
      store32(summary, cursor + 16U,
              static_cast<std::uint32_t>(file.entries.size()));
      store32(summary, cursor + 20U,
              static_cast<std::uint32_t>(file.entries.size()));
      cursor += 24U;
      for (const SegmentEntry& entry : file.entries) {
        store64(summary, cursor, entry.first);
        store64(summary, cursor + 8U, entry.second);
        cursor += 16U;
      }
    }
    const std::uint32_t crc = nilfs2_audit::crc32_le(
        kCrcSeed, summary.data() + 8U, summary.size() - 8U);
    store32(summary, 0x04U, crc);

    const std::uint64_t byte_offset = block * kBlockSize;
    if (byte_offset + summary.size() > image_.size()) {
      throw std::runtime_error("summary write outside fixture");
    }
    std::copy(summary.begin(), summary.end(),
              image_.begin() + static_cast<std::ptrdiff_t>(byte_offset));
  }

  void write_btree_node(std::uint64_t block, std::uint8_t level,
                        const std::vector<std::uint64_t>& keys,
                        const std::vector<std::uint64_t>& pointers,
                        std::uint8_t flags = 0U,
                        std::uint16_t nchildren_override = 0U) {
    const std::uint64_t byte_offset = block * kBlockSize;
    if (byte_offset + kBlockSize > image_.size()) {
      throw std::runtime_error("B-tree node write outside fixture");
    }
    std::fill(image_.begin() + static_cast<std::ptrdiff_t>(byte_offset),
              image_.begin() +
                  static_cast<std::ptrdiff_t>(byte_offset + kBlockSize), 0U);
    const std::size_t key_offset =
        (flags & 0x01U) != 0U ? 8U : 16U;
    const std::size_t capacity =
        (static_cast<std::size_t>(kBlockSize) - key_offset) / 16U;
    const std::size_t pointer_offset = key_offset + capacity * 8U;
    image_[static_cast<std::size_t>(byte_offset)] = flags;
    image_[static_cast<std::size_t>(byte_offset + 1U)] = level;
    const std::uint16_t count =
        nchildren_override != 0U
            ? nchildren_override
            : static_cast<std::uint16_t>(
                  std::min(keys.size(), pointers.size()));
    store16(image_, static_cast<std::size_t>(byte_offset + 2U), count);
    store32(image_, static_cast<std::size_t>(byte_offset + 4U), 0U);
    for (std::size_t index = 0U;
         index < std::min(keys.size(), capacity); ++index) {
      store64(image_, static_cast<std::size_t>(byte_offset + key_offset +
                                               index * 8U), keys[index]);
    }
    for (std::size_t index = 0U;
         index < std::min(pointers.size(), capacity); ++index) {
      store64(image_, static_cast<std::size_t>(byte_offset + pointer_offset +
                                               index * 8U),
              pointers[index]);
    }
  }

 private:
  std::uint64_t block_count_ = 0U;
  std::vector<std::uint8_t> image_;
};

#define CHECK(expression)                                                     \
  do {                                                                         \
    if (!(expression)) {                                                       \
      std::cerr << __FILE__ << ":" << __LINE__ << ": check failed: "           \
                << #expression << '\n';                                        \
      return false;                                                            \
    }                                                                          \
  } while (false)

bool test_legal_layout() {
  ImageFixture fixture(96U);
  SuperblockSpec spec;
  fixture.write_superblocks(spec);
  fixture.write_segment(8U, 0U, 1U, {});

  const nilfs2_audit::Report report = nilfs2_audit::audit(fixture.image());
  CHECK(report.valid());
  CHECK(report.primary.geometry_ok);
  CHECK(report.secondary.geometry_ok);
  CHECK(report.primary.crc_ok);
  CHECK(report.secondary.crc_ok);
  CHECK(report.primary.total_blocks == 80U);
  CHECK(report.segments.size() == 1U);
  CHECK(report.segments.front().crc_ok);
  CHECK(!report.has(nilfs2_audit::Code::block_overlap));
  return true;
}

bool test_superblock_multiplication_overflow() {
  ImageFixture fixture(96U);
  SuperblockSpec spec;
  spec.nsegments = std::numeric_limits<std::uint64_t>::max() / 2U;
  spec.blocks_per_segment =
      std::numeric_limits<std::uint32_t>::max();
  fixture.write_superblocks(spec);

  const nilfs2_audit::Report report = nilfs2_audit::audit(fixture.image());
  CHECK(report.has(nilfs2_audit::Code::superblock_geometry_overflow));
  CHECK(!report.valid());
  CHECK(!report.primary.geometry_ok);
  return true;
}

bool test_physical_capacity_exceeded() {
  ImageFixture fixture(96U);
  SuperblockSpec spec;
  spec.nsegments = 100U;
  spec.blocks_per_segment = 16U;
  fixture.write_superblocks(spec);

  const nilfs2_audit::Report report = nilfs2_audit::audit(fixture.image());
  CHECK(report.has(nilfs2_audit::Code::physical_capacity_exceeded));
  CHECK(!report.valid());
  return true;
}

bool test_invalid_block_size() {
  ImageFixture fixture(96U);
  SuperblockSpec spec;
  spec.log_block_size = 7U;
  fixture.write_superblocks(spec);

  const nilfs2_audit::Report report = nilfs2_audit::audit(fixture.image());
  CHECK(report.has(nilfs2_audit::Code::invalid_block_size));
  CHECK(!report.valid());
  CHECK(!report.primary.geometry_ok);
  return true;
}

bool test_secondary_geometry_conflict() {
  ImageFixture fixture(96U);
  SuperblockSpec primary;
  SuperblockSpec secondary;
  secondary.nsegments = 6U;
  fixture.write_superblock_at(1024U, primary);
  fixture.write_superblock_at(fixture.secondary_offset(), secondary);
  fixture.write_segment(8U, 0U, 1U, {});

  const nilfs2_audit::Report report = nilfs2_audit::audit(fixture.image());
  CHECK(report.has(nilfs2_audit::Code::superblock_geometry_conflict));
  CHECK(!report.valid());
  return true;
}

bool test_segment_chain_loop() {
  ImageFixture fixture(96U);
  SuperblockSpec spec;
  fixture.write_superblocks(spec);
  fixture.write_segment(8U, 32U, 1U, {});
  fixture.write_segment(32U, 8U, 2U, {});

  const nilfs2_audit::Report report = nilfs2_audit::audit(fixture.image());
  CHECK(report.has(nilfs2_audit::Code::segment_chain_loop));
  CHECK(!report.valid());
  CHECK(report.segments.size() == 2U);
  return true;
}

bool test_segment_crc_mismatch() {
  ImageFixture fixture(96U);
  SuperblockSpec spec;
  fixture.write_superblocks(spec);
  fixture.write_segment(8U, 0U, 1U, {});
  fixture.image()[8U * kBlockSize + 0x14U] ^= 0x01U;

  const nilfs2_audit::Report report = nilfs2_audit::audit(fixture.image());
  CHECK(report.has(nilfs2_audit::Code::bad_segment_summary_crc));
  CHECK(!report.valid());
  return true;
}

bool test_superblock_crc_mismatch() {
  ImageFixture fixture(96U);
  SuperblockSpec spec;
  fixture.write_superblocks(spec);
  fixture.write_segment(8U, 0U, 1U, {});
  fixture.image()[1024U + 0x70U] ^= 0x80U;

  const nilfs2_audit::Report report = nilfs2_audit::audit(fixture.image());
  CHECK(report.has(nilfs2_audit::Code::bad_superblock_crc));
  CHECK(!report.valid());
  return true;
}

bool test_btree_key_order() {
  ImageFixture fixture(96U);
  SuperblockSpec spec;
  fixture.write_superblocks(spec);
  SegmentFile file;
  file.inode = nilfs2_audit::kNilfs2IfileInode;
  file.entries = {{1000U, 0U}, {1001U, 0U}};
  fixture.write_segment(8U, 0U, 1U, {file});
  fixture.write_btree_node(9U, 1U, {5U, 3U}, {1001U, 1001U});

  const nilfs2_audit::Report report = nilfs2_audit::audit(fixture.image());
  CHECK(report.has(nilfs2_audit::Code::btree_key_out_of_order));
  CHECK(!report.valid());
  CHECK(report.btree_nodes.size() == 1U);
  return true;
}

bool test_btree_node_loop() {
  ImageFixture fixture(96U);
  SuperblockSpec spec;
  fixture.write_superblocks(spec);
  SegmentFile file;
  file.inode = nilfs2_audit::kNilfs2IfileInode;
  file.entries = {{1000U, 0U}};
  fixture.write_segment(8U, 0U, 1U, {file});
  fixture.write_btree_node(9U, 2U, {7U}, {1000U});

  const nilfs2_audit::Report report = nilfs2_audit::audit(fixture.image());
  CHECK(report.has(nilfs2_audit::Code::btree_node_loop));
  CHECK(!report.valid());
  return true;
}

bool test_btree_depth_limit() {
  ImageFixture fixture(96U);
  SuperblockSpec spec;
  fixture.write_superblocks(spec);
  SegmentFile file;
  file.inode = nilfs2_audit::kNilfs2CpfileInode;
  file.entries = {{1000U, 0U}, {1001U, 0U}};
  fixture.write_segment(8U, 0U, 1U, {file});
  fixture.write_btree_node(9U, 8U, {11U}, {1001U});

  const nilfs2_audit::Report report = nilfs2_audit::audit(fixture.image());
  CHECK(report.has(nilfs2_audit::Code::btree_depth_exceeded));
  CHECK(!report.valid());
  return true;
}

bool test_btree_child_out_of_range() {
  ImageFixture fixture(96U);
  SuperblockSpec spec;
  fixture.write_superblocks(spec);
  SegmentFile file;
  file.inode = nilfs2_audit::kNilfs2SufileInode;
  file.entries = {{1000U, 0U}};
  fixture.write_segment(8U, 0U, 1U, {file});
  fixture.write_btree_node(9U, 2U, {12U}, {200000U});

  const nilfs2_audit::Report report = nilfs2_audit::audit(fixture.image());
  CHECK(report.has(nilfs2_audit::Code::btree_node_out_of_range));
  CHECK(!report.valid());
  return true;
}

bool test_metadata_block_overlap_api() {
  nilfs2_audit::BlockClaim dat;
  dat.physical_block = 9U;
  dat.owner_inode = nilfs2_audit::kNilfs2DatInode;
  dat.virtual_block = 100U;
  dat.source = nilfs2_audit::ClaimSource::payload;
  dat.label = "DAT block";

  nilfs2_audit::BlockClaim cpfile;
  cpfile.physical_block = 9U;
  cpfile.owner_inode = nilfs2_audit::kNilfs2CpfileInode;
  cpfile.virtual_block = 200U;
  cpfile.source = nilfs2_audit::ClaimSource::payload;
  cpfile.label = "CPFILE block";

  const nilfs2_audit::Report report =
      nilfs2_audit::detect_block_overlaps({dat, cpfile});
  CHECK(report.has(nilfs2_audit::Code::block_overlap));
  CHECK(report.block_conflicts.size() == 1U);
  CHECK(report.block_conflicts.front().claims.size() == 2U);
  CHECK(!report.valid());
  return true;
}

bool test_active_segment_block_overlap() {
  ImageFixture fixture(96U);
  SuperblockSpec spec;
  fixture.write_superblocks(spec);

  SegmentFile dat;
  dat.inode = nilfs2_audit::kNilfs2DatInode;
  for (std::uint64_t index = 0U; index < 10U; ++index) {
    dat.entries.push_back({400U + index, 0U});
  }
  fixture.write_segment(8U, 18U, 1U, {dat});
  fixture.write_segment(18U, 0U, 2U, {});

  const nilfs2_audit::Report report = nilfs2_audit::audit(fixture.image());
  CHECK(report.has(nilfs2_audit::Code::block_overlap));
  CHECK(report.has(nilfs2_audit::Code::segment_blocks_overflow));
  CHECK(!report.valid());
  CHECK(!report.block_conflicts.empty());
  return true;
}

struct TestCase {
  const char* name;
  std::function<bool()> function;
};

}  // namespace

int main() {
  const std::vector<TestCase> tests = {
      {"legal_layout", test_legal_layout},
      {"superblock_multiplication_overflow",
       test_superblock_multiplication_overflow},
      {"physical_capacity_exceeded", test_physical_capacity_exceeded},
      {"invalid_block_size", test_invalid_block_size},
      {"secondary_geometry_conflict", test_secondary_geometry_conflict},
      {"segment_chain_loop", test_segment_chain_loop},
      {"segment_crc_mismatch", test_segment_crc_mismatch},
      {"superblock_crc_mismatch", test_superblock_crc_mismatch},
      {"btree_key_order", test_btree_key_order},
      {"btree_node_loop", test_btree_node_loop},
      {"btree_depth_limit", test_btree_depth_limit},
      {"btree_child_out_of_range", test_btree_child_out_of_range},
      {"metadata_block_overlap_api", test_metadata_block_overlap_api},
      {"active_segment_block_overlap", test_active_segment_block_overlap},
  };

  std::size_t failures = 0U;
  for (const TestCase& test : tests) {
    try {
      if (!test.function()) {
        ++failures;
        std::cerr << "[FAIL] " << test.name << '\n';
      } else {
        std::cout << "[PASS] " << test.name << '\n';
      }
    } catch (const std::exception& error) {
      ++failures;
      std::cerr << "[FAIL] " << test.name << ": " << error.what() << '\n';
    }
  }

  if (failures != 0U) {
    std::cerr << failures << " test(s) failed\n";
    return 1;
  }
  std::cout << tests.size() << " test(s) passed\n";
  return 0;
}
