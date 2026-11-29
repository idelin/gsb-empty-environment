#include "write_thread.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using write_thread::Status;
using write_thread::StatusCode;
using write_thread::WriteBatch;
using write_thread::WriteGroupInfo;
using write_thread::WriteOperationType;
using write_thread::WriteOptions;
using write_thread::WriteResult;
using write_thread::WriteThread;
using write_thread::WriteThreadOptions;

[[noreturn]] void Fail(const std::string& message) {
  throw std::runtime_error(message);
}

void Expect(bool condition, const std::string& message) {
  if (!condition) {
    Fail(message);
  }
}

struct VersionRecord {
  std::uint64_t sequence = 0;
  std::string key;
  std::string value;
  std::uint64_t tag = 0;
  std::size_t operation_index = 0;
};

class VersionedStore {
 public:
  Status Apply(std::uint64_t first_sequence, const WriteBatch& batch,
               const WriteOptions& options) {
    if (batch.empty()) {
      return Status::Ok();
    }
    if (first_sequence == 0U) {
      return Status::MemTableError("non-empty batch has no sequence");
    }

    // Deliberately delay selected batches so later groups can finish first.
    // SequencePublisher must bridge that completion gap without exposing it.
    if ((batch.tag() % 23U) == 0U) {
      std::this_thread::sleep_for(std::chrono::milliseconds(3));
    } else if ((batch.tag() % 31U) == 0U) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (options.no_slowdown && (batch.tag() % 41U) == 0U) {
      std::this_thread::yield();
    }

    std::lock_guard<std::mutex> lock(mutex_);
    for (std::size_t index = 0; index < batch.operations().size(); ++index) {
      const write_thread::WriteOperation& operation =
          batch.operations()[index];
      if (operation.type == WriteOperationType::kDelete) {
        return Status::MemTableError("stress store does not implement deletes");
      }
      VersionRecord record;
      record.sequence = first_sequence + static_cast<std::uint64_t>(index);
      record.key = operation.key;
      record.value = operation.value;
      record.tag = batch.tag();
      record.operation_index = index;
      records_.push_back(std::move(record));
    }
    return Status::Ok();
  }

  bool empty() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return records_.empty();
  }

  std::size_t size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return records_.size();
  }

  // A snapshot is valid when every sequence in [1, snapshot] is present
  // exactly once and no batch is only partially visible.
  void ValidateSnapshot(std::uint64_t snapshot) const {
    if (snapshot == 0U) {
      return;
    }
    std::vector<VersionRecord> records;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      records = records_;
    }

    std::vector<std::uint8_t> seen(static_cast<std::size_t>(snapshot) + 1U, 0U);
    std::map<std::uint64_t, std::vector<std::uint8_t>> per_tag;
    for (const VersionRecord& record : records) {
      if (record.sequence > snapshot) {
        continue;
      }
      if (record.sequence == 0U || record.sequence > snapshot) {
        Fail("snapshot contains an out-of-range sequence");
      }
      const std::size_t index = static_cast<std::size_t>(record.sequence);
      if (seen[index] != 0U) {
        Fail("snapshot contains a duplicate sequence");
      }
      seen[index] = 1U;

      std::vector<std::uint8_t>& operations = per_tag[record.tag];
      if (operations.size() <= record.operation_index) {
        operations.resize(record.operation_index + 1U, 0U);
      }
      operations[record.operation_index] = 1U;
    }

    for (std::size_t index = 1U; index <= static_cast<std::size_t>(snapshot);
         ++index) {
      if (seen[index] == 0U) {
        Fail("snapshot observed a hole at sequence " + std::to_string(index));
      }
    }
    for (const auto& entry : per_tag) {
      for (std::uint8_t present : entry.second) {
        if (present == 0U) {
          Fail("snapshot observed a torn batch at tag " +
               std::to_string(entry.first));
        }
      }
    }
  }

  std::uint64_t MinimumSequence() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::uint64_t minimum = 0U;
    for (const VersionRecord& record : records_) {
      if (minimum == 0U || record.sequence < minimum) {
        minimum = record.sequence;
      }
    }
    return minimum;
  }

 private:
  mutable std::mutex mutex_;
  std::vector<VersionRecord> records_;
};

