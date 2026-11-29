#ifndef WRITE_THREAD_WRITE_THREAD_H_
#define WRITE_THREAD_WRITE_THREAD_H_

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace write_thread {

// A small status type keeps the engine dependency free while still allowing
// callers to distinguish WAL failures from MemTable failures.
enum class StatusCode : std::uint8_t {
  kOk = 0,
  kWalError = 1,
  kMemTableError = 2,
  kShutdown = 3,
  kInvalidArgument = 4,
};

class Status {
 public:
  Status() noexcept = default;
  Status(StatusCode code, std::string message);

  static Status Ok() noexcept;
  static Status WalError(std::string message);
  static Status MemTableError(std::string message);
  static Status Shutdown(std::string message);
  static Status InvalidArgument(std::string message);

  bool ok() const noexcept { return code_ == StatusCode::kOk; }
  explicit operator bool() const noexcept { return ok(); }
  StatusCode code() const noexcept { return code_; }
  const std::string& message() const noexcept { return message_; }
  std::string ToString() const;

 private:
  StatusCode code_ = StatusCode::kOk;
  std::string message_;
};

bool operator==(const Status& lhs, const Status& rhs) noexcept;
bool operator!=(const Status& lhs, const Status& rhs) noexcept;

enum class WriteOperationType : std::uint8_t {
  kPut = 0,
  kDelete = 1,
};

struct WriteOperation {
  WriteOperationType type = WriteOperationType::kPut;
  std::string key;
  std::string value;
};

// WriteBatch is intentionally a tiny value type. Every operation consumes one
// globally unique sequence number, and all operations in a batch are handed to
// the MemTable callback together.
class WriteBatch {
 public:
  WriteBatch() = default;
  explicit WriteBatch(std::uint64_t tag) noexcept : tag_(tag) {}

  WriteBatch& Put(std::string key, std::string value);
  WriteBatch& Delete(std::string key);

  const std::vector<WriteOperation>& operations() const noexcept {
    return operations_;
  }
  std::size_t Count() const noexcept { return operations_.size(); }
  std::size_t ApproximateSize() const noexcept;
  bool empty() const noexcept { return operations_.empty(); }

  std::uint64_t tag() const noexcept { return tag_; }
  void set_tag(std::uint64_t tag) noexcept { tag_ = tag; }

 private:
  std::vector<WriteOperation> operations_;
  std::uint64_t tag_ = 0;
};

struct WriteOptions {
  bool sync = false;
  bool disable_wal = false;
  bool no_slowdown = false;
  bool exclusive_memtable = false;
};

inline bool operator==(const WriteOptions& lhs, const WriteOptions& rhs) noexcept {
  return lhs.sync == rhs.sync && lhs.disable_wal == rhs.disable_wal &&
         lhs.no_slowdown == rhs.no_slowdown &&
         lhs.exclusive_memtable == rhs.exclusive_memtable;
}

inline bool operator!=(const WriteOptions& lhs, const WriteOptions& rhs) noexcept {
  return !(lhs == rhs);
}

// Metadata for a formed Write Group. The observer is intended for metrics and
// tests; it runs synchronously on the WAL Leader.
struct WriteGroupInfo {
  std::uint64_t group_id = 0;
  std::uint64_t first_sequence = 0;
  std::size_t batch_count = 0;
  std::size_t byte_size = 0;
  bool sync = false;
  bool disable_wal = false;
  bool no_slowdown = false;
  bool exclusive_memtable = false;
  std::vector<std::uint64_t> batch_tags;
};

// The WAL callback sees exactly the members of one compatible group. It is
// called once per WAL-enabled group and is responsible for the group's durable
// write and, when sync is true, its durability barrier (for example fsync).
struct WalGroupView {
  std::uint64_t group_id = 0;
  bool sync = false;
  std::size_t byte_size = 0;
  std::vector<const WriteBatch*> batches;
  std::vector<const WriteOptions*> options;
};

using WalWriter = std::function<Status(const WalGroupView&)>;
using MemTableWriter = std::function<Status(
    std::uint64_t first_sequence, const WriteBatch& batch,
    const WriteOptions& options)>;
using GroupObserver = std::function<void(const WriteGroupInfo&)>;

// SequencePublisher is the visibility gate for MemTable readers. Writers
// reserve ranges while WAL is serialized, but a reserved range does not become
// visible until Complete() is called. Complete() may arrive out of order; the
// published sequence advances only across a gap-free prefix.
class SequencePublisher {
 public:
  explicit SequencePublisher(std::uint64_t initial_sequence = 0) noexcept;
  ~SequencePublisher() = default;

  SequencePublisher(const SequencePublisher&) = delete;
  SequencePublisher& operator=(const SequencePublisher&) = delete;

  // Reserves [result, result + count) and returns the first sequence number.
  std::uint64_t Reserve(std::uint64_t count) noexcept;

  // Marks a reserved range complete. Returns false for a duplicate or an
  // overlapping range; such a call never advances visibility.
  bool Complete(std::uint64_t first_sequence, std::uint64_t count) noexcept;

  std::uint64_t LastPublishedSequence() const noexcept {
    return last_published_.load(std::memory_order_acquire);
  }
  std::uint64_t NextSequence() const noexcept {
    return next_sequence_.load(std::memory_order_acquire);
  }
  bool IsPublished(std::uint64_t sequence) const noexcept {
    return sequence <= LastPublishedSequence();
  }

  void WaitForPublished(std::uint64_t sequence);
  bool WaitForPublished(std::uint64_t sequence, std::chrono::milliseconds timeout);

 private:
  std::atomic<std::uint64_t> next_sequence_;
  std::atomic<std::uint64_t> last_published_;
  std::mutex mutex_;
  std::condition_variable published_cv_;
  // Completed but not yet publishable ranges, keyed by their first sequence.
  std::map<std::uint64_t, std::uint64_t> completed_;
};

struct WriteThreadOptions {
  // A follower is not admitted when adding it would exceed this limit. A lone
  // oversized request is still allowed so the queue can make progress.
  std::size_t max_write_batch_group_size = 1024U * 1024U;
  std::size_t memtable_threads = 4;
  // In pipelined mode WAL leadership is handed to the next queued writer as
  // soon as the current group is submitted to the MemTable queue.
  bool enable_pipelined_write = false;
  // When true, group members can be applied by different MemTable workers. The
  // last finisher publishes the group. The callback must therefore be safe for
  // concurrent calls when this option is enabled.
  bool parallel_memtable_writes = true;
  GroupObserver group_observer;
};

struct WriteThreadStats {
  std::uint64_t groups_formed = 0;
  std::uint64_t wal_groups = 0;
  std::uint64_t wal_syncs = 0;
  std::uint64_t wal_failures = 0;
  std::uint64_t memtable_failures = 0;
  std::uint64_t writer_batches = 0;
  std::uint64_t published_groups = 0;
};

struct WriteResult {
  Status status;
  std::uint64_t first_sequence = 0;
  std::size_t operation_count = 0;

  bool ok() const noexcept { return status.ok(); }
  bool has_sequence() const noexcept {
    return status.ok() && operation_count != 0;
  }
};

// A WriteThread instance owns a lock-free ingress queue, one active WAL Leader,
// a MemTable worker pool, and a SequencePublisher. Write() blocks the caller
// until its batch is durable (unless WAL is disabled) and visible.
class WriteThread {
 public:
  explicit WriteThread(WriteThreadOptions options = {},
                       WalWriter wal_writer = {},
                       MemTableWriter memtable_writer = {});
  ~WriteThread();

  WriteThread(const WriteThread&) = delete;
  WriteThread& operator=(const WriteThread&) = delete;

  WriteResult Write(const WriteBatch& batch, const WriteOptions& options = {});
  WriteResult Write(WriteBatch&& batch, const WriteOptions& options = {});

  const WriteThreadOptions& options() const noexcept;
  bool pipelined_write() const noexcept;

  SequencePublisher& sequence_publisher() noexcept;
  const SequencePublisher& sequence_publisher() const noexcept;
  std::uint64_t LastPublishedSequence() const noexcept;

  WriteThreadStats stats() const noexcept;

  // Stops admission and joins the MemTable workers. The caller must ensure no
  // Write() is in flight while Shutdown() executes.
  void Shutdown() noexcept;

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace write_thread

#endif  // WRITE_THREAD_WRITE_THREAD_H_
