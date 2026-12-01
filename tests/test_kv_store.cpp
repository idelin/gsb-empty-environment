#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "test_framework.h"
#include "wiscdb/kv_store.h"

namespace {

std::uint64_t SumVlogBytes(const std::filesystem::path& directory) {
  std::uint64_t total = 0U;
  for (const auto& entry : std::filesystem::directory_iterator(directory)) {
    if (entry.is_regular_file() && entry.path().extension() == ".vlog") {
      total += std::filesystem::file_size(entry.path());
    }
  }
  return total;
}

std::filesystem::path LastVlogFile(const std::filesystem::path& directory) {
  std::filesystem::path last;
  for (const auto& entry : std::filesystem::directory_iterator(directory)) {
    if (entry.is_regular_file() && entry.path().extension() == ".vlog") {
      if (last.empty() || entry.path().filename() > last.filename()) {
        last = entry.path();
      }
    }
  }
  return last;
}

std::string TaggedValue(std::string_view tag, std::uint64_t generation,
                        std::size_t size) {
  std::string value(tag);
  value.push_back(':');
  value += std::to_string(generation);
  value.push_back(':');
  while (value.size() < size) {
    value.push_back(static_cast<char>('a' + (generation % 26U)));
  }
  return value;
}

}  // namespace

TEST_CASE(KvInlineAndLargeValuesSurviveRestart) {
  test::TempDir directory;
  wiscdb::StoreOptions options;
  options.inline_threshold = 32U;
  options.segment_bytes = 4096U;

  {
    wiscdb::KVStore store(directory.string(), options);
    TEST_REQUIRE(store.Open().ok());
    TEST_REQUIRE(store.Put("small", "tiny").ok());
    TEST_REQUIRE(store.Put("large", std::string(300U, 'L')).ok());
    TEST_REQUIRE_EQ(store.inline_key_count(), std::uint64_t{1U});
    TEST_REQUIRE_EQ(store.large_key_count(), std::uint64_t{1U});
    TEST_REQUIRE(store.Close().ok());
  }

  {
    wiscdb::KVStore store(directory.string(), options);
    TEST_REQUIRE(store.Open().ok());
    std::string value;
    TEST_REQUIRE(store.Get("small", &value).ok());
    TEST_REQUIRE_EQ(value, "tiny");
    TEST_REQUIRE(store.Get("large", &value).ok());
    TEST_REQUIRE_EQ(value, std::string(300U, 'L'));

    TEST_REQUIRE(store.Put("large", "now-small").ok());
    TEST_REQUIRE_EQ(store.large_key_count(), std::uint64_t{0U});
    TEST_REQUIRE(store.Delete("small").ok());
    TEST_REQUIRE(store.Close().ok());
  }

  {
    wiscdb::KVStore store(directory.string(), options);
    TEST_REQUIRE(store.Open().ok());
    std::string value;
    TEST_REQUIRE(store.Get("large", &value).ok());
    TEST_REQUIRE_EQ(value, "now-small");
    TEST_CHECK_EQ(static_cast<int>(store.Get("small", &value).code()),
                  static_cast<int>(wiscdb::StatusCode::kNotFound));
  }
}

