#ifndef JBD2_JOURNAL_HPP
#define JBD2_JOURNAL_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace jbd2 {

using BlockNumber = std::uint64_t;
using TransactionId = std::uint32_t;

inline constexpr std::uint32_t kJournalMagic = 0xC03B3998u;
inline constexpr std::uint32_t kDefaultBlockSize = 4096u;
inline constexpr std::uint32_t JBD2_MAGIC_NUMBER = kJournalMagic;

enum class JournalBlockType : std::uint32_t {
  Descriptor = 1,
  Commit = 2,
  Superblock = 4,
  Revoke = 5,
};

inline constexpr std::uint32_t JBD2_DESCRIPTOR_BLOCK = 1u;
inline constexpr std::uint32_t JBD2_COMMIT_BLOCK = 2u;
inline constexpr std::uint32_t JBD2_SUPERBLOCK_BLOCK = 4u;
inline constexpr std::uint32_t JBD2_REVOKE_BLOCK = 5u;

inline constexpr std::uint32_t JBD2_FLAG_ESCAPE = 0x0001u;
inline constexpr std::uint32_t JBD2_FLAG_LAST_TAG = 0x0008u;

// Castagnoli CRC32C (the checksum used by JBD2/ext4).
std::uint32_t crc32c(const void* data, std::size_t length,
                     std::uint32_t seed = 0u);
std::uint32_t crc32c(const std::vector<std::uint8_t>& data,
                     std::uint32_t seed = 0u);

class BlockDevice {
 public:
  virtual ~BlockDevice() = default;

  virtual std::uint32_t block_size() const noexcept = 0;
  virtual std::uint64_t block_count() const noexcept = 0;
  virtual bool read_block(std::uint64_t block, std::uint8_t* out) = 0;
  virtual bool write_block(std::uint64_t block, const std::uint8_t* in) = 0;
  virtual bool flush() { return true; }
};

// A deterministic block device used by unit tests and for in-process crash
// simulation.  It is intentionally not thread safe.
class MemoryBlockDevice final : public BlockDevice {
 public:
  MemoryBlockDevice(std::uint64_t block_count, std::uint32_t block_size,
                    std::uint8_t fill = 0u);

  std::uint32_t block_size() const noexcept override;
  std::uint64_t block_count() const noexcept override;
  bool read_block(std::uint64_t block, std::uint8_t* out) override;
  bool write_block(std::uint64_t block, const std::uint8_t* in) override;
  bool flush() override;

  std::vector<std::uint8_t> snapshot() const;
  bool restore(const std::vector<std::uint8_t>& image);
  std::vector<std::uint8_t> block(std::uint64_t block) const;
  bool set_block(std::uint64_t block,
                 const std::vector<std::uint8_t>& contents);
  bool poke(std::uint64_t block, std::size_t offset, const void* data,
            std::size_t length);

 private:
  std::uint32_t block_size_;
  std::uint64_t block_count_;
  std::vector<std::uint8_t> storage_;
};

struct JournalConfig {
  // Zero means "use the block size reported by the journal device".
  std::uint32_t block_size = 0u;
  TransactionId start_sequence = 1u;
  // When true, old committed transactions are checkpointed automatically if
  // the ring cannot hold the next transaction.
  bool auto_checkpoint = true;
};

struct LogBlock {
  BlockNumber block = 0u;
  std::vector<std::uint8_t> data;
};

struct Transaction {
  std::vector<LogBlock> blocks;
  std::vector<BlockNumber> revokes;
};

struct TransactionInfo {
  TransactionId tid = 0u;
  std::uint32_t start_block = 0u;
  std::uint32_t commit_block = 0u;
  std::uint32_t end_block = 0u;  // block immediately after COMMIT
  std::vector<BlockNumber> blocks;
  std::vector<BlockNumber> revoked;
};

struct RecoveryReport {
  bool ok = false;
  bool has_superblock = false;
  bool truncated = false;
  TransactionId first_sequence = 0u;
  TransactionId last_commit = 0u;
  std::uint32_t committed_transactions = 0u;
  std::uint64_t replayed_blocks = 0u;
  std::uint64_t skipped_revoked_blocks = 0u;
  std::uint64_t revoked_blocks = 0u;
  std::uint32_t scanned_blocks = 0u;
  std::uint32_t scan_stop_block = 0u;
  std::string stop_reason;
  std::vector<TransactionInfo> transactions;
};

// Append-only writer for the journal.  Committable transactions are made
// durable in the journal before commit() returns.  The ring is reclaimed by
// checkpointing committed transactions to the data device.
class Journal {
 public:
  Journal(BlockDevice& journal_device, BlockDevice& data_device,
          const JournalConfig& config = JournalConfig());

  Journal(const Journal&) = delete;
  Journal& operator=(const Journal&) = delete;

  static void format(BlockDevice& journal_device,
                     const JournalConfig& config = JournalConfig());

  TransactionId commit(
      const std::vector<LogBlock>& blocks,
      const std::vector<BlockNumber>& revoke_blocks = {});
  TransactionId commit(const Transaction& transaction);

  // Checkpoint all currently committed transactions.
  void checkpoint();
  // Checkpoint every committed transaction with tid <= tid.  Returns true if
  // such a transaction existed and was applied; false if tid is too new.
  bool checkpoint_through(TransactionId tid);

  TransactionId next_transaction_id() const noexcept;
  TransactionId start_sequence() const noexcept;
  std::uint32_t start_block() const noexcept;
  std::uint32_t head_block() const noexcept;
  std::uint32_t journal_capacity() const noexcept;
  std::uint32_t block_size() const noexcept;

 private:
  void ensure_space(std::uint32_t blocks_needed);

  BlockDevice& journal_;
  BlockDevice& data_;
  JournalConfig config_;
  std::uint32_t block_size_ = 0u;
  std::uint32_t maxlen_ = 0u;
  std::uint32_t first_ = 0u;
  std::uint32_t head_ = 0u;
  std::uint32_t start_ = 0u;
  TransactionId start_sequence_ = 0u;
  TransactionId next_tid_ = 0u;
  std::vector<TransactionInfo> live_transactions_;
};

// Replays committed transactions using JBD2's SCAN / REVOKE / REPLAY order.
// recover() is idempotent: applying it twice produces the same data device.
class Recovery {
 public:
  Recovery(BlockDevice& journal_device, BlockDevice& data_device);

  RecoveryReport recover();
  // Parse and validate the journal without modifying the data device.
  RecoveryReport scan_only() const;

 private:
  RecoveryReport run(bool replay) const;

  BlockDevice& journal_;
  BlockDevice& data_;
};

}  // namespace jbd2

#endif  // JBD2_JOURNAL_HPP
