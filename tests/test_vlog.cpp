#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "test_framework.h"
#include "wiscdb/vlog.h"

TEST_CASE(VlogAppendReadAndRotate) {
  test::TempDir directory;
  wiscdb::VLogOptions options;
  options.segment_bytes = 256U;
  options.sync_on_write = true;

  std::vector<wiscdb::Location> locations;
  {
    wiscdb::ValueLog log(directory.string(), options);
    TEST_REQUIRE(log.Open().ok());
    for (std::uint64_t i = 0U; i < 5U; ++i) {
      const std::string key = "key-" + std::to_string(i);
      const std::string value(80U, static_cast<char>('a' + i));
      wiscdb::Location location;
      const wiscdb::Status status =
          log.Append(key, value, i + 10U, wiscdb::ToFlags(wiscdb::RecordFlag::kNone),
                     &location);
      TEST_REQUIRE(status.ok());
      TEST_REQUIRE_EQ(location.seq_num, i + 10U);
      TEST_REQUIRE_EQ(location.length, 80U);
      locations.push_back(location);
    }

    const auto segments = log.Segments();
    TEST_REQUIRE(segments.size() >= 2U);
    for (const auto& segment : segments) {
      TEST_CHECK(segment.file_bytes <= options.segment_bytes);
    }
    TEST_CHECK(segments.back().active);

    for (std::size_t i = 0U; i < locations.size(); ++i) {
      std::string key;
      std::string value;
      std::uint16_t flags = 0U;
      const wiscdb::Status status =
          log.Read(locations[i], &value, &key, &flags);
      TEST_REQUIRE(status.ok());
      TEST_REQUIRE_EQ(key, "key-" + std::to_string(i));
      TEST_REQUIRE_EQ(value, std::string(80U, static_cast<char>('a' + i)));
      TEST_REQUIRE_EQ(flags, std::uint16_t{0U});
    }

    std::uint64_t scanned = 0U;
    for (const auto& segment : segments) {
      TEST_REQUIRE(log
                       .ScanSegment(segment.file_id,
                                    [&](const wiscdb::ScannedRecord& record) {
                                      TEST_CHECK_EQ(record.location.file_id,
                                                    segment.file_id);
                                      TEST_CHECK(!record.key.empty());
                                      TEST_CHECK_EQ(record.value.size(), 80U);
                                      ++scanned;
                                      return true;
                                    })
                       .ok());
    }
    TEST_REQUIRE_EQ(scanned, 5U);

    const std::uint64_t sealed_id =
        segments.front().active ? segments.back().file_id
                                : segments.front().file_id;
    if (!segments.front().active && segments.size() > 1U) {
      TEST_REQUIRE(log.RemoveSegment(sealed_id).ok());
      TEST_CHECK(!std::filesystem::exists(log.SegmentPath(sealed_id)));
    }
    TEST_REQUIRE_EQ(static_cast<int>(log.RemoveSegment(log.active_file_id()).code()),
                    static_cast<int>(wiscdb::StatusCode::kBusy));
  }

  wiscdb::ValueLog reopened(directory.string(), options);
  TEST_REQUIRE(reopened.Open().ok());
  TEST_CHECK(reopened.recovery_report().records_recovered >= 1U);
}

TEST_CASE(VlogRecoversTruncatedTail) {
  test::TempDir directory;
  wiscdb::VLogOptions options;
  options.segment_bytes = 1024U;

  std::vector<wiscdb::Location> locations;
  wiscdb::ValueLog log(directory.string(), options);
  TEST_REQUIRE(log.Open().ok());
  for (std::uint64_t i = 0U; i < 3U; ++i) {
    wiscdb::Location location;
    const std::string value(100U, static_cast<char>('0' + i));
    TEST_REQUIRE(log.Append("truncate-" + std::to_string(i), value, i + 1U,
                            0U, &location)
                     .ok());
    locations.push_back(location);
  }
  const std::uint64_t active_id = log.active_file_id();
  const std::string path = log.SegmentPath(active_id);
  TEST_REQUIRE(log.Close().ok());

  const std::uint64_t original_size = std::filesystem::file_size(path);
  TEST_REQUIRE(original_size > 8U);
  std::filesystem::resize_file(path, original_size - 8U);

  wiscdb::ValueLog recovered(directory.string(), options);
  TEST_REQUIRE(recovered.Open().ok());
  const wiscdb::RecoveryReport report = recovered.recovery_report();
  TEST_CHECK(report.truncated);
  TEST_CHECK(report.bytes_truncated > 0U);
  TEST_CHECK_EQ(report.records_recovered, std::uint64_t{2U});

  std::string value;
  TEST_REQUIRE(recovered.Read(locations[0], &value).ok());
  TEST_REQUIRE_EQ(value, std::string(100U, '0'));
  TEST_REQUIRE(recovered.Read(locations[1], &value).ok());
  TEST_REQUIRE_EQ(value, std::string(100U, '1'));
  TEST_CHECK_EQ(static_cast<int>(recovered.Read(locations[2], &value).code()),
                static_cast<int>(wiscdb::StatusCode::kCorrupted));
}