TEST_CASE(KvSnapshotSurvivesOverwriteAndOnlineGc) {
  test::TempDir directory;
  wiscdb::StoreOptions options;
  options.inline_threshold = 16U;
  options.segment_bytes = 1024U;
  options.gc_min_dirty_percent = 10U;
  options.gc_max_segments_per_run = 64U;

  wiscdb::KVStore store(directory.string(), options);
  TEST_REQUIRE(store.Open().ok());

  const std::string old_value = TaggedValue("target", 1U, 400U);
  const std::string new_value = TaggedValue("target", 2U, 400U);
  TEST_REQUIRE(store.Put("target", old_value).ok());
  auto snapshot = store.CreateSnapshot();
  TEST_REQUIRE(snapshot != nullptr);
  TEST_REQUIRE(snapshot->Contains("target"));

  for (std::uint64_t i = 0U; i < 24U; ++i) {
    TEST_REQUIRE(
        store.Put("filler-" + std::to_string(i), TaggedValue("filler", i, 350U))
            .ok());
  }
  TEST_REQUIRE(store.Put("target", new_value).ok());

  const std::uint64_t before = store.ValueLogBytes();
  const wiscdb::GCStats gc = store.RunGC(true);
  TEST_CHECK(gc.records_relocated > 0U);
  TEST_CHECK(gc.segments_removed > 0U);
  TEST_CHECK_EQ(gc.bytes_reclaimed,
                before + gc.bytes_relocated - store.ValueLogBytes());

  std::string value;
  std::uint64_t sequence = 0U;
  TEST_REQUIRE(snapshot->Get("target", &value, &sequence).ok());
  TEST_REQUIRE_EQ(value, old_value);
  TEST_REQUIRE(store.Get("target", &value, &sequence).ok());
  TEST_REQUIRE_EQ(value, new_value);

  for (std::uint64_t round = 0U; round < 3U; ++round) {
    for (std::uint64_t i = 0U; i < 16U; ++i) {
      TEST_REQUIRE(
          store.Put("post-" + std::to_string(round) + "-" + std::to_string(i),
                    TaggedValue("post", round * 100U + i, 300U))
              .ok());
    }
    (void)store.RunGC(true);
    TEST_REQUIRE(snapshot->Get("target", &value).ok());
    TEST_REQUIRE_EQ(value, old_value);
  }
}

TEST_CASE(KvSnapshotSurvivesDeleteAndGc) {
  test::TempDir directory;
  wiscdb::StoreOptions options;
  options.inline_threshold = 8U;
  options.segment_bytes = 768U;
  options.gc_min_dirty_percent = 0U;
  options.gc_max_segments_per_run = 64U;

  wiscdb::KVStore store(directory.string(), options);
  TEST_REQUIRE(store.Open().ok());
  const std::string old_value = TaggedValue("deleted", 1U, 500U);
  TEST_REQUIRE(store.Put("deleted", old_value).ok());
  auto snapshot = store.CreateSnapshot();
  TEST_REQUIRE(store.Delete("deleted").ok());

  for (std::uint64_t i = 0U; i < 30U; ++i) {
    TEST_REQUIRE(
        store.Put("keep-" + std::to_string(i), TaggedValue("keep", i, 300U))
            .ok());
  }
  (void)store.RunGC(true);

  std::string value;
  TEST_REQUIRE(snapshot->Get("deleted", &value).ok());
  TEST_REQUIRE_EQ(value, old_value);
  TEST_CHECK_EQ(static_cast<int>(store.Get("deleted", &value).code()),
                static_cast<int>(wiscdb::StatusCode::kNotFound));
}

TEST_CASE(KvGcReclaimsDiskExactlyWhenNoSnapshotsRemain) {
  test::TempDir directory;
  wiscdb::StoreOptions options;
  options.inline_threshold = 0U;
  options.segment_bytes = 2048U;
  options.gc_min_dirty_percent = 20U;
  options.gc_max_segments_per_run = 64U;

  wiscdb::KVStore store(directory.string(), options);
  TEST_REQUIRE(store.Open().ok());

  std::vector<std::string> keys;
  for (std::uint64_t i = 0U; i < 48U; ++i) {
    const std::string key = "churn-" + std::to_string(i);
    keys.push_back(key);
    TEST_REQUIRE(store.Put(key, TaggedValue(key, 1U, 500U)).ok());
  }
  for (const std::string& key : keys) {
    TEST_REQUIRE(store.Put(key, TaggedValue(key, 2U, 500U)).ok());
  }

  const std::uint64_t before_files = SumVlogBytes(directory.path());
  const std::uint64_t before_api = store.ValueLogBytes();
  TEST_REQUIRE_EQ(before_files, before_api);
  TEST_CHECK(store.Segments().size() > 2U);

  const wiscdb::GCStats stats = store.RunGC(true);
  TEST_CHECK(stats.dead_records > 0U);
  TEST_CHECK(stats.segments_removed > 0U);
  const std::uint64_t after_files = SumVlogBytes(directory.path());
  const std::uint64_t after_api = store.ValueLogBytes();
  TEST_REQUIRE_EQ(after_files, after_api);
  TEST_REQUIRE_EQ(stats.bytes_reclaimed,
                  before_api + stats.bytes_relocated - after_api);
  TEST_CHECK(after_api < before_api);

  std::string value;
  for (const std::string& key : keys) {
    TEST_REQUIRE(store.Get(key, &value).ok());
    TEST_REQUIRE_EQ(value, TaggedValue(key, 2U, 500U));
  }
}

