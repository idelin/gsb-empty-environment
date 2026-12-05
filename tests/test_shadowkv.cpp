#include "shadowkv/shadowkv.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace shadowkv;

namespace {

int g_check_failures = 0;

#define CHECK(condition)                                                                          \
  do {                                                                                            \
    if (!(condition)) {                                                                           \
      std::cerr << "CHECK failed: " << #condition << " at " << __FILE__ << ':' << __LINE__ << '\n'; \
      ++g_check_failures;                                                                         \
      return false;                                                                               \
    }                                                                                             \
  } while (0)

#define CHECK_EQ(actual, expected)                                                                \
  do {                                                                                            \
    const auto check_actual = (actual);                                                           \
    const auto check_expected = (expected);                                                      \
    if (!(check_actual == check_expected)) {                                                      \
      std::cerr << "CHECK_EQ failed: " << #actual << " != " << #expected << " at " << __FILE__ \
                << ':' << __LINE__ << '\n';                                                       \
      ++g_check_failures;                                                                         \
      return false;                                                                               \
    }                                                                                             \
  } while (0)

std::string temporaryPath(const std::string& file_name) {
  const char* directory = std::getenv("TMPDIR");
  if (directory == nullptr || directory[0] == '\0') {
    directory = "/tmp";
  }
  return std::string(directory) + "/" + file_name;
}

std::shared_ptr<MemoryBlockDevice> populateMemory(std::uint64_t count) {
  auto device = std::make_shared<MemoryBlockDevice>();
  auto database = Database::open(device);
  for (std::uint64_t i = 1; i <= count; ++i) {
    WriteTxn transaction = database->beginWrite();
    transaction.put("stable-" + std::to_string(i), "value-" + std::to_string(i));
    transaction.commit();
  }
  return device;
}

bool pageContains(const MemoryBlockDevice& device, std::uint64_t pgno,
                  const std::string& needle) {
  const PageBytes page = device.readPage(pgno);
  std::vector<std::uint8_t> pattern(needle.begin(), needle.end());
  return std::search(page.begin(), page.end(), pattern.begin(), pattern.end()) != page.end();
}

bool testCrc32cKnownVector() {
  const char input[] = "123456789";
  CHECK_EQ(crc32c(input, sizeof(input) - 1U), 0xE3069283U);
  return true;
}

class FaultDevice final : public BlockDevice {
 public:
  explicit FaultDevice(std::shared_ptr<BlockDevice> inner) : inner_(std::move(inner)) {}

  PageBytes readPage(std::uint64_t pgno) const override { return inner_->readPage(pgno); }

  void writePage(std::uint64_t pgno, const PageBytes& page) override {
    const int write_number = write_count_.fetch_add(1, std::memory_order_relaxed);
    const bool count_fault =
        fail_at_.load(std::memory_order_relaxed) >= 0 &&
        write_number == fail_at_.load(std::memory_order_relaxed);
    const bool meta_fault = fail_meta_.load(std::memory_order_relaxed) &&
                            (pgno == 0 || pgno == 1);
    const bool should_fail = count_fault || meta_fault;

    if (should_fail && fail_before_write_.load(std::memory_order_relaxed)) {
      throw PowerLossError("simulated power loss before page write");
    }
    inner_->writePage(pgno, page);
    if (should_fail) {
      throw PowerLossError("simulated power loss after page write");
    }
  }

  void sync() override { inner_->sync(); }
  std::uint64_t pageCount() const override { return inner_->pageCount(); }

  void armCountFault(int relative_write, bool before_write) {
    write_count_.store(0, std::memory_order_relaxed);
    fail_at_.store(relative_write, std::memory_order_relaxed);
    fail_before_write_.store(before_write, std::memory_order_relaxed);
    fail_meta_.store(false, std::memory_order_relaxed);
  }

  void armMetaFault(bool before_write) {
    write_count_.store(0, std::memory_order_relaxed);
    fail_at_.store(-1, std::memory_order_relaxed);
    fail_meta_.store(true, std::memory_order_relaxed);
    fail_before_write_.store(before_write, std::memory_order_relaxed);
  }

