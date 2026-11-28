#include "internal.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <stdexcept>
#include <utility>

namespace jbd2 {
namespace {

std::uint32_t checked_u32_size(std::size_t value, const char* what) {
  if (value > static_cast<std::size_t>(
                  std::numeric_limits<std::uint32_t>::max())) {
    throw std::length_error(std::string(what) + " is too large");
  }
  return static_cast<std::uint32_t>(value);
}

std::uint32_t ceil_div_u32(std::uint32_t value, std::uint32_t divisor) {
  return value / divisor + ((value % divisor) != 0u ? 1u : 0u);
}

void validate_block_size(std::uint32_t block_size) {
  if (block_size < 128u || (block_size % 8u) != 0u) {
    throw std::invalid_argument(
        "journal block size must be at least 128 and a multiple of 8");
  }
}

TransactionInfo to_transaction_info(
    const internal::ParsedTransaction& parsed) {
  TransactionInfo info;
  info.tid = parsed.tid;
  info.start_block = parsed.start_block;
  info.commit_block = parsed.commit_block;
  info.end_block = parsed.end_block;
  info.revoked = parsed.revoked;
  info.blocks.reserve(parsed.tags.size());
  for (const internal::ParsedTag& tag : parsed.tags) {
    info.blocks.push_back(tag.block);
  }
  return info;
}

void restore_escape(std::vector<std::uint8_t>& data, std::uint32_t flags) {
  if ((flags & JBD2_FLAG_ESCAPE) != 0u) {
    internal::write_u32(data.data(), kJournalMagic);
  }
}

}  // namespace

Journal::Journal(BlockDevice& journal_device, BlockDevice& data_device,
                 const JournalConfig& config)
    : journal_(journal_device),
      data_(data_device),
      config_(config),
      block_size_(journal_device.block_size()) {
  if (data_.block_size() != block_size_) {
    throw std::invalid_argument(
        "journal and data devices must use the same block size");
  }

  internal::SuperblockInfo superblock;
  std::string error;
  if (!internal::read_superblock(journal_, superblock, error)) {
    throw std::runtime_error(error);
  }
  block_size_ = superblock.block_size;
  maxlen_ = superblock.maxlen;
  first_ = superblock.first;

  const internal::ScanOutcome scan = internal::scan_journal(journal_);
  if (!scan.superblock_ok) {
    throw std::runtime_error(scan.stop_reason);
  }
  if (!scan.transactions.empty()) {
    if (scan.last_commit == std::numeric_limits<TransactionId>::max()) {
      throw std::overflow_error("journal transaction id overflow");
    }
    start_ = superblock.start;
    start_sequence_ = superblock.sequence;
    next_tid_ = scan.last_commit + 1u;
    head_ = scan.resume_block;
    live_transactions_.reserve(scan.transactions.size());
    for (const internal::ParsedTransaction& parsed : scan.transactions) {
      live_transactions_.push_back(to_transaction_info(parsed));
    }
    return;
  }

  // A writer treats an unreadable/uncommitted head as empty.  This makes a
  // fresh transaction reuse the same sequence number safely.
  start_ = 0u;
  start_sequence_ = superblock.sequence;
  next_tid_ = superblock.sequence;
  head_ = superblock.start != 0u ? superblock.start : first_;
  if (superblock.start != 0u) {
    superblock.start = 0u;
    if (!internal::write_superblock(journal_, superblock, error)) {
      throw std::runtime_error(error);
    }
    if (!journal_.flush()) {
      throw std::runtime_error("failed to flush journal superblock");
    }
  }
}

void Journal::format(BlockDevice& journal_device,
                     const JournalConfig& config) {
  const std::uint32_t block_size =
      config.block_size == 0u ? journal_device.block_size() : config.block_size;
  validate_block_size(block_size);
  if (config.start_sequence == 0u) {
    throw std::invalid_argument("start sequence must be nonzero");
  }
  if (journal_device.block_size() != block_size) {
    throw std::invalid_argument(
        "configured block size does not match the journal device");
  }
  if (journal_device.block_count() < 3u) {
    throw std::invalid_argument("journal must contain at least three blocks");
  }
  if (journal_device.block_count() >
      static_cast<std::uint64_t>(
          std::numeric_limits<std::uint32_t>::max())) {
    throw std::length_error("journal has too many blocks");
  }

  const std::vector<std::uint8_t> zero(block_size, 0u);
  for (std::uint64_t block = 0u; block < journal_device.block_count();
       ++block) {
    if (!journal_device.write_block(block, zero.data())) {
      throw std::runtime_error("failed to clear journal device");
    }
  }

  internal::SuperblockInfo superblock;
  superblock.block_size = block_size;
  superblock.maxlen =
      static_cast<std::uint32_t>(journal_device.block_count());
  superblock.first = 1u;
  superblock.sequence = config.start_sequence;
  superblock.start = 0u;
  std::string error;
  if (!internal::write_superblock(journal_device, superblock, error)) {
    throw std::runtime_error(error);
  }
  if (!journal_device.flush()) {
    throw std::runtime_error("failed to flush formatted journal");
  }
}

void Journal::ensure_space(std::uint32_t blocks_needed) {
  const std::uint32_t capacity = maxlen_ - first_;
  if (blocks_needed > capacity) {
    throw std::length_error("transaction is larger than the journal ring");
  }

  internal::SuperblockInfo info;
  info.block_size = block_size_;
  info.maxlen = maxlen_;
  info.first = first_;

  while (true) {
    std::uint32_t free_blocks = capacity;
    if (start_ != 0u) {
      std::uint32_t used = internal::ring_distance(start_, head_, info);
      if (used == 0u) {
        used = capacity;
      }
      free_blocks = capacity - used;
    }
    if (free_blocks >= blocks_needed) {
      return;
    }
    if (!config_.auto_checkpoint || live_transactions_.empty()) {
      throw std::runtime_error("journal ring is full; checkpoint is required");
    }
    checkpoint_through(live_transactions_.front().tid);
  }
}

TransactionId Journal::commit(
    const std::vector<LogBlock>& blocks,
    const std::vector<BlockNumber>& revoke_blocks) {
  struct Prepared {
    BlockNumber block;
    std::vector<std::uint8_t> stored;
    std::uint32_t checksum;
    std::uint32_t flags;
  };

  std::vector<Prepared> prepared;
  prepared.reserve(blocks.size());
  for (const LogBlock& entry : blocks) {
    if (entry.data.size() != block_size_) {
      throw std::invalid_argument(
          "every journal data block must match the journal block size");
    }
    Prepared item;
    item.block = entry.block;
    item.stored = entry.data;
    item.flags = 0u;
    if (item.stored.size() >= 4u &&
        internal::read_u32(item.stored.data()) == kJournalMagic) {
      item.flags |= JBD2_FLAG_ESCAPE;
      internal::write_u32(item.stored.data(), 0u);
    }
    item.checksum = crc32c(item.stored.data(), item.stored.size());
    prepared.push_back(std::move(item));
  }

  const std::uint32_t revoke_capacity = static_cast<std::uint32_t>(
      (block_size_ - internal::kRevokeDataOffset) / sizeof(std::uint64_t));
  const std::uint32_t tags_per_descriptor = static_cast<std::uint32_t>(
      (block_size_ - internal::kHeaderSize) / internal::kTagSize);
  if (revoke_capacity == 0u || tags_per_descriptor == 0u) {
    throw std::invalid_argument("journal block size leaves no room for tags");
  }

  const std::uint32_t revoke_block_count =
      revoke_blocks.empty()
          ? 0u
          : ceil_div_u32(checked_u32_size(revoke_blocks.size(), "revoke list"),
                         revoke_capacity);
  const std::uint32_t data_blocks =
      checked_u32_size(prepared.size(), "data block list");
  const std::uint32_t descriptor_blocks =
      data_blocks == 0u ? 0u : ceil_div_u32(data_blocks, tags_per_descriptor);
  const std::uint32_t needed =
      revoke_block_count + data_blocks + descriptor_blocks + 1u;
  ensure_space(needed);

  const TransactionId tid = next_tid_;
  if (tid == std::numeric_limits<TransactionId>::max()) {
    throw std::overflow_error("journal transaction id overflow");
  }
  const bool was_empty = (start_ == 0u);
  const std::uint32_t transaction_start = head_;
  std::uint32_t transaction_crc = 0u;
  std::vector<std::uint8_t> block(block_size_, 0u);

  const auto write_prepared = [&](std::uint32_t type) {
    internal::write_u32(block.data(), kJournalMagic);
    internal::write_u32(block.data() + 4u, type);
    internal::write_u32(block.data() + 8u, tid);
    internal::seal_block(block.data(), block.size(),
                         internal::kHeaderChecksumOffset);
    transaction_crc = crc32c(block.data(), block.size(), transaction_crc);
    if (!journal_.write_block(head_, block.data())) {
      throw std::runtime_error("failed to write journal block");
    }
    head_ = internal::next_ring_block(
        head_, internal::SuperblockInfo{block_size_, maxlen_, first_, 0u, 0u});
  };

  const std::uint32_t revoke_entries =
      checked_u32_size(revoke_blocks.size(), "revoke list");
  for (std::uint32_t revoke_block_index = 0u;
       revoke_block_index < revoke_block_count; ++revoke_block_index) {
    std::fill(block.begin(), block.end(), 0u);
    const std::uint32_t revoke_index = revoke_block_index * revoke_capacity;
    const std::uint32_t remaining = revoke_entries - revoke_index;
    const std::uint32_t count = std::min(remaining, revoke_capacity);
    internal::write_u32(block.data() + internal::kRevokeCountOffset, count);
    for (std::uint32_t i = 0u; i < count; ++i) {
      internal::write_u64(
          block.data() + internal::kRevokeDataOffset +
              static_cast<std::size_t>(i) * 8u,
          revoke_blocks[static_cast<std::size_t>(revoke_index) + i]);
    }
    write_prepared(JBD2_REVOKE_BLOCK);
  }

  std::uint32_t data_index = 0u;
  while (data_index < data_blocks) {
    const std::uint32_t count =
        std::min(tags_per_descriptor, data_blocks - data_index);
    std::fill(block.begin(), block.end(), 0u);
    for (std::uint32_t i = 0u; i < count; ++i) {
      const Prepared& item =
          prepared[static_cast<std::size_t>(data_index) + i];
      const std::size_t offset =
          internal::kHeaderSize + static_cast<std::size_t>(i) *
                                      internal::kTagSize;
      std::uint32_t flags = item.flags;
      if (i + 1u == count) {
        flags |= JBD2_FLAG_LAST_TAG;
      }
      internal::write_u64(block.data() + offset, item.block);
      internal::write_u32(block.data() + offset + 8u, item.checksum);
      internal::write_u32(block.data() + offset + 12u, flags);
    }
    write_prepared(JBD2_DESCRIPTOR_BLOCK);

    for (std::uint32_t i = 0u; i < count; ++i) {
      const Prepared& item =
          prepared[static_cast<std::size_t>(data_index) + i];
      transaction_crc =
          crc32c(item.stored.data(), item.stored.size(), transaction_crc);
      if (!journal_.write_block(head_, item.stored.data())) {
        throw std::runtime_error("failed to write journal data block");
      }
      head_ = internal::next_ring_block(
          head_, internal::SuperblockInfo{block_size_, maxlen_, first_, 0u, 0u});
    }
    data_index += count;
  }

  const std::uint32_t commit_block = head_;
  std::fill(block.begin(), block.end(), 0u);
  internal::write_u32(block.data(), kJournalMagic);
  internal::write_u32(block.data() + 4u, JBD2_COMMIT_BLOCK);
  internal::write_u32(block.data() + 8u, tid);
  internal::write_u32(block.data() + internal::kCommitTransactionChecksumOffset,
                      transaction_crc);
  internal::write_u32(block.data() + internal::kCommitBlockCountOffset,
                      revoke_block_count + data_blocks + descriptor_blocks);
  internal::seal_block(block.data(), block.size(),
                       internal::kHeaderChecksumOffset);
  if (!journal_.write_block(commit_block, block.data())) {
    throw std::runtime_error("failed to write journal commit block");
  }
  head_ = internal::next_ring_block(
      head_, internal::SuperblockInfo{block_size_, maxlen_, first_, 0u, 0u});
  if (!journal_.flush()) {
    throw std::runtime_error("failed to flush journal commit");
  }

  TransactionInfo info;
  info.tid = tid;
  info.start_block = transaction_start;
  info.commit_block = commit_block;
  info.end_block = head_;
  info.revoked = revoke_blocks;
  info.blocks.reserve(prepared.size());
  for (const Prepared& item : prepared) {
    info.blocks.push_back(item.block);
  }
  live_transactions_.push_back(std::move(info));

  if (was_empty) {
    start_ = transaction_start;
    start_sequence_ = tid;
    internal::SuperblockInfo superblock;
    superblock.block_size = block_size_;
    superblock.maxlen = maxlen_;
    superblock.first = first_;
    superblock.sequence = start_sequence_;
    superblock.start = start_;
    std::string error;
    if (!internal::write_superblock(journal_, superblock, error)) {
      throw std::runtime_error(error);
    }
    if (!journal_.flush()) {
      throw std::runtime_error("failed to flush journal superblock");
    }
  }

  next_tid_ = tid + 1u;
  return tid;
}

TransactionId Journal::commit(const Transaction& transaction) {
  return commit(transaction.blocks, transaction.revokes);
}

void Journal::checkpoint() {
  if (live_transactions_.empty()) {
    return;
  }
  checkpoint_through(live_transactions_.back().tid);
}

bool Journal::checkpoint_through(TransactionId tid) {
  const internal::ScanOutcome scan = internal::scan_journal(journal_);
  if (!scan.superblock_ok) {
    throw std::runtime_error(scan.stop_reason);
  }
  if (scan.transactions.empty()) {
    return false;
  }

  std::size_t checkpointed = 0u;
  while (checkpointed < scan.transactions.size() &&
         scan.transactions[checkpointed].tid <= tid) {
    ++checkpointed;
  }
  if (checkpointed == 0u) {
    return false;
  }

  std::map<BlockNumber, TransactionId> max_revoke;
  for (const internal::ParsedTransaction& parsed : scan.transactions) {
    for (const BlockNumber block : parsed.revoked) {
      auto it = max_revoke.find(block);
      if (it == max_revoke.end() || it->second < parsed.tid) {
        max_revoke[block] = parsed.tid;
      }
    }
  }

  std::vector<std::uint8_t> data(block_size_, 0u);
  for (std::size_t i = 0u; i < checkpointed; ++i) {
    const internal::ParsedTransaction& parsed = scan.transactions[i];
    for (const internal::ParsedTag& tag : parsed.tags) {
      const auto revoked = max_revoke.find(tag.block);
      if (revoked != max_revoke.end() && parsed.tid <= revoked->second) {
        continue;
      }
      if (tag.block >= data_.block_count()) {
        throw std::runtime_error("journal tag points outside the data device");
      }
      if (!journal_.read_block(tag.journal_block, data.data())) {
        throw std::runtime_error("failed to read journal data during checkpoint");
      }
      if (crc32c(data.data(), data.size()) != tag.checksum) {
        throw std::runtime_error("journal data checksum failed during checkpoint");
      }
      restore_escape(data, tag.flags);
      if (!data_.write_block(tag.block, data.data())) {
        throw std::runtime_error("failed to checkpoint journal data block");
      }
    }
  }
  if (!data_.flush()) {
    throw std::runtime_error("failed to flush checkpointed data");
  }

  internal::SuperblockInfo superblock;
  superblock.block_size = block_size_;
  superblock.maxlen = maxlen_;
  superblock.first = first_;
  if (checkpointed < scan.transactions.size()) {
    const internal::ParsedTransaction& next = scan.transactions[checkpointed];
    start_ = next.start_block;
    start_sequence_ = next.tid;
  } else {
    start_ = 0u;
    start_sequence_ = next_tid_;
  }
  superblock.sequence = start_sequence_;
  superblock.start = start_;
  std::string error;
  if (!internal::write_superblock(journal_, superblock, error)) {
    throw std::runtime_error(error);
  }
  if (!journal_.flush()) {
    throw std::runtime_error("failed to flush checkpoint superblock");
  }

  std::vector<TransactionInfo> remaining;
  remaining.reserve(scan.transactions.size() - checkpointed);
  for (std::size_t i = checkpointed; i < scan.transactions.size(); ++i) {
    remaining.push_back(to_transaction_info(scan.transactions[i]));
  }
  live_transactions_ = std::move(remaining);
  return true;
}

TransactionId Journal::next_transaction_id() const noexcept {
  return next_tid_;
}

TransactionId Journal::start_sequence() const noexcept {
  return start_sequence_;
}

std::uint32_t Journal::start_block() const noexcept {
  return start_;
}

std::uint32_t Journal::head_block() const noexcept {
  return head_;
}

std::uint32_t Journal::journal_capacity() const noexcept {
  return maxlen_ - first_;
}

std::uint32_t Journal::block_size() const noexcept {
  return block_size_;
}

}  // namespace jbd2