struct OptionMap {
  std::mutex mutex;
  std::map<std::uint64_t, WriteOptions> values;
  std::atomic<std::uint64_t> failures{0};

  void Add(std::uint64_t tag, const WriteOptions& options) {
    std::lock_guard<std::mutex> lock(mutex);
    values.emplace(tag, options);
  }

  WriteOptions Find(std::uint64_t tag) {
    std::lock_guard<std::mutex> lock(mutex);
    const auto iterator = values.find(tag);
    if (iterator == values.end()) {
      ++failures;
      return WriteOptions();
    }
    return iterator->second;
  }
};

void CheckObservedGroup(const WriteGroupInfo& info, OptionMap* options,
                        std::size_t group_size_limit,
                        std::atomic<std::uint64_t>* failures) {
  if (info.batch_count == 0U) {
    ++(*failures);
    return;
  }
  if (info.batch_count > 1U && info.exclusive_memtable) {
    ++(*failures);
  }
  if (info.batch_count > 1U && group_size_limit != 0U &&
      info.byte_size > group_size_limit) {
    ++(*failures);
  }

  const WriteOptions leader_options = options->Find(info.batch_tags.front());
  if (leader_options.sync != info.sync ||
      leader_options.disable_wal != info.disable_wal ||
      leader_options.no_slowdown != info.no_slowdown ||
      leader_options.exclusive_memtable != info.exclusive_memtable) {
    ++(*failures);
  }
  for (std::uint64_t tag : info.batch_tags) {
    const WriteOptions member_options = options->Find(tag);
    if (member_options != leader_options) {
      ++(*failures);
    }
  }
}

struct StressCounters {
  std::atomic<std::uint64_t> failures{0};
  std::atomic<std::uint64_t> writes{0};
  std::atomic<std::uint64_t> wal_syncs{0};
  std::atomic<std::uint64_t> wal_groups{0};
  std::atomic<std::uint64_t> group_check_failures{0};
};

