#include "internal.hpp"

#include <map>
#include <utility>
#include <vector>

namespace jbd2 {
namespace {

TransactionInfo to_info(const internal::ParsedTransaction& parsed) {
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

}  // namespace

Recovery::Recovery(BlockDevice& journal_device, BlockDevice& data_device)
    : journal_(journal_device), data_(data_device) {}

RecoveryReport Recovery::recover() {
  return run(true);
}

RecoveryReport Recovery::scan_only() const {
  return run(false);
}

RecoveryReport Recovery::run(bool replay) const {
  RecoveryReport report;
  if (journal_.block_size() != data_.block_size()) {
    report.stop_reason =
        "journal and data devices must use the same block size";
    return report;
  }
  const internal::ScanOutcome scan = internal::scan_journal(journal_);
  report.has_superblock = scan.superblock_ok;
  report.first_sequence = scan.superblock.sequence;
  report.scanned_blocks = scan.scanned_blocks;
  report.scan_stop_block = scan.scan_end;
  report.stop_reason = scan.stop_reason;
  if (!scan.superblock_ok) {
    return report;
  }

  report.truncated = scan.truncated;
  report.last_commit = scan.last_commit;
  report.committed_transactions =
      static_cast<std::uint32_t>(scan.transactions.size());
  report.transactions.reserve(scan.transactions.size());
  for (const internal::ParsedTransaction& parsed : scan.transactions) {
    report.transactions.push_back(to_info(parsed));
  }

  // PASS_REVOKE: remember the newest transaction that revoked each block.
  std::map<BlockNumber, TransactionId> max_revoke;
  for (const internal::ParsedTransaction& parsed : scan.transactions) {
    for (const BlockNumber block : parsed.revoked) {
      auto it = max_revoke.find(block);
      if (it == max_revoke.end() || it->second < parsed.tid) {
        max_revoke[block] = parsed.tid;
      }
    }
  }
  report.revoked_blocks = static_cast<std::uint64_t>(max_revoke.size());

  if (replay) {
    // PASS_REPLAY: replay in transaction order, but never overwrite a block
    // whose newest revoke is at least as new as the transaction being replayed.
    std::vector<std::uint8_t> data(journal_.block_size(), 0u);
    for (const internal::ParsedTransaction& parsed : scan.transactions) {
      for (const internal::ParsedTag& tag : parsed.tags) {
        const auto revoked = max_revoke.find(tag.block);
        if (revoked != max_revoke.end() && parsed.tid <= revoked->second) {
          ++report.skipped_revoked_blocks;
          continue;
        }
        if (tag.block >= data_.block_count()) {
          report.stop_reason = "journal tag points outside the data device";
          return report;
        }
        if (!journal_.read_block(tag.journal_block, data.data())) {
          report.stop_reason = "failed to read journal data block";
          return report;
        }
        if (crc32c(data.data(), data.size()) != tag.checksum) {
          report.stop_reason = "journal data checksum failed during replay";
          return report;
        }
        if ((tag.flags & JBD2_FLAG_ESCAPE) != 0u) {
          internal::write_u32(data.data(), kJournalMagic);
        }
        if (!data_.write_block(tag.block, data.data())) {
          report.stop_reason = "failed to write data device during replay";
          return report;
        }
        ++report.replayed_blocks;
      }
    }
    if (!data_.flush()) {
      report.stop_reason = "failed to flush replayed data";
      return report;
    }
  }

  report.ok = true;
  return report;
}

}  // namespace jbd2