 private:
  std::shared_ptr<BlockDevice> inner_;
  std::atomic<int> write_count_{0};
  std::atomic<int> fail_at_{-1};
  std::atomic<bool> fail_meta_{false};
  std::atomic<bool> fail_before_write_{false};
};

bool testBasicPingPongAndReopen() {
  auto device = std::make_shared<MemoryBlockDevice>();
  auto database = Database::open(device);

  CHECK_EQ(database->metaInfo().txnid, 0ULL);
  CHECK_EQ(database->metaInfo().active_slot, 0U);

  for (std::uint64_t i = 1; i <= 24; ++i) {
    WriteTxn transaction = database->beginWrite();
    transaction.put("key-" + std::to_string(i), "value-" + std::to_string(i));
    transaction.commit();

    const MetaInfo meta = database->metaInfo();
    CHECK_EQ(meta.txnid, i);
    CHECK_EQ(meta.active_slot, static_cast<std::uint32_t>(i & 1ULL));
  }

  for (std::uint64_t i = 1; i <= 24; ++i) {
    ReadTxn reader = database->beginRead();
    std::string value;
    CHECK(reader.get("key-" + std::to_string(i), &value));
    CHECK_EQ(value, "value-" + std::to_string(i));
  }
  CHECK(database->checkIntegrity());

  auto reopened = Database::open(device);
  CHECK_EQ(reopened->metaInfo().txnid, 24ULL);
  CHECK(reopened->checkIntegrity());
  for (std::uint64_t i = 1; i <= 24; ++i) {
    ReadTxn reader = reopened->beginRead();
    std::string value;
    CHECK(reader.get("key-" + std::to_string(i), &value));
    CHECK_EQ(value, "value-" + std::to_string(i));
  }
  return true;
}

bool testSnapshotIsolation() {
  auto device = std::make_shared<MemoryBlockDevice>();
  auto database = Database::open(device);

  {
    WriteTxn writer = database->beginWrite();
    writer.put("hot", "v0");
    writer.commit();
  }

  ReadTxn old_reader = database->beginRead();
  CHECK_EQ(old_reader.txnid(), 1ULL);
  std::string value;
  CHECK(old_reader.get("hot", &value));
  CHECK_EQ(value, "v0");

  {
    WriteTxn writer = database->beginWrite();
    writer.put("hot", "v1");
    writer.commit();
  }

  CHECK(old_reader.get("hot", &value));
  CHECK_EQ(value, "v0");

  ReadTxn new_reader = database->beginRead();
  CHECK_EQ(new_reader.txnid(), 2ULL);
  CHECK(new_reader.get("hot", &value));
  CHECK_EQ(value, "v1");

  old_reader.close();
  new_reader.close();

  auto reopened = Database::open(device);
  ReadTxn reader = reopened->beginRead();
  CHECK(reader.get("hot", &value));
  CHECK_EQ(value, "v1");
  return true;
}

bool testLongReaderProtectionAndImmediateReclaim() {
  auto device = std::make_shared<MemoryBlockDevice>();
  auto database = Database::open(device);

  {
    WriteTxn writer = database->beginWrite();
    writer.put("hot", "old");
    writer.commit();
  }

  const std::uint64_t protected_leaf = database->metaInfo().main_root;
  CHECK(pageContains(*device, protected_leaf, "old"));

  ReadTxn long_reader = database->beginRead();
  CHECK_EQ(long_reader.txnid(), 1ULL);
  CHECK_EQ(database->oldestReaderTxnid(), 1ULL);

  std::string value;
  CHECK(long_reader.get("hot", &value));
  CHECK_EQ(value, "old");

  for (std::uint64_t txn = 2; txn <= 4; ++txn) {
    WriteTxn writer = database->beginWrite();
    writer.put("hot", "v" + std::to_string(txn));
    writer.commit();

    CHECK(long_reader.get("hot", &value));
    CHECK_EQ(value, "old");
  }

  CHECK_EQ(database->stats().reused_pages, 0ULL);
  CHECK_EQ(database->oldestReaderTxnid(), 1ULL);
  CHECK(pageContains(*device, protected_leaf, "old"));

  const std::vector<FreeRecordInfo> protected_records = database->freeRecords();
  const auto protected_record =
      std::find_if(protected_records.begin(), protected_records.end(),
                   [](const FreeRecordInfo& record) { return record.txnid == 2U; });
  CHECK(protected_record != protected_records.end());
  CHECK(std::find(protected_record->pages.begin(), protected_record->pages.end(),
                  protected_leaf) != protected_record->pages.end());

  long_reader.close();
  CHECK_EQ(database->oldestReaderTxnid(), kNoReader);

  const std::uint64_t reused_before = database->stats().reused_pages;
  {
    WriteTxn writer = database->beginWrite();
    CHECK_EQ(writer.txnid(), 5ULL);
    for (std::uint64_t i = 0; i < 24; ++i) {
      writer.put("reclaim-" + std::to_string(i), "r" + std::to_string(i));
    }
    writer.put("hot", "reclaimed");
    writer.commit();
  }

  const Stats reclaim_stats = database->stats();
  CHECK(reclaim_stats.reused_pages > reused_before);
  CHECK(reclaim_stats.reused_pages >= 3ULL);
  CHECK(!pageContains(*device, protected_leaf, "old"));

  const std::vector<FreeRecordInfo> after_records = database->freeRecords();
  const auto source_record =
      std::find_if(after_records.begin(), after_records.end(),
                   [](const FreeRecordInfo& record) { return record.txnid == 2U; });
  CHECK(source_record != after_records.end());
  CHECK(std::find(source_record->pages.begin(), source_record->pages.end(),
                  protected_leaf) == source_record->pages.end());

  ReadTxn reader = database->beginRead();
  CHECK(reader.get("hot", &value));
  CHECK_EQ(value, "reclaimed");
  for (std::uint64_t i = 0; i < 24; ++i) {
    const std::string key = "reclaim-" + std::to_string(i);
    CHECK(reader.get(key, &value));
    CHECK_EQ(value, "r" + std::to_string(i));
  }
  CHECK(database->checkIntegrity());

  auto reopened = Database::open(device);
  ReadTxn recovered_reader = reopened->beginRead();
  CHECK(recovered_reader.get("hot", &value));
  CHECK_EQ(value, "reclaimed");
  for (std::uint64_t i = 0; i < 24; ++i) {
    const std::string key = "reclaim-" + std::to_string(i);
    CHECK(recovered_reader.get(key, &value));
    CHECK_EQ(value, "r" + std::to_string(i));
  }
  return true;
}

bool testConcurrentReadersAndWriters() {
  auto device = std::make_shared<MemoryBlockDevice>();
  DatabaseOptions options;
  options.reader_table_capacity = 2048;
  auto database = Database::open(device, options);

  std::atomic<bool> stop_short_readers{false};
  std::atomic<bool> writer_done{false};
  std::atomic<std::uint64_t> progress{0};
  std::atomic<int> failures{0};
  std::atomic<int> long_readers_ready{0};

  std::vector<std::thread> short_readers;
  for (int thread_id = 0; thread_id < 8; ++thread_id) {
    short_readers.emplace_back([&, thread_id] {
      std::mt19937 rng(static_cast<std::uint32_t>(4242U + thread_id));
      std::uint64_t iterations = 0;
      while (!stop_short_readers.load(std::memory_order_relaxed)) {
        ReadTxn reader = database->beginRead();
        const std::uint64_t snapshot = reader.txnid();
        std::string value;
        if (reader.get("hot", &value)) {
          const std::string expected = "hot-" + std::to_string(snapshot);
          if (value != expected) {
            std::cerr << "short reader hot mismatch snapshot=" << snapshot << '\n';
            failures.fetch_add(1, std::memory_order_relaxed);
          }
        }
        if (snapshot != 0) {
          const std::uint64_t txn = 1U + (rng() % snapshot);
          const std::uint64_t batch = rng() % 16U;
          const std::string key =
              "batch-" + std::to_string(txn) + '-' + std::to_string(batch);
          const std::string expected =
              "value-" + std::to_string(txn) + '-' + std::to_string(batch);
          if (!reader.get(key, &value) || value != expected) {
            std::cerr << "short reader batch mismatch key=" << key << '\n';
            failures.fetch_add(1, std::memory_order_relaxed);
          }
        }
        if ((iterations++ & 15U) == 0) {
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
      }
    });
  }

  std::vector<std::thread> long_readers;
  for (int thread_id = 0; thread_id < 4; ++thread_id) {
    long_readers.emplace_back([&, thread_id] {
      while (progress.load(std::memory_order_acquire) < 20U) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      ReadTxn reader = database->beginRead();
      const std::uint64_t snapshot = reader.txnid();
      long_readers_ready.fetch_add(1, std::memory_order_release);

      std::string value;
      while (!writer_done.load(std::memory_order_acquire)) {
        if (reader.get("hot", &value)) {
          const std::string expected = "hot-" + std::to_string(snapshot);
          if (value != expected) {
            std::cerr << "long reader " << thread_id << " saw " << value
                      << " expected " << expected << '\n';
            failures.fetch_add(1, std::memory_order_relaxed);
          }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      reader.close();
    });
  }

  std::thread writer([&] {
    for (std::uint64_t txn = 1; txn <= 120; ++txn) {
      WriteTxn transaction = database->beginWrite();
      transaction.put("hot", "hot-" + std::to_string(txn));
      for (std::uint64_t batch = 0; batch < 16; ++batch) {
        transaction.put("batch-" + std::to_string(txn) + '-' + std::to_string(batch),
                        "value-" + std::to_string(txn) + '-' + std::to_string(batch));
      }
      transaction.commit();
      progress.store(txn, std::memory_order_release);

      if (txn == 20U) {
        while (long_readers_ready.load(std::memory_order_acquire) < 4) {
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
      }
    }
    writer_done.store(true, std::memory_order_release);
  });

  writer.join();
  for (std::thread& reader : long_readers) {
    reader.join();
  }
  stop_short_readers.store(true, std::memory_order_release);
  for (std::thread& reader : short_readers) {
    reader.join();
  }

  CHECK_EQ(failures.load(), 0);
  CHECK_EQ(database->metaInfo().txnid, 120ULL);
  CHECK(database->checkIntegrity());

  ReadTxn final_reader = database->beginRead();
  std::string value;
  CHECK(final_reader.get("hot", &value));
  CHECK_EQ(value, "hot-120");
  for (std::uint64_t txn = 1; txn <= 120; ++txn) {
    for (std::uint64_t batch = 0; batch < 16; ++batch) {
      const std::string key = "batch-" + std::to_string(txn) + '-' + std::to_string(batch);
      const std::string expected =
          "value-" + std::to_string(txn) + '-' + std::to_string(batch);
      CHECK(final_reader.get(key, &value));
      CHECK_EQ(value, expected);
    }
  }
  return true;
}

bool testFreeDbBootstrapAndCascade() {
  auto device = std::make_shared<MemoryBlockDevice>();
  auto database = Database::open(device);

  for (std::uint64_t txn = 1; txn <= 60; ++txn) {
    WriteTxn transaction = database->beginWrite();
    transaction.put("hot", "hot-" + std::to_string(txn));
    for (std::uint64_t item = 0; item < 20; ++item) {
      transaction.put("bootstrap-" + std::to_string(txn) + '-' + std::to_string(item),
                      "payload-" + std::to_string(txn) + '-' + std::to_string(item));
    }
    transaction.commit();
    if (txn % 10U == 0) {
      CHECK(database->checkIntegrity());
    }
  }

  const std::vector<FreeRecordInfo> records = database->freeRecords();
  CHECK_EQ(records.size(), 60U);
  for (const FreeRecordInfo& record : records) {
    CHECK(record.txnid >= 1U);
    CHECK(record.txnid <= 60U);
    CHECK(!record.pages.empty() || record.txnid < 60U);
  }
  CHECK(database->stats().reused_pages > 0ULL);
  CHECK(database->checkIntegrity());

  auto reopened = Database::open(device);
  ReadTxn reader = reopened->beginRead();
  std::string value;
  CHECK(reader.get("hot", &value));
  CHECK_EQ(value, "hot-60");
  for (std::uint64_t txn = 1; txn <= 60; ++txn) {
    for (std::uint64_t item = 0; item < 20; ++item) {
      const std::string key =
          "bootstrap-" + std::to_string(txn) + '-' + std::to_string(item);
      const std::string expected =
          "payload-" + std::to_string(txn) + '-' + std::to_string(item);
      CHECK(reader.get(key, &value));
      CHECK_EQ(value, expected);
    }
  }
  return true;
}

bool testPowerLossDuringDirtyPageWrites() {
  auto memory = populateMemory(20);
  auto fault = std::make_shared<FaultDevice>(memory);

  {
    auto database = Database::open(fault);
    fault->armCountFault(0, false);
    bool caught_power_loss = false;
    try {
      WriteTxn writer = database->beginWrite();
      writer.put("crash-key", "crash-value");
      writer.commit();
    } catch (const PowerLossError&) {
      caught_power_loss = true;
    }
    CHECK(caught_power_loss);
  }

  auto recovered = Database::open(memory);
  CHECK_EQ(recovered->metaInfo().txnid, 20ULL);
  ReadTxn reader = recovered->beginRead();
  std::string value;
  CHECK(reader.get("stable-20", &value));
  CHECK_EQ(value, "value-20");
  CHECK(!reader.get("crash-key", &value));
  CHECK(recovered->checkIntegrity());
  return true;
}

bool testPowerLossDuringMetaWrite(bool before_meta_write) {
  auto memory = populateMemory(30);
  auto fault = std::make_shared<FaultDevice>(memory);

  {
    auto database = Database::open(fault);
    fault->armMetaFault(before_meta_write);
    bool caught_power_loss = false;
    try {
      WriteTxn writer = database->beginWrite();
      writer.put("meta-crash-key", "meta-crash-value");
      writer.commit();
    } catch (const PowerLossError&) {
      caught_power_loss = true;
    }
    CHECK(caught_power_loss);
  }

  auto recovered = Database::open(memory);
  ReadTxn reader = recovered->beginRead();
  std::string value;
  if (before_meta_write) {
    CHECK_EQ(recovered->metaInfo().txnid, 30ULL);
    CHECK(!reader.get("meta-crash-key", &value));
    CHECK(reader.get("stable-30", &value));
    CHECK_EQ(value, "value-30");
  } else {
    CHECK_EQ(recovered->metaInfo().txnid, 31ULL);
    CHECK(reader.get("meta-crash-key", &value));
    CHECK_EQ(value, "meta-crash-value");
  }
  CHECK(recovered->checkIntegrity());
  return true;
}

bool testSingleMetaPageCorruptionRecovery() {
  auto latest_device = populateMemory(30);
  std::uint32_t latest_slot = 0;
  {
    auto database = Database::open(latest_device);
    latest_slot = database->metaInfo().active_slot;
    CHECK_EQ(latest_slot, 0U);
  }

  PageBytes corrupted = latest_device->readPage(latest_slot);
  corrupted[20] ^= 0xFFU;
  latest_device->writePage(latest_slot, corrupted);

  auto recovered = Database::open(latest_device);
  CHECK_EQ(recovered->metaInfo().txnid, 29ULL);
  ReadTxn reader = recovered->beginRead();
  std::string value;
  CHECK(reader.get("stable-29", &value));
  CHECK_EQ(value, "value-29");
  CHECK(!reader.get("stable-30", &value));

  {
    WriteTxn writer = recovered->beginWrite();
    writer.put("after-meta-repair", "repaired");
    writer.commit();
  }
  auto repaired = Database::open(latest_device);
  CHECK_EQ(repaired->metaInfo().txnid, 30ULL);
  ReadTxn repaired_reader = repaired->beginRead();
  CHECK(repaired_reader.get("after-meta-repair", &value));
  CHECK_EQ(value, "repaired");

  auto older_device = populateMemory(30);
  std::uint32_t active_slot = 0;
  {
    auto database = Database::open(older_device);
    active_slot = database->metaInfo().active_slot;
  }
  const std::uint32_t older_slot = active_slot ^ 1U;
  PageBytes older_meta = older_device->readPage(older_slot);
  older_meta[52] ^= 0xFFU;
  older_device->writePage(older_slot, older_meta);

  auto recovered_older = Database::open(older_device);
  CHECK_EQ(recovered_older->metaInfo().txnid, 30ULL);
  ReadTxn older_reader = recovered_older->beginRead();
  CHECK(older_reader.get("stable-30", &value));
  CHECK_EQ(value, "value-30");
  CHECK(recovered_older->checkIntegrity());
  return true;
}

bool testFileBackedPersistence() {
  const std::string path = temporaryPath("shadowkv_file_test.db");
  std::remove(path.c_str());

  {
    auto device = std::make_shared<FileBlockDevice>(path);
    auto database = Database::open(device);
    for (std::uint64_t i = 1; i <= 50; ++i) {
      WriteTxn writer = database->beginWrite();
      writer.put("file-key-" + std::to_string(i), "file-value-" + std::to_string(i));
      writer.commit();
    }
    CHECK(database->checkIntegrity());
  }

  {
    auto device = std::make_shared<FileBlockDevice>(path);
    auto database = Database::open(device);
    CHECK_EQ(database->metaInfo().txnid, 50ULL);
    ReadTxn reader = database->beginRead();
    std::string value;
    for (std::uint64_t i = 1; i <= 50; ++i) {
      CHECK(reader.get("file-key-" + std::to_string(i), &value));
      CHECK_EQ(value, "file-value-" + std::to_string(i));
    }
  }

  CHECK_EQ(std::remove(path.c_str()), 0);
  return true;
}

bool testBothMetaPagesCorruptRejected() {
  auto device = populateMemory(10);
  for (std::uint32_t slot = 0; slot < 2; ++slot) {
    PageBytes meta = device->readPage(slot);
    meta[16] ^= 0xFFU;
    device->writePage(slot, meta);
  }

  bool rejected = false;
  try {
    Database::open(device);
  } catch (const ShadowKvError&) {
    rejected = true;
  }
  CHECK(rejected);

  auto fresh_device = std::make_shared<MemoryBlockDevice>();
  auto fresh_database = Database::open(fresh_device);
  CHECK_EQ(fresh_database->metaInfo().txnid, 0ULL);
  return true;
}

bool testReaderTableCapacity() {
  auto device = std::make_shared<MemoryBlockDevice>();
  DatabaseOptions options;
  options.reader_table_capacity = 2;
  auto database = Database::open(device, options);

  ReadTxn first = database->beginRead();
  ReadTxn second = database->beginRead();
  CHECK_EQ(first.txnid(), 0ULL);
  CHECK_EQ(second.txnid(), 0ULL);
  CHECK_EQ(database->oldestReaderTxnid(), 0ULL);
  bool full = false;
  try {
    ReadTxn third = database->beginRead();
  } catch (const ShadowKvError&) {
    full = true;
  }
  CHECK(full);

  first.close();
  ReadTxn replacement = database->beginRead();
  CHECK_EQ(database->oldestReaderTxnid(), 0ULL);
  CHECK_EQ(database->stats().active_readers, 2ULL);
  replacement.close();
  second.close();
  return true;
}

struct TestCase {
  const char* name;
  bool (*function)();
};

}  // namespace

int main(int argc, char** argv) {
  const std::vector<TestCase> tests = {
      {"crc32c-known-vector", testCrc32cKnownVector},
      {"basic-ping-pong-and-reopen", testBasicPingPongAndReopen},
      {"snapshot-isolation", testSnapshotIsolation},
      {"long-reader-protection-and-reclaim", testLongReaderProtectionAndImmediateReclaim},
      {"concurrent-readers-and-writers", testConcurrentReadersAndWriters},
      {"freedb-bootstrap-and-cascade", testFreeDbBootstrapAndCascade},
      {"power-loss-during-dirty-writes", testPowerLossDuringDirtyPageWrites},
      {"power-loss-before-meta-write", [] { return testPowerLossDuringMetaWrite(true); }},
      {"power-loss-after-meta-write", [] { return testPowerLossDuringMetaWrite(false); }},
      {"single-meta-page-corruption-recovery", testSingleMetaPageCorruptionRecovery},
      {"both-meta-pages-corrupt-rejected", testBothMetaPagesCorruptRejected},
      {"file-backed-persistence", testFileBackedPersistence},
      {"reader-table-capacity", testReaderTableCapacity},
  };

  int failed = 0;
  for (const TestCase& test : tests) {
    if (argc > 1 && std::string(test.name).find(argv[1]) == std::string::npos) {
      continue;
    }
    g_check_failures = 0;
    std::cout << "[ RUN  ] " << test.name << '\n';
    bool passed = false;
    try {
      passed = test.function();
    } catch (const std::exception& error) {
      std::cerr << "exception in " << test.name << ": " << error.what() << '\n';
      passed = false;
    }
    if (passed && g_check_failures == 0) {
      std::cout << "[  OK  ] " << test.name << '\n';
    } else {
      std::cout << "[ FAIL ] " << test.name << '\n';
      ++failed;
    }
  }

  std::cout << "ShadowKV tests: " << (tests.size() - static_cast<std::size_t>(failed))
            << '/' << tests.size() << " passed\n";
  return failed == 0 ? 0 : 1;
}
