#include "write_thread.h"

#include <algorithm>
#include <deque>
#include <exception>
#include <iterator>
#include <limits>
#include <thread>
#include <utility>

namespace write_thread {

Status::Status(StatusCode code, std::string message)
    : code_(code), message_(std::move(message)) {}

Status Status::Ok() noexcept { return Status(); }

Status Status::WalError(std::string message) {
  return Status(StatusCode::kWalError, std::move(message));
}

Status Status::MemTableError(std::string message) {
  return Status(StatusCode::kMemTableError, std::move(message));
}

Status Status::Shutdown(std::string message) {
  return Status(StatusCode::kShutdown, std::move(message));
}

Status Status::InvalidArgument(std::string message) {
  return Status(StatusCode::kInvalidArgument, std::move(message));
}

std::string Status::ToString() const {
  if (ok()) {
    return "OK";
  }
  return message_.empty() ? "error" : message_;
}

bool operator==(const Status& lhs, const Status& rhs) noexcept {
  return lhs.code() == rhs.code() && lhs.message() == rhs.message();
}

bool operator!=(const Status& lhs, const Status& rhs) noexcept {
  return !(lhs == rhs);
}

WriteBatch& WriteBatch::Put(std::string key, std::string value) {
  WriteOperation operation;
  operation.type = WriteOperationType::kPut;
  operation.key = std::move(key);
  operation.value = std::move(value);
  operations_.push_back(std::move(operation));
  return *this;
}

WriteBatch& WriteBatch::Delete(std::string key) {
  WriteOperation operation;
  operation.type = WriteOperationType::kDelete;
  operation.key = std::move(key);
  operations_.push_back(std::move(operation));
  return *this;
}

std::size_t WriteBatch::ApproximateSize() const noexcept {
  std::size_t size = operations_.size() * sizeof(WriteOperation);
  for (const WriteOperation& operation : operations_) {
    size += operation.key.size();
    size += operation.value.size();
  }
  return size;
}

SequencePublisher::SequencePublisher(std::uint64_t initial_sequence) noexcept
    : next_sequence_(initial_sequence + 1U), last_published_(initial_sequence) {}

std::uint64_t SequencePublisher::Reserve(std::uint64_t count) noexcept {
  if (count == 0U) {
    return next_sequence_.load(std::memory_order_acquire);
  }
  return next_sequence_.fetch_add(count, std::memory_order_acq_rel);
}

bool SequencePublisher::Complete(std::uint64_t first_sequence,
                                 std::uint64_t count) noexcept {
  if (count == 0U) {
    return true;
  }
  if (first_sequence >
      std::numeric_limits<std::uint64_t>::max() - (count - 1U)) {
    return false;
  }
  const std::uint64_t last_sequence = first_sequence + count - 1U;

  std::unique_lock<std::mutex> lock(mutex_);
  const std::uint64_t published = last_published_.load(std::memory_order_relaxed);
  if (first_sequence <= published) {
    return false;
  }

  auto next = completed_.lower_bound(first_sequence);
  if (next != completed_.end() && next->first <= last_sequence) {
    return false;
  }
  if (next != completed_.begin()) {
    auto previous = std::prev(next);
    if (previous->second >= first_sequence) {
      return false;
    }
  }

  completed_.emplace(first_sequence, last_sequence);
  std::uint64_t contiguous_last = published;
  for (;;) {
    auto candidate = completed_.find(contiguous_last + 1U);
    if (candidate == completed_.end()) {
      break;
    }
    contiguous_last = candidate->second;
    completed_.erase(candidate);
  }
  last_published_.store(contiguous_last, std::memory_order_release);
  lock.unlock();
  published_cv_.notify_all();
  return true;
}

void SequencePublisher::WaitForPublished(std::uint64_t sequence) {
  std::unique_lock<std::mutex> lock(mutex_);
  published_cv_.wait(lock, [this, sequence] {
    return last_published_.load(std::memory_order_acquire) >= sequence;
  });
}

bool SequencePublisher::WaitForPublished(std::uint64_t sequence,
                                         std::chrono::milliseconds timeout) {
  std::unique_lock<std::mutex> lock(mutex_);
  return published_cv_.wait_for(lock, timeout, [this, sequence] {
    return last_published_.load(std::memory_order_acquire) >= sequence;
  });
}

namespace {

class ThreadPool {
 public:
  explicit ThreadPool(std::size_t thread_count) {
    const std::size_t count = thread_count == 0U ? 1U : thread_count;
    workers_.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
      workers_.emplace_back([this] { WorkerLoop(); });
    }
  }

