// Test-only JBD2 journal image builder.  It reproduces the on-disk layout
// audited by the library so tests can construct valid logs and surgically
// mutate any field for attack scenarios.

#ifndef JBD2AUDIT_TESTS_JOURNAL_BUILDER_HPP
#define JBD2AUDIT_TESTS_JOURNAL_BUILDER_HPP

#include <cstdint>
#include <string>
#include <vector>

#include "jbd2audit/jbd2audit.hpp"

namespace jbd2audit::testutil {

struct BuildTag {
  uint64_t target = 0;
  bool escape = false;
  bool deleted = false;
  bool same_uuid = true;
  bool corrupt_data_crc = false;
};

struct BuildTransaction {
  std::vector<uint64_t> revokes;
  std::vector<BuildTag> tags;
  uint64_t commit_seconds = 1700000000ULL;
  uint32_t commit_nanoseconds = 12345U;
  bool skip_commit = false;
  bool bad_commit_time = false;
};

class JournalBuilder {
 public:
  static constexpr uint32_t kBlockSize = 1024;

  JournalBuilder(uint32_t maxlen, uint32_t first, uint32_t start,
                 uint32_t first_sequence);

  void AddTransaction(const BuildTransaction& txn);

  // Finish the superblock (geometry, UUID, CSUM_V3 checksum) and return the
  // raw journal image.
  std::vector<uint8_t> Build(uint32_t feature_incompat =
                                 kFeatureIncompat64Bit | kFeatureIncompatChecksumV3);

  // Mutation helpers operating on the finished image.
  static void PutBe32(std::vector<uint8_t>& image, uint32_t block,
                      std::size_t offset, uint32_t value);
  static void PutBe16(std::vector<uint8_t>& image, uint32_t block,
                      std::size_t offset, uint16_t value);
  static void PutByte(std::vector<uint8_t>& image, uint32_t block,
                      std::size_t offset, uint8_t value);
  static void FlipByte(std::vector<uint8_t>& image, uint32_t block,
                       std::size_t offset);

  uint32_t BlockOfTransaction(std::size_t txn_index) const {
    return txn_start_blocks_.at(txn_index);
  }
  uint32_t CommitBlockOf(std::size_t txn_index) const {
    return txn_commit_blocks_.at(txn_index);
  }
  uint32_t DataBlockOf(std::size_t txn_index, std::size_t tag_index) const {
    return tag_data_blocks_.at(txn_index).at(tag_index);
  }
  uint32_t DescriptorBlockOf(std::size_t txn_index,
                             std::size_t desc_index = 0) const {
    return descriptor_blocks_.at(txn_index).at(desc_index);
  }
  uint32_t RevokeBlockOf(std::size_t txn_index,
                         std::size_t revoke_index = 0) const {
    return revoke_blocks_.at(txn_index).at(revoke_index);
  }
  uint32_t BlockSize() const { return kBlockSize; }
  uint32_t NextSequence() const { return next_sequence_; }

 private:
  struct Block {
    std::vector<uint8_t> data;
    bool used = false;
  };

  uint32_t AllocateBlock();
  void WriteHeader(Block& block, uint32_t type, uint32_t sequence);
  void WriteTail(Block& block);
  uint32_t NextRing(uint32_t block) const;

  uint32_t maxlen_;
  uint32_t first_;
  uint32_t start_;
  uint32_t next_sequence_;
  uint32_t cursor_;
  std::vector<Block> blocks_;
  std::array<uint8_t, 16> uuid_{};
  uint32_t uuid_seed_ = 0;

  std::vector<uint32_t> txn_start_blocks_;
  std::vector<uint32_t> txn_commit_blocks_;
  std::vector<std::vector<uint32_t>> tag_data_blocks_;
  std::vector<std::vector<uint32_t>> descriptor_blocks_;
  std::vector<std::vector<uint32_t>> revoke_blocks_;
};

}  // namespace jbd2audit::testutil

#endif  // JBD2AUDIT_TESTS_JOURNAL_BUILDER_HPP
