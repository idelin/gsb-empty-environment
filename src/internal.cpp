#include "internal.hpp"

#include <utility>

namespace jbd2 {
namespace internal {

std::uint32_t read_u32(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8u) |
         (static_cast<std::uint32_t>(p[2]) << 16u) |
         (static_cast<std::uint32_t>(p[3]) << 24u);
}

std::uint64_t read_u64(const std::uint8_t* p) noexcept {
  return static_cast<std::uint64_t>(read_u32(p)) |
         (static_cast<std::uint64_t>(read_u32(p + 4)) << 32u);
}

void write_u32(std::uint8_t* p, std::uint32_t value) noexcept {
  p[0] = static_cast<std::uint8_t>(value & 0xFFu);
  p[1] = static_cast<std::uint8_t>((value >> 8u) & 0xFFu);
  p[2] = static_cast<std::uint8_t>((value >> 16u) & 0xFFu);
  p[3] = static_cast<std::uint8_t>((value >> 24u) & 0xFFu);
}

void write_u64(std::uint8_t* p, std::uint64_t value) noexcept {
  write_u32(p, static_cast<std::uint32_t>(value & 0xFFFFFFFFu));
  write_u32(p + 4, static_cast<std::uint32_t>(value >> 32u));
}

std::uint32_t block_checksum(const std::uint8_t* block,
                             std::size_t block_size,
                             std::size_t checksum_offset) noexcept {
  std::uint32_t crc = crc32c(block, checksum_offset, 0u);
  const std::size_t tail = checksum_offset + 4u;
  if (tail < block_size) {
    crc = crc32c(block + tail, block_size - tail, crc);
  }
  return crc;
}

void seal_block(std::uint8_t* block, std::size_t block_size,
                std::size_t checksum_offset) noexcept {
  const std::uint32_t crc = block_checksum(block, block_size, checksum_offset);
  write_u32(block + checksum_offset, crc);
}

bool block_checksum_valid(const std::uint8_t* block, std::size_t block_size,
                          std::size_t checksum_offset) noexcept {
  if (checksum_offset + 4u > block_size) {
    return false;
  }
  const std::uint32_t stored = read_u32(block + checksum_offset);
  return stored == block_checksum(block, block_size, checksum_offset);
}

bool read_superblock(BlockDevice& device, SuperblockInfo& out,
                     std::string& error) {
  const std::uint32_t device_block_size = device.block_size();
  if (device_block_size < 32u) {
    error = "block size is too small for a journal superblock";
    return false;
  }
  if (device.block_count() < 3u) {
    error = "journal device must contain at least three blocks";
    return false;
  }
  std::vector<std::uint8_t> block(device_block_size, 0u);
  if (!device.read_block(0u, block.data())) {
    error = "failed to read journal superblock";
    return false;
  }
  if (read_u32(block.data()) != kJournalMagic) {
    error = "journal superblock magic mismatch";
    return false;
  }
  if (read_u32(block.data() + 4u) != JBD2_SUPERBLOCK_BLOCK) {
    error = "journal superblock has the wrong block type";
    return false;
  }
  if (!block_checksum_valid(block.data(), device_block_size,
                            kSuperblockChecksumOffset)) {
    error = "journal superblock checksum mismatch";
    return false;
  }

  SuperblockInfo info;
  info.sequence = read_u32(block.data() + 8u);
  info.start = read_u32(block.data() + 12u);
  info.maxlen = read_u32(block.data() + 16u);
  info.first = read_u32(block.data() + 20u);
  info.block_size = read_u32(block.data() + 24u);

  if (info.block_size != device_block_size) {
    error = "journal block size does not match the block device";
    return false;
  }
  if (info.sequence == 0u) {
    error = "journal sequence number zero is invalid";
    return false;
  }
  if (info.maxlen < 3u ||
      static_cast<std::uint64_t>(info.maxlen) > device.block_count()) {
    error = "journal s_maxlen is outside the device";
    return false;
  }
  if (info.first == 0u || info.first >= info.maxlen) {
    error = "journal s_first is outside the ring";
    return false;
  }
  if (info.start != 0u && (info.start < info.first || info.start >= info.maxlen)) {
    error = "journal s_start is outside the ring";
    return false;
  }

  out = info;
  return true;
}

bool write_superblock(BlockDevice& device, const SuperblockInfo& info,
                      std::string& error) {
  if (info.block_size != device.block_size()) {
    error = "superblock block size does not match the block device";
    return false;
  }
  if (info.sequence == 0u) {
    error = "superblock sequence number zero is invalid";
    return false;
  }
  if (info.maxlen < 3u || info.first == 0u || info.first >= info.maxlen) {
    error = "invalid superblock geometry";
    return false;
  }
  if (info.start != 0u && (info.start < info.first || info.start >= info.maxlen)) {
    error = "invalid superblock s_start";
    return false;
  }
  std::vector<std::uint8_t> block(device.block_size(), 0u);
  write_u32(block.data(), kJournalMagic);
  write_u32(block.data() + 4u, JBD2_SUPERBLOCK_BLOCK);
  write_u32(block.data() + 8u, info.sequence);
  write_u32(block.data() + 12u, info.start);
  write_u32(block.data() + 16u, info.maxlen);
  write_u32(block.data() + 20u, info.first);
  write_u32(block.data() + 24u, info.block_size);
  seal_block(block.data(), block.size(), kSuperblockChecksumOffset);
  if (!device.write_block(0u, block.data())) {
    error = "failed to write journal superblock";
    return false;
  }
  return true;
}

std::uint32_t next_ring_block(std::uint32_t block,
                              const SuperblockInfo& info) noexcept {
  const std::uint32_t next = block + 1u;
  return (next >= info.maxlen) ? info.first : next;
}

std::uint32_t ring_distance(std::uint32_t from, std::uint32_t to,
                            const SuperblockInfo& info) noexcept {
  const std::uint32_t capacity = info.maxlen - info.first;
  if (to >= from) {
    return to - from;
  }
  return capacity - (from - to);
}

namespace {

bool block_is_zero(const std::uint8_t* block, std::size_t size) noexcept {
  for (std::size_t i = 0u; i < size; ++i) {
    if (block[i] != 0u) {
      return false;
    }
  }
  return true;
}

enum class AttemptResult { Committed, End };

AttemptResult attempt_transaction(BlockDevice& device,
                                  const SuperblockInfo& info,
                                  TransactionId expected, std::uint32_t& pos,
                                  std::uint32_t& traversed,
                                  ParsedTransaction& transaction,
                                  bool& truncated, std::string& reason) {
  const std::uint32_t block_size = info.block_size;
  const std::uint32_t capacity = info.maxlen - info.first;
  std::vector<std::uint8_t> block(block_size, 0u);
  const auto next = [&info](std::uint32_t nr) {
    return next_ring_block(nr, info);
  };

  if (!device.read_block(pos, block.data())) {
    truncated = true;
    reason = "failed to read journal block " + std::to_string(pos);
    return AttemptResult::End;
  }

  const auto set_bad = [&](const std::string& why) {
    truncated = true;
    reason = why + " at journal block " + std::to_string(pos);
    return AttemptResult::End;
  };

  if (read_u32(block.data()) != kJournalMagic) {
    if (block_is_zero(block.data(), block.size())) {
      truncated = false;
      reason = "clean end of journal at block " + std::to_string(pos);
      return AttemptResult::End;
    }
    return set_bad("journal magic mismatch");
  }

  const std::uint32_t first_type = read_u32(block.data() + 4u);
  const std::uint32_t first_sequence = read_u32(block.data() + 8u);
  if (first_sequence != expected) {
    if (first_sequence < expected) {
      truncated = false;
      reason = "ring wrapped to older transaction " +
               std::to_string(first_sequence);
      return AttemptResult::End;
    }
    return set_bad("transaction sequence gap (saw " +
                   std::to_string(first_sequence) + ", expected " +
                   std::to_string(expected) + ")");
  }
  if (first_type != JBD2_REVOKE_BLOCK &&
      first_type != JBD2_DESCRIPTOR_BLOCK &&
      first_type != JBD2_COMMIT_BLOCK) {
    return set_bad("unexpected journal block type");
  }

  ParsedTransaction parsed;
  parsed.tid = expected;
  parsed.start_block = pos;
  std::uint32_t running_crc = 0u;
  std::uint32_t log_blocks = 0u;

  const auto consume_header_block = [&](std::uint32_t type) {
    if (read_u32(block.data()) != kJournalMagic ||
        read_u32(block.data() + 4u) != type ||
        read_u32(block.data() + 8u) != expected) {
      return false;
    }
    if (!block_checksum_valid(block.data(), block.size(),
                              kHeaderChecksumOffset)) {
      return false;
    }
    running_crc = crc32c(block.data(), block.size(), running_crc);
    ++log_blocks;
    ++traversed;
    pos = next(pos);
    if (traversed > capacity || log_blocks > capacity) {
      return false;
    }
    return true;
  };

  // REVOKE records precede descriptor/data records in a transaction.
  std::uint32_t type = first_type;
  while (type == JBD2_REVOKE_BLOCK) {
    if (!consume_header_block(JBD2_REVOKE_BLOCK)) {
      return set_bad("invalid revoke block");
    }
    const std::uint32_t count = read_u32(block.data() + kRevokeCountOffset);
    const std::uint32_t max_count = static_cast<std::uint32_t>(
        (block.size() - kRevokeDataOffset) / sizeof(std::uint64_t));
    if (count > max_count) {
      return set_bad("revoke block entry count overflow");
    }
    for (std::uint32_t i = 0u; i < count; ++i) {
      parsed.revoked.push_back(
          read_u64(block.data() + kRevokeDataOffset +
                   static_cast<std::size_t>(i) * 8u));
    }
    if (!device.read_block(pos, block.data())) {
      return set_bad("failed to read after revoke block");
    }
    type = read_u32(block.data() + 4u);
  }

  // One or more descriptor blocks.  Each descriptor is followed by the data
  // blocks named by its tags.
  while (type == JBD2_DESCRIPTOR_BLOCK) {
    if (read_u32(block.data() + 8u) != expected) {
      return set_bad("descriptor sequence mismatch");
    }
    if (!consume_header_block(JBD2_DESCRIPTOR_BLOCK)) {
      return set_bad("invalid descriptor block");
    }

    struct Descriptor {
      BlockNumber block;
      std::uint32_t checksum;
      std::uint32_t flags;
    };
    std::vector<Descriptor> tags;
    bool saw_last = false;
    for (std::size_t offset = kHeaderSize;
         offset + kTagSize <= block.size(); offset += kTagSize) {
      Descriptor tag;
      tag.block = read_u64(block.data() + offset);
      tag.checksum = read_u32(block.data() + offset + 8u);
      tag.flags = read_u32(block.data() + offset + 12u);
      tags.push_back(tag);
      if ((tag.flags & JBD2_FLAG_LAST_TAG) != 0u) {
        saw_last = true;
        break;
      }
    }
    if (tags.empty() || !saw_last) {
      return set_bad("descriptor block has no LAST_TAG");
    }

    for (const Descriptor& tag : tags) {
      if (!device.read_block(pos, block.data())) {
        return set_bad("failed to read transaction data block");
      }
      if (crc32c(block.data(), block.size()) != tag.checksum) {
        return set_bad("data block checksum mismatch");
      }
      running_crc = crc32c(block.data(), block.size(), running_crc);
      ParsedTag parsed_tag;
      parsed_tag.block = tag.block;
      parsed_tag.checksum = tag.checksum;
      parsed_tag.flags = tag.flags;
      parsed_tag.journal_block = pos;
      parsed.tags.push_back(parsed_tag);
      ++log_blocks;
      ++traversed;
      pos = next(pos);
      if (traversed > capacity || log_blocks > capacity) {
        return set_bad("transaction exceeds journal capacity");
      }
    }
    if (!device.read_block(pos, block.data())) {
      return set_bad("failed to read after transaction data");
    }
    type = read_u32(block.data() + 4u);
  }

  if (type != JBD2_COMMIT_BLOCK) {
    return set_bad("transaction has no COMMIT block");
  }
  if (read_u32(block.data() + 8u) != expected) {
    return set_bad("commit sequence mismatch");
  }
  if (!block_checksum_valid(block.data(), block.size(),
                            kHeaderChecksumOffset)) {
    return set_bad("commit block checksum mismatch");
  }
  const std::uint32_t transaction_crc =
      read_u32(block.data() + kCommitTransactionChecksumOffset);
  const std::uint32_t committed_blocks =
      read_u32(block.data() + kCommitBlockCountOffset);
  if (transaction_crc != running_crc) {
    return set_bad("whole-transaction checksum mismatch");
  }
  if (committed_blocks != log_blocks) {
    return set_bad("commit block count mismatch");
  }

  parsed.commit_block = pos;
  parsed.log_blocks = log_blocks;
  parsed.end_block = next(pos);
  ++traversed;
  pos = parsed.end_block;
  transaction = std::move(parsed);
  return AttemptResult::Committed;
}

}  // namespace

ScanOutcome scan_journal(BlockDevice& device) {
  ScanOutcome out;
  std::string superblock_error;
  if (!read_superblock(device, out.superblock, superblock_error)) {
    out.stop_reason = superblock_error;
    return out;
  }
  out.superblock_ok = true;
  out.scan_end = out.superblock.start;
  out.resume_block = out.superblock.start;
  if (out.superblock.start == 0u) {
    out.resume_block = out.superblock.first;
    out.stop_reason = "journal is empty (s_start == 0)";
    return out;
  }

  TransactionId expected = out.superblock.sequence;
  std::uint32_t pos = out.superblock.start;
  std::uint32_t traversed = 0u;
  while (true) {
    const std::uint32_t attempt_start = pos;
    ParsedTransaction transaction;
    bool truncated = false;
    std::string reason;
    const AttemptResult result =
        attempt_transaction(device, out.superblock, expected, pos, traversed,
                            transaction, truncated, reason);
    if (result == AttemptResult::End) {
      out.truncated = truncated;
      out.stop_reason = reason;
      out.scan_end = pos;
      out.resume_block = attempt_start;
      break;
    }
    out.last_commit = transaction.tid;
    out.transactions.push_back(std::move(transaction));
    out.resume_block = pos;
    ++expected;
  }
  out.scanned_blocks = traversed;
  return out;
}

}  // namespace internal
}  // namespace jbd2