  ~ThreadPool() { Shutdown(); }

  ThreadPool(const ThreadPool&) = delete;
  ThreadPool& operator=(const ThreadPool&) = delete;

  void Submit(std::function<void()> task) {
    if (!task) {
      return;
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (stopping_ && tasks_.empty()) {
        // Shutdown drains accepted work. Falling back to inline execution keeps
        // a late submission safe rather than silently dropping it.
        task();
        return;
      }
      tasks_.push_back(std::move(task));
    }
    work_cv_.notify_one();
  }

  void Shutdown() noexcept {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (stopping_) {
        return;
      }
      stopping_ = true;
    }
    work_cv_.notify_all();
    for (std::thread& worker : workers_) {
      if (worker.joinable()) {
        worker.join();
      }
    }
    workers_.clear();
  }

 private:
  void WorkerLoop() {
    for (;;) {
      std::function<void()> task;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        work_cv_.wait(lock, [this] { return stopping_ || !tasks_.empty(); });
        if (tasks_.empty()) {
          if (stopping_) {
            return;
          }
          continue;
        }
        task = std::move(tasks_.front());
        tasks_.pop_front();
      }
      try {
        task();
      } catch (...) {
        // Engine-owned tasks translate callback exceptions into Status values.
        // This final guard prevents a pathological callback from terminating a
        // worker and stalling a group forever.
      }
    }
  }

  std::mutex mutex_;
  std::condition_variable work_cv_;
  std::deque<std::function<void()>> tasks_;
  std::vector<std::thread> workers_;
  bool stopping_ = false;
};

Status InvokeMemTable(const MemTableWriter& writer, std::uint64_t first_sequence,
                      const WriteBatch& batch, const WriteOptions& options) {
  if (!writer) {
    return Status::Ok();
  }
  try {
    return writer(first_sequence, batch, options);
  } catch (const std::exception& exception) {
    return Status::MemTableError(exception.what());
  } catch (...) {
    return Status::MemTableError("unknown MemTable exception");
  }
}

}  // namespace

class WriteThread::Impl {
 public:
  Impl(WriteThreadOptions options, WalWriter wal_writer,
       MemTableWriter memtable_writer)
      : options_(std::move(options)),
        wal_writer_(std::move(wal_writer)),
        memtable_writer_(std::move(memtable_writer)),
        pool_(options_.memtable_threads) {}

  ~Impl() { Shutdown(); }

  WriteResult Write(WriteBatch&& batch, const WriteOptions& options) {
    if (shutting_down_.load(std::memory_order_acquire)) {
      WriteResult result;
      result.status = Status::Shutdown("WriteThread is shut down");
      return result;
    }

    Writer writer(std::move(batch), options);
    Enqueue(&writer);

    for (;;) {
      if (writer.done.load(std::memory_order_acquire)) {
        break;
      }

      if (writer.promoted.exchange(false, std::memory_order_acq_rel)) {
        bool expected = false;
        (void)leader_active_.compare_exchange_strong(
            expected, true, std::memory_order_acq_rel, std::memory_order_acquire);
        RunWalLeader();
        continue;
      }

      bool expected = false;
      if (leader_active_.compare_exchange_strong(
              expected, true, std::memory_order_acq_rel,
              std::memory_order_acquire)) {
        RunWalLeader();
        continue;
      }

      std::unique_lock<std::mutex> lock(election_mutex_);
      if (writer.done.load(std::memory_order_acquire) ||
          writer.promoted.load(std::memory_order_acquire) ||
          !leader_active_.load(std::memory_order_acquire)) {
        continue;
      }
      election_cv_.wait(lock, [this, &writer] {
        return writer.done.load(std::memory_order_acquire) ||
               writer.promoted.load(std::memory_order_acquire) ||
               !leader_active_.load(std::memory_order_acquire);
      });
    }

    WriteResult result;
    result.status = writer.status;
    result.first_sequence = writer.first_sequence;
    result.operation_count = writer.operation_count;
    return result;
  }

  const WriteThreadOptions& options() const noexcept { return options_; }
  bool pipelined() const noexcept { return options_.enable_pipelined_write; }

  SequencePublisher& publisher() noexcept { return publisher_; }
  const SequencePublisher& publisher() const noexcept { return publisher_; }

  WriteThreadStats Stats() const noexcept {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    return stats_;
  }