TEST_CASE(KvCrashTruncationDropsLatestWithoutResurrectingOld) {
  test::TempDir directory;
  wiscdb::StoreOptions options;
  options.inline_threshold = 4U;
  options.segment_bytes = 8192U;

  {
    wiscdb::KVStore store(directory.string(), options);
    TEST_REQUIRE(store.Open().ok());
    TEST_REQUIRE(store.Put("survivor", "SURVIVOR-VALUE").ok());
    TEST_REQUIRE(store.Put("victim", "OLD-VALUE-WITH-ENOUGH-LENGTH").ok());
    TEST_REQUIRE(store.Put("victim", "NEW-VALUE-WITH-ENOUGH-LENGTH").ok());
    TEST_REQUIRE(store.Close().ok());
  }

  const std::filesystem::path last = LastVlogFile(directory.path());
  TEST_REQUIRE(!last.empty());
  const std::uint64_t size = std::filesystem::file_size(last);
  TEST_REQUIRE(size > 6U);
  std::filesystem::resize_file(last, size - 6U);

  wiscdb::KVStore store(directory.string(), options);
  TEST_REQUIRE(store.Open().ok());
  std::string value;
  TEST_REQUIRE(store.Get("survivor", &value).ok());
  TEST_REQUIRE_EQ(value, "SURVIVOR-VALUE");
  const wiscdb::Status victim = store.Get("victim", &value);
  TEST_CHECK_EQ(static_cast<int>(victim.code()),
                static_cast<int>(wiscdb::StatusCode::kNotFound));
  TEST_CHECK(value != "OLD-VALUE-WITH-ENOUGH-LENGTH");
}

TEST_CASE(KvGcRequiresDirtyThresholdUnlessForced) {
  test::TempDir directory;
  wiscdb::StoreOptions options;
  options.inline_threshold = 0U;
  options.segment_bytes = 640U;
  options.gc_min_dirty_percent = 90U;
  options.gc_max_segments_per_run = 64U;

  wiscdb::KVStore store(directory.string(), options);
  TEST_REQUIRE(store.Open().ok());
  for (std::uint64_t i = 0U; i < 12U; ++i) {
    TEST_REQUIRE(store.Put("live-" + std::to_string(i),
                           TaggedValue("live", i, 180U))
                     .ok());
  }
  const std::uint64_t before = store.ValueLogBytes();
  const wiscdb::GCStats not_dirty = store.RunGC(false);
  TEST_CHECK(not_dirty.candidate_segments == 0U);
  TEST_REQUIRE_EQ(store.ValueLogBytes(), before);

  const wiscdb::GCStats forced = store.RunGC(true);
  TEST_CHECK(forced.candidate_segments > 0U);
  std::string value;
  for (std::uint64_t i = 0U; i < 12U; ++i) {
    TEST_REQUIRE(store.Get("live-" + std::to_string(i), &value).ok());
  }
}