void RunConcurrentStress(bool pipelined, std::size_t writer_count,
                         std::size_t writes_per_writer,
                         std::size_t reader_count) {
  constexpr std::size_t kOperationsPerBatch = 2U;
  constexpr std::size_t kGroupSizeLimit = 768U;

  VersionedStore store;
  OptionMap option_map;
  StressCounters counters;
  std::atomic<std::uint64_t> next_tag{1U};
  std::atomic<bool> start{false};
  std::atomic<bool> stop_readers{false};

  WriteThreadOptions thread_options;
  thread_options.enable_pipelined_write = pipelined;
  thread_options.parallel_memtable_writes = true;
  thread_options.memtable_threads = 6U;
  thread_options.max_write_batch_group_size = kGroupSizeLimit;
  thread_options.group_observer = [&option_map, &counters](const WriteGroupInfo& info) {
    CheckObservedGroup(info, &option_map, kGroupSizeLimit,
                       &counters.group_check_failures);
  };

  WriteThread engine(
      thread_options,
      [&counters](const write_thread::WalGroupView& view) {
        ++counters.wal_groups;
        if (view.sync) {
          ++counters.wal_syncs;
        }
        if (view.batches.empty()) {
          ++counters.failures;
          return Status::WalError("empty WAL group");
        }
        for (const WriteOptions* options : view.options) {
          if (options->disable_wal || options->sync != view.sync) {
            ++counters.failures;
            return Status::WalError("mixed WAL group");
          }
        }
        if (view.sync) {
          std::this_thread::sleep_for(std::chrono::microseconds(80));
        }
        return Status::Ok();
      },
      [&store](std::uint64_t first_sequence, const WriteBatch& batch,
               const WriteOptions& options) {
        return store.Apply(first_sequence, batch, options);
      });

  std::vector<std::thread> writer_threads;
  writer_threads.reserve(writer_count);
  for (std::size_t writer_index = 0; writer_index < writer_count;
       ++writer_index) {
    writer_threads.emplace_back([&, writer_index] {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }

      for (std::size_t write_index = 0; write_index < writes_per_writer;
           ++write_index) {
        const std::uint64_t tag =
            next_tag.fetch_add(1U, std::memory_order_acq_rel);
        WriteBatch batch(tag);
        const std::string key_prefix =
            "key-" + std::to_string(writer_index) + "-" + std::to_string(tag);
        const std::string payload =
            "payload-payload-payload-payload-" + std::to_string(tag);
        batch.Put(key_prefix + "-0", payload + "-0");
        batch.Put(key_prefix + "-1", payload + "-1");

        WriteOptions options;
        options.sync = ((tag % 9U) == 0U);
        options.disable_wal = ((tag % 7U) == 0U);
        options.no_slowdown = ((tag % 11U) == 0U);
        options.exclusive_memtable = ((tag % 37U) == 0U);
        option_map.Add(tag, options);

        const WriteResult result = engine.Write(batch, options);
        if (!result.ok() || result.operation_count != kOperationsPerBatch ||
            result.first_sequence == 0U) {
          ++counters.failures;
          continue;
        }
        ++counters.writes;
      }
    });
  }

  std::vector<std::thread> reader_threads;
  reader_threads.reserve(reader_count);
  for (std::size_t reader_index = 0; reader_index < reader_count;
       ++reader_index) {
    reader_threads.emplace_back([&] {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      std::uint64_t previous_snapshot = 0U;
      while (!stop_readers.load(std::memory_order_acquire)) {
        const std::uint64_t snapshot = engine.LastPublishedSequence();
        if (snapshot < previous_snapshot) {
          ++counters.failures;
          break;
        }
        previous_snapshot = snapshot;
        if (snapshot != 0U) {
          try {
            store.ValidateSnapshot(snapshot);
          } catch (const std::exception&) {
            ++counters.failures;
            break;
          }
        }
        std::this_thread::yield();
      }
    });
  }

  start.store(true, std::memory_order_release);
  for (std::thread& writer : writer_threads) {
    writer.join();
  }
  stop_readers.store(true, std::memory_order_release);
  for (std::thread& reader : reader_threads) {
    reader.join();
  }

  const std::uint64_t expected_operations =
      static_cast<std::uint64_t>(writer_count) *
      static_cast<std::uint64_t>(writes_per_writer) *
      static_cast<std::uint64_t>(kOperationsPerBatch);
  engine.sequence_publisher().WaitForPublished(expected_operations);

  Expect(counters.failures.load() == 0U, "stress writer or WAL failure");
  Expect(counters.group_check_failures.load() == 0U,
         "group compatibility or byte-limit violation");
  Expect(counters.writes.load() ==
             static_cast<std::uint64_t>(writer_count) *
                 static_cast<std::uint64_t>(writes_per_writer),
         "not all writes completed");
  Expect(engine.LastPublishedSequence() == expected_operations,
         "published sequence does not cover the entire stress run");
  Expect(engine.sequence_publisher().NextSequence() == expected_operations + 1U,
         "sequence allocator contains a gap");
  Expect(store.size() == static_cast<std::size_t>(expected_operations),
         "MemTable record count mismatch");
  Expect(store.MinimumSequence() == 1U, "first sequence is not 1");
  store.ValidateSnapshot(expected_operations);

  const write_thread::WriteThreadStats stats = engine.stats();
  Expect(stats.groups_formed >= 1U, "no groups formed");
  Expect(stats.writer_batches ==
             static_cast<std::uint64_t>(writer_count) *
                 static_cast<std::uint64_t>(writes_per_writer),
         "writer batch accounting mismatch");
  Expect(stats.wal_failures == 0U, "unexpected WAL failure");
  Expect(stats.memtable_failures == 0U, "unexpected MemTable failure");

  std::cout << (pipelined ? "pipelined" : "standard")
            << " stress: groups=" << stats.groups_formed
            << ", wal_groups=" << stats.wal_groups
            << ", syncs=" << stats.wal_syncs
            << ", published=" << expected_operations << "\n";
}