  void Shutdown() noexcept {
    const bool was_shutting_down =
        shutting_down_.exchange(true, std::memory_order_acq_rel);
    {
      std::lock_guard<std::mutex> lock(election_mutex_);
      leader_active_.store(false, std::memory_order_release);
    }
    election_cv_.notify_all();
    if (!was_shutting_down) {
      pool_.Shutdown();
    }
  }

 private:
  struct Writer {
    Writer(WriteBatch&& input_batch, const WriteOptions& input_options)
        : batch(std::move(input_batch)), options(input_options) {}

    WriteBatch batch;
    WriteOptions options;
    Status status;
    std::uint64_t first_sequence = 0;
    std::size_t operation_count = 0;
    std::atomic<bool> done{false};
    std::atomic<bool> promoted{false};
    Writer* stack_next = nullptr;
  };

  struct Group {
    std::uint64_t group_id = 0;
    std::vector<Writer*> members;
    std::size_t byte_size = 0;
    bool sync = false;
    bool disable_wal = false;
    bool no_slowdown = false;
    bool exclusive_memtable = false;
  };

  struct PendingBatch {
    Impl* owner = nullptr;
    Group group;
    std::uint64_t first_sequence = 0;
    std::uint64_t total_count = 0;
    std::atomic<std::size_t> remaining{0};
    std::atomic<bool> failed{false};
    std::mutex error_mutex;
    Status error;
  };

  void Enqueue(Writer* writer) {
    Writer* previous = ingress_head_.load(std::memory_order_acquire);
    do {
      writer->stack_next = previous;
    } while (!ingress_head_.compare_exchange_weak(
        previous, writer, std::memory_order_acq_rel,
        std::memory_order_acquire));
  }

  void DrainIngressLocked() {
    Writer* stack = ingress_head_.exchange(nullptr, std::memory_order_acq_rel);
    std::vector<Writer*> reverse_order;
    while (stack != nullptr) {
      Writer* next = stack->stack_next;
      stack->stack_next = nullptr;
      reverse_order.push_back(stack);
      stack = next;
    }
    for (auto iterator = reverse_order.rbegin(); iterator != reverse_order.rend();
         ++iterator) {
      ready_.push_back(*iterator);
    }
  }

  static bool AttributesCompatible(const Writer& leader,
                                   const Writer& candidate) {
    return leader.options.sync == candidate.options.sync &&
           leader.options.disable_wal == candidate.options.disable_wal &&
           leader.options.no_slowdown == candidate.options.no_slowdown &&
           candidate.options.exclusive_memtable == false;
  }

  Group BuildGroupLocked() {
    Group group;
    Writer* leader = ready_.front();
    group.group_id =
        next_group_id_.fetch_add(1, std::memory_order_acq_rel) + 1U;
    group.sync = leader->options.sync;
    group.disable_wal = leader->options.disable_wal;
    group.no_slowdown = leader->options.no_slowdown;
    group.exclusive_memtable = leader->options.exclusive_memtable;
    group.byte_size = leader->batch.ApproximateSize();
    group.members.push_back(leader);

    auto iterator = std::next(ready_.begin());
    if (!leader->options.exclusive_memtable) {
      while (iterator != ready_.end()) {
        Writer* candidate = *iterator;
        if (!AttributesCompatible(*leader, *candidate)) {
          break;
        }
        const std::size_t candidate_size = candidate->batch.ApproximateSize();
        const std::size_t limit = options_.max_write_batch_group_size;
        if (limit != 0U &&
            (group.byte_size > limit || candidate_size > limit - group.byte_size)) {
          break;
        }
        group.byte_size += candidate_size;
        group.members.push_back(candidate);
        ++iterator;
      }
    }
    ready_.erase(ready_.begin(), iterator);

    {
      std::lock_guard<std::mutex> lock(stats_mutex_);
      ++stats_.groups_formed;
      stats_.writer_batches +=
          static_cast<std::uint64_t>(group.members.size());
    }
    return group;
  }

  void DeactivateLeader() {
    {
      std::lock_guard<std::mutex> lock(election_mutex_);
      leader_active_.store(false, std::memory_order_release);
    }
    election_cv_.notify_all();
  }

  void RunWalLeader() {
    Group group;
    {
      std::lock_guard<std::mutex> lock(ingress_mutex_);
      DrainIngressLocked();
      if (ready_.empty()) {
        DeactivateLeader();
        return;
      }
      group = BuildGroupLocked();
    }
    ProcessGroup(group);
    HandoffWalLeadership();
  }