TEST_CASE(KvGcRelocationsAreDurableAcrossRestart) {
  test::TempDir directory;
  wiscdb::StoreOptions options;
  options.inline_threshold = 8U;
  options.segment_bytes = 1024U;
  options.gc_min_dirty_percent = 5U;
  options.gc_max_segments_per_run = 64U;

  constexpr std::uint64_t kKeys = 32U;
  {
    wiscdb::KVStore store(directory.string(), options);
    TEST_REQUIRE(store.Open().ok());
    for (std::uint64_t i = 0U; i < kKeys; ++i) {
      const std::string key = "restart-" + std::to_string(i);
      TEST_REQUIRE(store.Put(key, TaggedValue(key, 1U, 260U)).ok());
    }
    for (std::uint64_t i = 0U; i < kKeys; i += 2U) {
      const std::string key = "restart-" + std::to_string(i);
      TEST_REQUIRE(store.Put(key, TaggedValue(key, 2U, 260U)).ok());
    }
    const wiscdb::GCStats stats = store.RunGC(true);
    TEST_CHECK(stats.records_relocated > 0U);
    TEST_REQUIRE(store.Close().ok());
  }

  wiscdb::KVStore store(directory.string(), options);
  TEST_REQUIRE(store.Open().ok());
  for (std::uint64_t i = 0U; i < kKeys; ++i) {
    const std::string key = "restart-" + std::to_string(i);
    const std::uint64_t generation = (i % 2U == 0U) ? 2U : 1U;
    std::string value;
    TEST_REQUIRE(store.Get(key, &value).ok());
    TEST_REQUIRE_EQ(value, TaggedValue(key, generation, 260U));
  }
}

TEST_CASE(KvBackgroundGcCanBeStartedAndStopped) {
  test::TempDir directory;
  wiscdb::StoreOptions options;
  options.inline_threshold = 0U;
  options.segment_bytes = 768U;
  options.gc_min_dirty_percent = 10U;
  options.gc_max_segments_per_run = 8U;

  wiscdb::KVStore store(directory.string(), options);
  TEST_REQUIRE(store.Open().ok());
  for (std::uint64_t i = 0U; i < 20U; ++i) {
    const std::string key = "bg-" + std::to_string(i);
    TEST_REQUIRE(store.Put(key, TaggedValue(key, 1U, 200U)).ok());
  }
  for (std::uint64_t i = 0U; i < 20U; ++i) {
    const std::string key = "bg-" + std::to_string(i);
    TEST_REQUIRE(store.Put(key, TaggedValue(key, 2U, 200U)).ok());
  }
  TEST_REQUIRE(store.StartBackgroundGC(std::chrono::milliseconds(1)).ok());
  std::this_thread::sleep_for(std::chrono::milliseconds(40));
  store.StopBackgroundGC();
  (void)store.RunGC(true);

  std::string value;
  for (std::uint64_t i = 0U; i < 20U; ++i) {
    const std::string key = "bg-" + std::to_string(i);
    TEST_REQUIRE(store.Get(key, &value).ok());
    TEST_REQUIRE_EQ(value, TaggedValue(key, 2U, 200U));
  }
}

TEST_CASE(KvSnapshotIsInvalidatedByClose) {
  test::TempDir directory;
  wiscdb::StoreOptions options;
  options.inline_threshold = 8U;

  wiscdb::KVStore store(directory.string(), options);
  TEST_REQUIRE(store.Open().ok());
  TEST_REQUIRE(store.Put("key", std::string(100U, 'x')).ok());
  auto snapshot = store.CreateSnapshot();
  TEST_REQUIRE(snapshot != nullptr);
  std::string value;
  TEST_REQUIRE(snapshot->Get("key", &value).ok());
  TEST_REQUIRE(store.Close().ok());
  TEST_CHECK_EQ(static_cast<int>(snapshot->Get("key", &value).code()),
                static_cast<int>(wiscdb::StatusCode::kClosed));
  TEST_REQUIRE(store.Open().ok());
  TEST_CHECK_EQ(static_cast<int>(snapshot->Get("key", &value).code()),
                static_cast<int>(wiscdb::StatusCode::kClosed));
}