void TestSequencePublisherOutOfOrder() {
  write_thread::SequencePublisher publisher;
  const std::uint64_t first = publisher.Reserve(2U);
  const std::uint64_t second = publisher.Reserve(2U);
  const std::uint64_t third = publisher.Reserve(1U);
  Expect(first == 1U && second == 3U && third == 5U,
         "SequencePublisher reservation order is wrong");

  Expect(publisher.Complete(3U, 2U), "out-of-order completion was rejected");
  Expect(publisher.LastPublishedSequence() == 0U,
         "out-of-order completion advanced visibility");
  Expect(publisher.Complete(1U, 2U), "first completion was rejected");
  Expect(publisher.LastPublishedSequence() == 4U,
         "contiguous prefix did not advance to 4");
  Expect(publisher.Complete(5U, 1U), "bridging completion was rejected");
  Expect(publisher.LastPublishedSequence() == 5U,
         "final completion did not publish all ranges");
  Expect(!publisher.Complete(5U, 1U), "duplicate completion was accepted");
  Expect(publisher.WaitForPublished(5U, std::chrono::milliseconds(10)),
         "WaitForPublished timed out");
}

void TestOversizedBatchFormsSingletonGroup() {
  constexpr std::size_t kLimit = 64U;
  std::atomic<std::uint64_t> oversized_groups{0U};
  std::atomic<std::uint64_t> checks{0U};
  std::atomic<std::uint64_t> failures{0U};
  std::atomic<bool> start{false};

  WriteThreadOptions options;
  options.max_write_batch_group_size = kLimit;
  options.enable_pipelined_write = true;
  options.parallel_memtable_writes = true;
  options.memtable_threads = 4U;
  options.group_observer = [&](const WriteGroupInfo& info) {
    ++checks;
    if (info.byte_size > kLimit && info.batch_count != 1U) {
      ++failures;
    }
    if (info.byte_size > kLimit) {
      ++oversized_groups;
    }
  };

  WriteThread engine(options, [](const write_thread::WalGroupView&) {
    return Status::Ok();
  });

  constexpr std::size_t kWriterCount = 12U;
  std::vector<std::thread> threads;
  threads.reserve(kWriterCount);
  for (std::size_t index = 0; index < kWriterCount; ++index) {
    threads.emplace_back([&, index] {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      WriteBatch batch(static_cast<std::uint64_t>(index) + 1U);
      batch.Put("key", std::string(256U, 'x'));
      const WriteOptions write_options;
      const WriteResult result = engine.Write(batch, write_options);
      if (!result.ok()) {
        ++failures;
      }
    });
  }
  start.store(true, std::memory_order_release);
  for (std::thread& thread : threads) {
    thread.join();
  }
  engine.sequence_publisher().WaitForPublished(kWriterCount);
  Expect(failures.load() == 0U, "oversized batch failed");
  Expect(checks.load() == kWriterCount,
         "oversized batch was grouped with another writer");
  Expect(oversized_groups.load() == kWriterCount,
         "oversized group accounting mismatch");
}