  void HandoffWalLeadership() {
    Writer* next = nullptr;
    {
      std::lock_guard<std::mutex> lock(ingress_mutex_);
      DrainIngressLocked();
      if (!ready_.empty()) {
        next = ready_.front();
      }
    }

    {
      std::lock_guard<std::mutex> lock(election_mutex_);
      if (next != nullptr) {
        // Keep leader_active_ true and transfer the baton. The promoted writer
        // starts the next WAL group immediately, while this group's MemTable
        // work proceeds independently.
        next->promoted.store(true, std::memory_order_release);
      } else {
        leader_active_.store(false, std::memory_order_release);
      }
    }
    election_cv_.notify_all();
  }

  Status WriteWal(const Group& group) {
    if (group.disable_wal) {
      return Status::Ok();
    }

    WalGroupView view;
    view.group_id = group.group_id;
    view.sync = group.sync;
    view.byte_size = group.byte_size;
    view.batches.reserve(group.members.size());
    view.options.reserve(group.members.size());
    for (const Writer* writer : group.members) {
      view.batches.push_back(&writer->batch);
      view.options.push_back(&writer->options);
    }

    {
      std::lock_guard<std::mutex> lock(stats_mutex_);
      ++stats_.wal_groups;
      if (group.sync) {
        ++stats_.wal_syncs;
      }
    }

    if (!wal_writer_) {
      return Status::Ok();
    }
    try {
      return wal_writer_(view);
    } catch (const std::exception& exception) {
      return Status::WalError(exception.what());
    } catch (...) {
      return Status::WalError("unknown WAL exception");
    }
  }

  void ObserveGroup(const Group& group, std::uint64_t first_sequence) {
    if (!options_.group_observer) {
      return;
    }
    WriteGroupInfo info;
    info.group_id = group.group_id;
    info.first_sequence = first_sequence;
    info.batch_count = group.members.size();
    info.byte_size = group.byte_size;
    info.sync = group.sync;
    info.disable_wal = group.disable_wal;
    info.no_slowdown = group.no_slowdown;
    info.exclusive_memtable = group.exclusive_memtable;
    info.batch_tags.reserve(group.members.size());
    for (const Writer* writer : group.members) {
      info.batch_tags.push_back(writer->batch.tag());
    }
    try {
      options_.group_observer(info);
    } catch (...) {
      // Metrics must never compromise commit progress.
    }
  }

  std::uint64_t TotalOperationCount(const Group& group) const {
    std::uint64_t total = 0;
    for (const Writer* writer : group.members) {
      total += static_cast<std::uint64_t>(writer->batch.Count());
    }
    return total;
  }

  void AssignSequences(const Group& group, std::uint64_t first_sequence) {
    std::uint64_t next = first_sequence;
    for (Writer* writer : group.members) {
      writer->first_sequence = next;
      writer->operation_count = writer->batch.Count();
      next += static_cast<std::uint64_t>(writer->batch.Count());
    }
  }

  void ProcessGroup(Group& group) {
    const Status wal_status = WriteWal(group);
    if (!wal_status.ok()) {
      {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        ++stats_.wal_failures;
      }
      // A failed WAL group has not reserved any sequence range and must not
      // touch the MemTable. Every member receives the exact same Status.
      FinishGroup(group, wal_status);
      return;
    }

    const std::uint64_t total_count = TotalOperationCount(group);
    const std::uint64_t first_sequence =
        total_count == 0U ? publisher_.NextSequence() : publisher_.Reserve(total_count);
    AssignSequences(group, first_sequence);
    ObserveGroup(group, first_sequence);

    if (options_.enable_pipelined_write) {
      DispatchMemTable(group, first_sequence, total_count);
      return;
    }

    Status failure;
    for (Writer* writer : group.members) {
      const Status status =
          InvokeMemTable(memtable_writer_, writer->first_sequence, writer->batch,
                         writer->options);
      if (!status.ok()) {
        failure = status;
        break;
      }
    }

    if (!failure.ok()) {
      {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        ++stats_.memtable_failures;
      }
      FinishGroup(group, failure);
      return;
    }

    if (total_count != 0U) {
      (void)publisher_.Complete(first_sequence, total_count);
    }
    {
      std::lock_guard<std::mutex> lock(stats_mutex_);
      ++stats_.published_groups;
    }
    FinishGroup(group, Status::Ok());
  }