TEST_CASE(VlogRejectsOversizedRecord) {
  test::TempDir directory;
  wiscdb::VLogOptions options;
  options.segment_bytes = 64U;
  wiscdb::ValueLog log(directory.string(), options);
  TEST_REQUIRE(log.Open().ok());
  wiscdb::Location location;
  TEST_CHECK_EQ(
      static_cast<int>(
          log.Append("key", std::string(100U, 'x'), 1U, 0U, &location).code()),
      static_cast<int>(wiscdb::StatusCode::kInvalidArgument));
}

TEST_CASE(VlogReopenKeepsAllRecords) {
  test::TempDir directory;
  wiscdb::VLogOptions options;
  options.segment_bytes = 192U;
  {
    wiscdb::ValueLog log(directory.string(), options);
    TEST_REQUIRE(log.Open().ok());
    for (std::uint64_t i = 0U; i < 8U; ++i) {
      wiscdb::Location location;
      TEST_REQUIRE(log.Append("r" + std::to_string(i), "value-data-" +
                                                        std::to_string(i),
                              i + 100U, 0U, &location)
                       .ok());
    }
    TEST_REQUIRE(log.Close().ok());
  }
  wiscdb::ValueLog log(directory.string(), options);
  TEST_REQUIRE(log.Open().ok());
  TEST_REQUIRE_EQ(log.recovery_report().records_recovered, std::uint64_t{8U});
  for (std::uint64_t i = 0U; i < 8U; ++i) {
    wiscdb::Location location;
    location.file_id = 0U;
    const std::string key = "r" + std::to_string(i);
    const std::string expected = "value-data-" + std::to_string(i);
    bool found = false;
    for (const auto& segment : log.Segments()) {
      TEST_REQUIRE(log
                       .ScanSegment(segment.file_id,
                                    [&](const wiscdb::ScannedRecord& record) {
                                      if (record.key == key) {
                                        location = record.location;
                                        found = true;
                                        return false;
                                      }
                                      return true;
                                    })
                       .ok());
      if (found) {
        break;
      }
    }
    TEST_REQUIRE(found);
    std::string value;
    TEST_REQUIRE(log.Read(location, &value).ok());
    TEST_REQUIRE_EQ(value, expected);
  }
}

TEST_CASE(VlogCrcCorruptionIsRejectedOrTruncated) {
  test::TempDir directory;
  wiscdb::VLogOptions options;
  options.segment_bytes = 2048U;

  std::string path;
  {
    wiscdb::ValueLog log(directory.string(), options);
    TEST_REQUIRE(log.Open().ok());
    wiscdb::Location location;
    TEST_REQUIRE(log.Append("crc-key", "crc-value", 1U, 0U, &location).ok());
    path = log.SegmentPath(log.active_file_id());
    TEST_REQUIRE(log.Close().ok());
  }

  {
    std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
    TEST_REQUIRE(file.is_open());
    const std::streamoff value_offset =
        static_cast<std::streamoff>(wiscdb::kVlogRecordHeaderSize + 7U);
    file.seekg(value_offset);
    char byte = 0;
    file.read(&byte, 1);
    TEST_REQUIRE(file.good());
    byte = static_cast<char>(byte ^ 0x5A);
    file.seekp(value_offset);
    file.write(&byte, 1);
    TEST_REQUIRE(file.good());
  }

  wiscdb::VLogOptions strict = options;
  strict.truncate_corrupt_tail = false;
  {
    wiscdb::ValueLog log(directory.string(), strict);
    TEST_CHECK_EQ(static_cast<int>(log.Open().code()),
                  static_cast<int>(wiscdb::StatusCode::kCorrupted));
  }

  wiscdb::ValueLog recovered(directory.string(), options);
  TEST_REQUIRE(recovered.Open().ok());
  TEST_CHECK(recovered.recovery_report().truncated);
  TEST_REQUIRE_EQ(recovered.recovery_report().records_recovered,
                  std::uint64_t{0U});
}
