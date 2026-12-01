#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "test_framework.h"
#include "wiscdb/kv_store.h"

namespace {

std::uint64_t ParseGeneration(std::string_view value) {
  const std::size_t first = value.find(':');
  if (first == std::string_view::npos) {
    return std::numeric_limits<std::uint64_t>::max();
  }
  const std::size_t second = value.find(':', first + 1U);
  if (second == std::string_view::npos) {
    return std::numeric_limits<std::uint64_t>::max();
  }
  std::uint64_t generation = 0U;
  for (std::size_t i = first + 1U; i < second; ++i) {
    const char digit = value[i];
    if (digit < '0' || digit > '9') {
      return std::numeric_limits<std::uint64_t>::max();
    }
    generation = generation * 10U +
                 static_cast<std::uint64_t>(digit - static_cast<char>('0'));
  }
  return generation;
}

std::string ConcurrentValue(std::string_view key, std::uint64_t generation,
                            std::size_t size) {
  std::string value(key);
  value.push_back(':');
  value += std::to_string(generation);
  value.push_back(':');
  while (value.size() < size) {
    value.push_back(static_cast<char>('A' + (generation % 26U)));
  }
  return value;
}

}  // namespace

TEST_CASE(ConcurrentReadersNeverObserveOldGeneration) {
  test::TempDir directory;
  wiscdb::StoreOptions options;
  options.inline_threshold = 64U;
  options.segment_bytes = 16U * 1024U;
  options.gc_min_dirty_percent = 10U;
  options.gc_max_segments_per_run = 8U;

  constexpr std::uint64_t kKeyCount = 96U;
  constexpr std::uint64_t kGenerations = 36U;
  constexpr std::uint64_t kWriterCount = 4U;
  constexpr std::uint64_t kReaderCount = 3U;

  wiscdb::KVStore store(directory.string(), options);
  TEST_REQUIRE(store.Open().ok());
  for (std::uint64_t i = 0U; i < kKeyCount; ++i) {
    const std::string key = "key-" + std::to_string(i);
    TEST_REQUIRE(store.Put(key, ConcurrentValue(key, 0U, 320U)).ok());
  }

  std::atomic<bool> stop{false};
  std::atomic<std::uint64_t> errors{0U};
  std::vector<std::string> final_values(kKeyCount);
  for (std::uint64_t i = 0U; i < kKeyCount; ++i) {
    final_values[i] =
        ConcurrentValue("key-" + std::to_string(i), 0U, 320U);
  }

  std::vector<std::thread> threads;
  for (std::uint64_t writer = 0U; writer < kWriterCount; ++writer) {
    threads.emplace_back([&, writer]() {
      for (std::uint64_t generation = 1U; generation <= kGenerations;
           ++generation) {
        for (std::uint64_t i = writer; i < kKeyCount; i += kWriterCount) {
          const std::string key = "key-" + std::to_string(i);
          const std::string value =
              ConcurrentValue(key, generation, 320U);
          const wiscdb::Status status = store.Put(key, value);
          if (!status.ok()) {
            ++errors;
            return;
          }
          final_values[i] = value;
        }
      }
    });
  }

  for (std::uint64_t reader = 0U; reader < kReaderCount; ++reader) {
    threads.emplace_back([&, reader]() {
      std::vector<std::uint64_t> max_seen(kKeyCount, 0U);
      std::uint64_t cursor = reader * 17U;
      while (!stop.load(std::memory_order_acquire)) {
        cursor = (cursor * 1103515245U + 12345U) % kKeyCount;
        const std::string key = "key-" + std::to_string(cursor);
        std::string value;
        const wiscdb::Status status = store.Get(key, &value);
        if (!status.ok()) {
          ++errors;
          continue;
        }
        const std::uint64_t generation = ParseGeneration(value);
        if (generation == std::numeric_limits<std::uint64_t>::max() ||
            generation < max_seen[cursor]) {
          ++errors;
        } else {
          max_seen[cursor] = generation;
        }
      }
    });
  }

  std::thread gc_thread([&]() {
    while (!stop.load(std::memory_order_acquire)) {
      (void)store.RunGC(false);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  });

  for (std::uint64_t i = 0U; i < kWriterCount; ++i) {
    threads[i].join();
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  stop.store(true, std::memory_order_release);
  for (std::uint64_t i = kWriterCount; i < threads.size(); ++i) {
    threads[i].join();
  }
  gc_thread.join();
  TEST_REQUIRE_EQ(errors.load(), std::uint64_t{0U});

  for (std::uint64_t round = 0U; round < 3U; ++round) {
    (void)store.RunGC(true);
  }
  for (std::uint64_t i = 0U; i < kKeyCount; ++i) {
    std::string value;
    TEST_REQUIRE(store.Get("key-" + std::to_string(i), &value).ok());
    TEST_REQUIRE_EQ(value, final_values[i]);
  }
}

TEST_CASE(ActiveSnapshotsStayReadableDuringGcAndWrites) {
  test::TempDir directory;
  wiscdb::StoreOptions options;
  options.inline_threshold = 32U;
  options.segment_bytes = 4096U;
  options.gc_min_dirty_percent = 5U;
  options.gc_max_segments_per_run = 16U;

  constexpr std::uint64_t kKeyCount = 24U;
  constexpr std::uint64_t kGenerations = 30U;

  wiscdb::KVStore store(directory.string(), options);
  TEST_REQUIRE(store.Open().ok());
  for (std::uint64_t i = 0U; i < kKeyCount; ++i) {
    const std::string key = "snap-" + std::to_string(i);
    TEST_REQUIRE(store.Put(key, ConcurrentValue(key, 0U, 280U)).ok());
  }

  std::atomic<bool> stop{false};
  std::atomic<std::uint64_t> errors{0U};

  std::thread writer([&]() {
    for (std::uint64_t generation = 1U; generation <= kGenerations;
         ++generation) {
      for (std::uint64_t i = 0U; i < kKeyCount; ++i) {
        const std::string key = "snap-" + std::to_string(i);
        if (!store.Put(key, ConcurrentValue(key, generation, 280U)).ok()) {
          ++errors;
          return;
        }
      }
    }
  });

  std::vector<std::thread> gc_threads;
  for (std::uint64_t i = 0U; i < 2U; ++i) {
    gc_threads.emplace_back([&]() {
      while (!stop.load(std::memory_order_acquire)) {
        (void)store.RunGC(true);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    });
  }

  std::thread snapshot_reader([&]() {
    for (std::uint64_t round = 0U; round < 20U; ++round) {
      const auto snapshot = store.CreateSnapshot();
      if (!snapshot) {
        ++errors;
        return;
      }
      std::vector<std::string> captured;
      captured.reserve(kKeyCount);
      for (std::uint64_t i = 0U; i < kKeyCount; ++i) {
        std::string value;
        if (!snapshot->Get("snap-" + std::to_string(i), &value).ok()) {
          ++errors;
          return;
        }
        captured.push_back(std::move(value));
      }
      for (std::uint64_t verify = 0U; verify < 4U; ++verify) {
        for (std::uint64_t i = 0U; i < kKeyCount; ++i) {
          std::string value;
          if (!snapshot->Get("snap-" + std::to_string(i), &value).ok() ||
              value != captured[i]) {
            ++errors;
            return;
          }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }
  });

  writer.join();
  snapshot_reader.join();
  stop.store(true, std::memory_order_release);
  for (std::thread& thread : gc_threads) {
    thread.join();
  }
  TEST_REQUIRE_EQ(errors.load(), std::uint64_t{0U});

  for (std::uint64_t i = 0U; i < kKeyCount; ++i) {
    const std::string key = "snap-" + std::to_string(i);
    std::string value;
    TEST_REQUIRE(store.Get(key, &value).ok());
    TEST_REQUIRE_EQ(value, ConcurrentValue(key, kGenerations, 280U));
  }
}