  void DispatchMemTable(const Group& group, std::uint64_t first_sequence,
                        std::uint64_t total_count) {
    auto pending = std::make_shared<PendingBatch>();
    pending->owner = this;
    pending->group = group;
    pending->first_sequence = first_sequence;
    pending->total_count = total_count;
    pending->remaining.store(group.members.size(), std::memory_order_release);

    const bool parallel =
        options_.parallel_memtable_writes && group.members.size() > 1U;
    if (parallel) {
      for (Writer* writer : group.members) {
        pool_.Submit([pending, writer] {
          pending->owner->ApplyOneMember(pending.get(), writer);
        });
      }
    } else {
      pool_.Submit([pending] {
        for (Writer* writer : pending->group.members) {
          pending->owner->ApplyOneMember(pending.get(), writer);
        }
      });
    }
  }

  void ApplyOneMember(PendingBatch* pending, Writer* writer) {
    const Status status = InvokeMemTable(
        memtable_writer_, writer->first_sequence, writer->batch, writer->options);
    if (!status.ok()) {
      bool expected = false;
      if (pending->failed.compare_exchange_strong(
              expected, true, std::memory_order_acq_rel,
              std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(pending->error_mutex);
        pending->error = status;
      }
    }

    const std::size_t remaining =
        pending->remaining.fetch_sub(1, std::memory_order_acq_rel) - 1U;
    if (remaining != 0U) {
      return;
    }

    if (pending->failed.load(std::memory_order_acquire)) {
      Status error;
      {
        std::lock_guard<std::mutex> lock(pending->error_mutex);
        error = pending->error;
      }
      {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        ++stats_.memtable_failures;
      }
      // The group is not published. Reserved sequences remain invisible; a
      // MemTable failure is treated as fatal to the contiguous stream.
      FinishGroup(pending->group, error);
      return;
    }

    if (pending->total_count != 0U) {
      (void)publisher_.Complete(pending->first_sequence, pending->total_count);
    }
    {
      std::lock_guard<std::mutex> lock(stats_mutex_);
      ++stats_.published_groups;
    }
    FinishGroup(pending->group, Status::Ok());
  }

  void FinishGroup(const Group& group, const Status& status) {
    const bool success = status.ok();
    {
      std::lock_guard<std::mutex> lock(election_mutex_);
      for (Writer* writer : group.members) {
        writer->status = status;
        if (!success) {
          writer->first_sequence = 0U;
          writer->operation_count = 0U;
        }
        writer->done.store(true, std::memory_order_release);
      }
    }
    election_cv_.notify_all();
  }

  WriteThreadOptions options_;
  WalWriter wal_writer_;
  MemTableWriter memtable_writer_;
  SequencePublisher publisher_;
  ThreadPool pool_;

  std::atomic<Writer*> ingress_head_{nullptr};
  std::mutex ingress_mutex_;
  std::deque<Writer*> ready_;

  std::atomic<bool> leader_active_{false};
  std::mutex election_mutex_;
  std::condition_variable election_cv_;

  std::atomic<bool> shutting_down_{false};
  std::atomic<std::uint64_t> next_group_id_{0};

  mutable std::mutex stats_mutex_;
  WriteThreadStats stats_;
};

WriteThread::WriteThread(WriteThreadOptions options, WalWriter wal_writer,
                         MemTableWriter memtable_writer)
    : impl_(std::make_unique<Impl>(
          std::move(options), std::move(wal_writer), std::move(memtable_writer))) {}

WriteThread::~WriteThread() = default;

WriteResult WriteThread::Write(const WriteBatch& batch,
                               const WriteOptions& options) {
  return impl_->Write(WriteBatch(batch), options);
}

WriteResult WriteThread::Write(WriteBatch&& batch,
                               const WriteOptions& options) {
  return impl_->Write(std::move(batch), options);
}

const WriteThreadOptions& WriteThread::options() const noexcept {
  return impl_->options();
}

bool WriteThread::pipelined_write() const noexcept { return impl_->pipelined(); }

SequencePublisher& WriteThread::sequence_publisher() noexcept {
  return impl_->publisher();
}

const SequencePublisher& WriteThread::sequence_publisher() const noexcept {
  return impl_->publisher();
}

std::uint64_t WriteThread::LastPublishedSequence() const noexcept {
  return impl_->publisher().LastPublishedSequence();
}

WriteThreadStats WriteThread::stats() const noexcept { return impl_->Stats(); }

void WriteThread::Shutdown() noexcept { impl_->Shutdown(); }

}  // namespace write_thread
