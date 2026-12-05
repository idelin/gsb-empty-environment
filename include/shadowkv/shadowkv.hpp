#ifndef SHADOWKV_SHADOWKV_HPP
#define SHADOWKV_SHADOWKV_HPP

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace shadowkv {

inline constexpr std::uint32_t kPageSize = 4096U;
inline constexpr std::uint64_t kNoReader = std::numeric_limits<std::uint64_t>::max();

std::uint32_t crc32c(const void* data, std::size_t length) noexcept;

class ShadowKvError : public std::runtime_error {
 public:
  explicit ShadowKvError(const std::string& message) : std::runtime_error(message) {}
};

class PowerLossError final : public ShadowKvError {
 public:
  explicit PowerLossError(const std::string& message) : ShadowKvError(message) {}
};

struct MetaRecord {
  std::uint64_t txnid = 0;
  std::uint64_t main_root = 0;
  std::uint64_t free_root = 0;
  std::uint64_t total_pages = 0;
};

struct MetaInfo : MetaRecord {
  std::uint32_t active_slot = 0;
  std::uint32_t valid_meta_slots = 0;
};

struct Stats {
  std::uint64_t commits = 0;
  std::uint64_t fresh_pages = 0;
  std::uint64_t reused_pages = 0;
  std::uint64_t active_readers = 0;
  std::uint64_t reader_registrations = 0;
  std::size_t reader_capacity = 0;
};

struct FreeRecordInfo {
  std::uint64_t txnid = 0;
  std::vector<std::uint64_t> pages;
};

struct DatabaseOptions {
  std::size_t reader_table_capacity = 4096;
  bool durable_commits = true;
};

using PageBytes = std::array<std::uint8_t, kPageSize>;

class BlockDevice {
 public:
  virtual ~BlockDevice();

  virtual PageBytes readPage(std::uint64_t pgno) const = 0;
  virtual void writePage(std::uint64_t pgno, const PageBytes& page) = 0;
  virtual void sync();
  virtual std::uint64_t pageCount() const = 0;
};

class MemoryBlockDevice final : public BlockDevice {
 public:
  explicit MemoryBlockDevice(std::uint64_t initial_pages = 0);

  PageBytes readPage(std::uint64_t pgno) const override;
  void writePage(std::uint64_t pgno, const PageBytes& page) override;
  std::uint64_t pageCount() const override;

 std::shared_ptr<MemoryBlockDevice> clone() const;

 private:
  std::vector<PageBytes> pages_;
  mutable std::mutex io_mutex_;
};

class FileBlockDevice final : public BlockDevice {
 public:
  explicit FileBlockDevice(const std::string& path);
  ~FileBlockDevice() override;

  PageBytes readPage(std::uint64_t pgno) const override;
  void writePage(std::uint64_t pgno, const PageBytes& page) override;
  void sync() override;
  std::uint64_t pageCount() const override;

 private:
  int fd_ = -1;
};

class ReaderTable {
 private:
  struct Slot {
    std::atomic<std::uint64_t> encoded_txnid;
    Slot() : encoded_txnid(0) {}
  };

 public:
  explicit ReaderTable(std::size_t capacity);
  ~ReaderTable();

  ReaderTable(const ReaderTable&) = delete;
  ReaderTable& operator=(const ReaderTable&) = delete;

  std::size_t registerReader(std::uint64_t txnid);
  void unregister(std::size_t slot) noexcept;
  std::uint64_t oldest() const noexcept;
  std::size_t activeCount() const noexcept;
  std::uint64_t registrations() const noexcept;

 private:
  std::vector<std::unique_ptr<Slot>> slots_;
  std::atomic<std::uint64_t> registrations_{0};
};

class Database;

class ReadTxn {
 public:
  explicit ReadTxn(Database& database);
  ~ReadTxn();

  ReadTxn(const ReadTxn&) = delete;
  ReadTxn& operator=(const ReadTxn&) = delete;
  ReadTxn(ReadTxn&& other) noexcept;
  ReadTxn& operator=(ReadTxn&& other) noexcept;

  bool get(std::string_view key, std::string* value) const;
  std::uint64_t txnid() const noexcept { return txnid_; }
  std::uint64_t root() const noexcept { return root_; }
  void close() noexcept;

 private:
  friend class Database;

  Database* db_ = nullptr;
  std::uint64_t txnid_ = 0;
  std::uint64_t root_ = 0;
  std::size_t slot_ = static_cast<std::size_t>(-1);
  bool active_ = false;
};

class WriteTxn {
 public:
  ~WriteTxn();

  WriteTxn(const WriteTxn&) = delete;
  WriteTxn& operator=(const WriteTxn&) = delete;
  WriteTxn(WriteTxn&& other) noexcept = default;
  WriteTxn& operator=(WriteTxn&& other) noexcept = default;

  void put(std::string_view key, std::string_view value);
  bool get(std::string_view key, std::string* value) const;
  void commit();
  void abort() noexcept;

  std::uint64_t txnid() const noexcept { return txnid_; }
  bool finished() const noexcept { return finished_; }
  bool committed() const noexcept { return committed_; }

 private:
  struct Candidate {
    std::uint64_t pgno = 0;
    std::uint64_t source_txn = 0;
  };

  friend class Database;
  friend struct BTreeEngine;

  explicit WriteTxn(Database& database);

  PageBytes loadPage(std::uint64_t pgno) const;
  void storePage(std::uint64_t pgno, PageBytes page);
  std::uint64_t allocateFreshPage();
  std::uint64_t allocatePage();
  void collectCandidates(std::uint64_t oldest_reader);
  void finalizeConsumedRecords();
  void publishCommit();

  Database* db_ = nullptr;
  std::unique_lock<std::mutex> writer_lock_;
  std::uint64_t txnid_ = 0;
  MetaRecord base_meta_{};
  std::uint64_t main_root_ = 0;
  std::uint64_t free_root_ = 0;
  std::uint64_t total_pages_ = 0;

  std::unordered_map<std::uint64_t, PageBytes> dirty_;
  std::vector<std::uint64_t> main_freed_;
  std::vector<std::uint64_t> free_replaced_;
  std::unordered_map<std::uint64_t, std::vector<std::uint64_t>> consumed_by_source_;
  std::unordered_set<std::uint64_t> claimed_candidates_;
  std::vector<Candidate> candidates_;
  std::size_t candidate_index_ = 0;
  bool reuse_allowed_ = true;
  bool finished_ = false;
  bool committed_ = false;
};

class Database {
 public:
  static std::shared_ptr<Database> open(std::shared_ptr<BlockDevice> device,
                                       DatabaseOptions options = {});
  static std::shared_ptr<Database> openFile(const std::string& path,
                                            DatabaseOptions options = {});
  ~Database();

  ReadTxn beginRead();
  WriteTxn beginWrite();

  MetaInfo metaInfo() const;
  Stats stats() const;
  std::uint64_t oldestReaderTxnid() const noexcept;
  std::vector<FreeRecordInfo> freeRecords() const;
  bool checkIntegrity() const;

 private:
  friend class ReadTxn;
  friend class WriteTxn;
  friend struct BTreeEngine;

  Database(std::shared_ptr<BlockDevice> device, DatabaseOptions options);
  void openStorage();
  static bool decodeMeta(const PageBytes& page, MetaRecord* meta);
  static PageBytes encodeMeta(const MetaRecord& meta);
  void writeMetaSlot(std::uint32_t slot, const MetaRecord& meta);

  std::shared_ptr<BlockDevice> device_;
  DatabaseOptions options_;
  ReaderTable readers_;

  mutable std::mutex meta_mutex_;
  MetaRecord current_meta_{};
  std::uint32_t active_slot_ = 0;
  std::uint32_t valid_meta_slots_ = 0;
  std::atomic<std::uint64_t> current_txnid_{0};

  std::mutex writer_mutex_;
  std::atomic<std::uint64_t> fresh_pages_{0};
  std::atomic<std::uint64_t> reused_pages_{0};
  std::atomic<std::uint64_t> commits_{0};
};

}  // namespace shadowkv

#endif