void TestWalFailureRollsBackWholeGroups() {
  VersionedStore store;
  std::atomic<bool> fail_wal{true};
  std::atomic<std::uint64_t> failure_calls{0U};
  std::atomic<std::uint64_t> failed_group_writers{0U};
  std::atomic<bool> start{false};
  constexpr std::size_t kThreads = 24U;

  WriteThreadOptions options;
  options.enable_pipelined_write = true;
  options.parallel_memtable_writes = true;
  options.memtable_threads = 6U;
  options.max_write_batch_group_size = 4096U;

  WriteThread engine(
      options,
      [&fail_wal, &failure_calls,
       &failed_group_writers](const write_thread::WalGroupView& view) {
        if (fail_wal.load(std::memory_order_acquire)) {
          ++failure_calls;
          failed_group_writers.fetch_add(
              static_cast<std::uint64_t>(view.batches.size()),
              std::memory_order_acq_rel);
          return Status::WalError("injected WAL failure");
        }
        return Status::Ok();
      },
      [&store](std::uint64_t first_sequence, const WriteBatch& batch,
               const WriteOptions& write_options) {
        return store.Apply(first_sequence, batch, write_options);
      });

  std::mutex results_mutex;
  std::vector<WriteResult> failed_results;
  failed_results.reserve(kThreads);
  std::vector<std::thread> threads;
  threads.reserve(kThreads);
  for (std::size_t index = 0; index < kThreads; ++index) {
    threads.emplace_back([&, index] {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      WriteBatch batch(static_cast<std::uint64_t>(index) + 1U);
      batch.Put("failed-" + std::to_string(index), "value");
      WriteOptions write_options;
      write_options.sync = (index % 2U) == 0U;
      write_options.no_slowdown = (index % 3U) == 0U;
      write_options.exclusive_memtable = (index % 5U) == 0U;
      const WriteResult result = engine.Write(batch, write_options);
      std::lock_guard<std::mutex> lock(results_mutex);
      failed_results.push_back(result);
    });
  }
  start.store(true, std::memory_order_release);
  for (std::thread& thread : threads) {
    thread.join();
  }

  Expect(failed_results.size() == kThreads, "missing failed results");
  for (const WriteResult& result : failed_results) {
    Expect(!result.ok(), "WAL-injected write unexpectedly succeeded");
    Expect(result.status.code() == StatusCode::kWalError,
           "WAL failure code was not propagated exactly");
    Expect(result.status.message() == "injected WAL failure",
           "WAL failure message was not propagated exactly");
    Expect(result.first_sequence == 0U && result.operation_count == 0U,
           "failed write exposed a sequence");
  }
  Expect(failure_calls.load() >= 1U, "WAL failure was never injected");
  Expect(failed_group_writers.load() == kThreads,
         "not every failed Write Group member received the rollback");
  Expect(engine.LastPublishedSequence() == 0U,
         "failed WAL group advanced the publisher");
  Expect(engine.sequence_publisher().NextSequence() == 1U,
         "failed WAL group consumed sequence numbers");
  Expect(store.empty(), "failed WAL group reached the MemTable");

  fail_wal.store(false, std::memory_order_release);
  start.store(false, std::memory_order_release);
  std::vector<WriteResult> successful_results;
  successful_results.reserve(kThreads);
  threads.clear();
  for (std::size_t index = 0; index < kThreads; ++index) {
    threads.emplace_back([&, index] {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      WriteBatch batch(1000U + static_cast<std::uint64_t>(index));
      batch.Put("ok-" + std::to_string(index) + "-0", "value-0");
      batch.Put("ok-" + std::to_string(index) + "-1", "value-1");
      const WriteResult result = engine.Write(batch);
      std::lock_guard<std::mutex> lock(results_mutex);
      successful_results.push_back(result);
    });
  }
  start.store(true, std::memory_order_release);
  for (std::thread& thread : threads) {
    thread.join();
  }

  constexpr std::uint64_t kSuccessfulOperations = kThreads * 2U;
  engine.sequence_publisher().WaitForPublished(kSuccessfulOperations);
  Expect(successful_results.size() == kThreads,
         "missing successful results");
  std::vector<std::uint64_t> first_sequences;
  first_sequences.reserve(kThreads);
  for (const WriteResult& result : successful_results) {
    Expect(result.ok(), "write after WAL recovery failed");
    Expect(result.operation_count == 2U,
           "successful write has the wrong operation count");
    first_sequences.push_back(result.first_sequence);
  }
  std::sort(first_sequences.begin(), first_sequences.end());
  for (std::size_t index = 0; index < first_sequences.size(); ++index) {
    const std::uint64_t expected =
        1U + static_cast<std::uint64_t>(index) * 2U;
    Expect(first_sequences[index] == expected,
           "sequence stream did not restart without a hole after WAL failure");
  }
  Expect(engine.LastPublishedSequence() == kSuccessfulOperations,
         "recovered publisher did not publish the full sequence range");
  Expect(store.MinimumSequence() == 1U,
         "recovered MemTable did not begin at sequence 1");
  store.ValidateSnapshot(kSuccessfulOperations);
}

