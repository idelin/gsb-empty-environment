#ifndef WISCDB_VLOG_H_
#define WISCDB_VLOG_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "wiscdb/status.h"

namespace wiscdb {

inline constexpr std::uint32_t kVlogRecordMagic = 0x31474C56U;
inline constexpr std::uint16_t kVlogFormatVersion = 1U;
inline constexpr std::uint32_t kVlogRecordHeaderSize = 32U;
inline constexpr std::uint64_t kDefaultSegmentBytes = 16ULL * 1024ULL * 1024ULL;

enum class RecordFlag : std::uint16_t {
  kNone = 0U,
  kRelocated = 1U << 0U,
  kGcCopy = 1U << 1U,
};

inline constexpr std::uint16_t ToFlags(RecordFlag flag) noexcept {
  return static_cast<std::uint16_t>(flag);
}

struct VLogOptions {
  std::uint64_t segment_bytes = kDefaultSegmentBytes;
  bool sync_on_write = false;
  bool truncate_corrupt_tail = true;
};

struct Location {
  std::uint64_t file_id = 0U;
  std::uint64_t offset = 0U;
  std::uint32_t length = 0U;
  std::uint64_t seq_num = 0U;

  friend bool operator==(const Location& lhs, const Location& rhs) noexcept {
    return lhs.file_id == rhs.file_id && lhs.offset == rhs.offset &&
           lhs.length == rhs.length && lhs.seq_num == rhs.seq_num;
  }

  friend bool operator!=(const Location& lhs, const Location& rhs) noexcept {
    return !(lhs == rhs);
  }
};

struct SegmentInfo {
  std::uint64_t file_id = 0U;
  std::uint64_t file_bytes = 0U;
  std::uint64_t record_count = 0U;
  bool active = false;
};

struct RecoveryReport {
  std::uint64_t segments_found = 0U;
  std::uint64_t records_recovered = 0U;
  std::uint64_t bytes_truncated = 0U;
  bool truncated = false;
};

struct ScannedRecord {
  Location location;
  std::string_view key;
  std::string_view value;
  std::uint16_t flags = 0U;
  std::uint64_t record_bytes = 0U;
};

using RecordScanCallback = std::function<bool(const ScannedRecord&)>;

class ValueLog {
 public:
  explicit ValueLog(std::string directory, VLogOptions options = {});
  ~ValueLog();

  ValueLog(const ValueLog&) = delete;
  ValueLog& operator=(const ValueLog&) = delete;
  ValueLog(ValueLog&&) noexcept;
  ValueLog& operator=(ValueLog&&) noexcept;

  Status Open();
  Status Close();
  [[nodiscard]] bool is_open() const noexcept;

  Status Append(std::string_view key, std::string_view value,
                std::uint64_t seq_num, std::uint16_t flags,
                Location* location);

  Status Read(const Location& location, std::string* value,
              std::string* key = nullptr, std::uint16_t* flags = nullptr) const;

  Status ReadValue(const Location& location, std::string* value) const {
    return Read(location, value, nullptr, nullptr);
  }

  Status ScanSegment(std::uint64_t file_id,
                     const RecordScanCallback& callback) const;

  Status RemoveSegment(std::uint64_t file_id);

  [[nodiscard]] std::vector<SegmentInfo> Segments() const;
  [[nodiscard]] std::uint64_t active_file_id() const;
  [[nodiscard]] RecoveryReport recovery_report() const;
  [[nodiscard]] std::string SegmentPath(std::uint64_t file_id) const;
  Status Sync();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

[[nodiscard]] std::uint64_t VlogRecordBytes(std::size_t key_size,
                                            std::size_t value_size) noexcept;

}  // namespace wiscdb

#endif  // WISCDB_VLOG_H_
