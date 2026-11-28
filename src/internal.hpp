#ifndef JBD2_INTERNAL_HPP
#define JBD2_INTERNAL_HPP

#include "jbd2/journal.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace jbd2 {
namespace internal {

inline constexpr std::size_t kHeaderSize = 16u;
inline constexpr std::size_t kHeaderChecksumOffset = 12u;
inline constexpr std::size_t kSuperblockChecksumOffset = 28u;
inline constexpr std::size_t kTagSize = 16u;
inline constexpr std::size_t kCommitTransactionChecksumOffset = 16u;
inline constexpr std::size_t kCommitBlockCountOffset = 20u;
inline constexpr std::size_t kRevokeCountOffset = 16u;
inline constexpr std::size_t kRevokeDataOffset = 24u;

std::uint32_t read_u32(const std::uint8_t* p) noexcept;
std::uint64_t read_u64(const std::uint8_t* p) noexcept;
void write_u32(std::uint8_t* p, std::uint32_t value) noexcept;
void write_u64(std::uint8_t* p, std::uint64_t value) noexcept;

std::uint32_t block_checksum(const std::uint8_t* block,
                             std::size_t block_size,
                             std::size_t checksum_offset) noexcept;
void seal_block(std::uint8_t* block, std::size_t block_size,
                std::size_t checksum_offset) noexcept;
bool block_checksum_valid(const std::uint8_t* block, std::size_t block_size,
                          std::size_t checksum_offset) noexcept;

struct SuperblockInfo {
  std::uint32_t block_size = 0u;
  std::uint32_t maxlen = 0u;
  std::uint32_t first = 0u;
  TransactionId sequence = 0u;
  std::uint32_t start = 0u;
};

bool read_superblock(BlockDevice& device, SuperblockInfo& out,
                     std::string& error);
bool write_superblock(BlockDevice& device, const SuperblockInfo& info,
                      std::string& error);

struct ParsedTag {
  BlockNumber block = 0u;
  std::uint32_t checksum = 0u;
  std::uint32_t flags = 0u;
  std::uint32_t journal_block = 0u;
};

struct ParsedTransaction {
  TransactionId tid = 0u;
  std::uint32_t start_block = 0u;
  std::uint32_t commit_block = 0u;
  std::uint32_t end_block = 0u;
  std::uint32_t log_blocks = 0u;
  std::vector<ParsedTag> tags;
  std::vector<BlockNumber> revoked;
};

struct ScanOutcome {
  bool superblock_ok = false;
  bool truncated = false;
  SuperblockInfo superblock;
  TransactionId last_commit = 0u;
  std::uint32_t scanned_blocks = 0u;
  std::uint32_t scan_end = 0u;
  // First block belonging to the incomplete transaction (or the clean end
  // position).  A writer may safely overwrite from here.
  std::uint32_t resume_block = 0u;
  std::string stop_reason;
  std::vector<ParsedTransaction> transactions;
};

ScanOutcome scan_journal(BlockDevice& device);

std::uint32_t next_ring_block(std::uint32_t block,
                              const SuperblockInfo& info) noexcept;
std::uint32_t ring_distance(std::uint32_t from, std::uint32_t to,
                            const SuperblockInfo& info) noexcept;

}  // namespace internal
}  // namespace jbd2

#endif  // JBD2_INTERNAL_HPP