void TestPipelineHandoffAndOrderedPublication() {
  std::atomic<bool> slow_memtable_started{false};
  std::atomic<bool> release_slow_memtable{false};
  std::atomic<bool> second_wal_seen{false};
  std::atomic<bool> first_done{false};
  std::atomic<bool> second_done{false};
  WriteResult first_result;
  WriteResult second_result;

  WriteThreadOptions options;
  options.enable_pipelined_write = true;
  options.parallel_memtable_writes = true;
  options.memtable_threads = 4U;

  WriteThread engine(
      options,
      [&second_wal_seen](const write_thread::WalGroupView& view) {
        for (const WriteBatch* batch : view.batches) {
          if (batch->tag() == 2U) {
            second_wal_seen.store(true, std::memory_order_release);
          }
        }
        return Status::Ok();
      },
      [&slow_memtable_started, &release_slow_memtable](
          std::uint64_t, const WriteBatch& batch, const WriteOptions&) {
        if (batch.tag() == 1U) {
          slow_memtable_started.store(true, std::memory_order_release);
          while (!release_slow_memtable.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
          }
        }
        return Status::Ok();
      });

  WriteBatch first_batch(1U);
  first_batch.Put("slow-0", "value");
  first_batch.Put("slow-1", "value");
  std::thread first_writer([&] {
    first_result = engine.Write(first_batch);
    first_done.store(true, std::memory_order_release);
  });

  const auto start_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (!slow_memtable_started.load(std::memory_order_acquire) &&
         std::chrono::steady_clock::now() < start_deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  Expect(slow_memtable_started.load(std::memory_order_acquire),
         "first pipeline group never reached the MemTable");

  WriteBatch second_batch(2U);
  second_batch.Put("fast-0", "value");
  second_batch.Put("fast-1", "value");
  std::thread second_writer([&] {
    second_result = engine.Write(second_batch);
    second_done.store(true, std::memory_order_release);
  });

  const auto second_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (!second_done.load(std::memory_order_acquire) &&
         std::chrono::steady_clock::now() < second_deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  const bool second_finished_before_release =
      second_done.load(std::memory_order_acquire);
  const bool wal_overlapped =
      second_wal_seen.load(std::memory_order_acquire);
  const std::uint64_t published_before_release =
      engine.LastPublishedSequence();

  release_slow_memtable.store(true, std::memory_order_release);
  first_writer.join();
  second_writer.join();

  Expect(wal_overlapped,
         "second WAL group did not start while first MemTable was pending");
  Expect(second_finished_before_release,
         "second group could not finish while the first group was uncommitted");
  Expect(published_before_release == 0U,
         "publisher exposed the later group before the earlier sequence range");
  Expect(first_done.load(std::memory_order_acquire) &&
             second_done.load(std::memory_order_acquire),
         "pipeline writers did not complete");
  Expect(first_result.ok() && second_result.ok(), "pipeline write failed");
  Expect(first_result.first_sequence == 1U &&
             second_result.first_sequence == 3U,
         "pipeline sequence assignment order is wrong");
  engine.sequence_publisher().WaitForPublished(4U);
  Expect(engine.LastPublishedSequence() == 4U,
         "ordered publication did not advance after the slow group finished");
  Expect(engine.sequence_publisher().NextSequence() == 5U,
         "pipeline sequence allocator has a gap");
}

void TestInvalidAndShutdownStatus() {
  WriteThread engine;
  engine.Shutdown();
  WriteBatch batch(1U);
  batch.Put("key", "value");
  const WriteResult result = engine.Write(batch);
  Expect(!result.ok(), "write after shutdown succeeded");
  Expect(result.status.code() == StatusCode::kShutdown,
         "write after shutdown returned the wrong status");
}

}  // namespace

int main() {
  try {
    TestSequencePublisherOutOfOrder();
    TestOversizedBatchFormsSingletonGroup();
    TestWalFailureRollsBackWholeGroups();
    TestPipelineHandoffAndOrderedPublication();
    TestInvalidAndShutdownStatus();
    RunConcurrentStress(false, 20U, 70U, 4U);
    RunConcurrentStress(true, 20U, 70U, 4U);
    std::cout << "all write_thread tests passed\n";
    return 0;
  } catch (const std::exception& exception) {
    std::cerr << "write_thread test failure: " << exception.what() << "\n";
    return 1;
  }
}
