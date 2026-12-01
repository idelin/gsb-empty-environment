#ifndef WISCDB_META_JOURNAL_H_
#define WISCDB_META_JOURNAL_H_

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "wiscdb/status.h"
#include "wiscdb/vlog.h"

namespace wiscdb {
namespace detail {

enum class MetaOp : std::uint8_t {
  kPutInline = 1U,
  kPutLarge = 2U,
  kDelete = 3U,
  kRelocate = 4U,
};

struct MetaEntry {
  MetaOp op = MetaOp::kDelete;
  std::uint64_t seq_num = 0U;
  std::string key;
  std::string inline_value;
  Location location;
  std::uint16_t record_flags = 0U;
};

class MetaJournal {
 public:
  explicit MetaJournal(std::string path);
  ~MetaJournal();

  MetaJournal(const MetaJournal&) = delete;
  MetaJournal& operator=(const MetaJournal&) = delete;

  Status Open(std::vector<MetaEntry>* recovered_entries);
  Status Close();
  [[nodiscard]] bool is_open() const;

  Status AppendPutInline(std::string_view key, std::string_view value,
                         std::uint64_t seq_num);
  Status AppendPutLarge(std::string_view key, const Location& location,
                        std::uint16_t flags, std::uint64_t seq_num);
  Status AppendDelete(std::string_view key, std::uint64_t seq_num);
  Status AppendRelocate(std::string_view key, const Location& location,
                        std::uint16_t flags, std::uint64_t seq_num);
  Status Sync();

  [[nodiscard]] std::uint64_t record_count() const;
  [[nodiscard]] std::uint64_t truncated_bytes() const;
  [[nodiscard]] std::uint64_t file_bytes() const;

 private:
  Status AppendRecord(MetaOp op, std::string_view key,
                      std::string_view payload, std::uint64_t seq_num,
                      std::uint16_t flags);

  mutable std::mutex mutex_;
  std::string path_;
  int fd_ = -1;
  std::uint64_t size_bytes_ = 0U;
  std::uint64_t record_count_ = 0U;
  std::uint64_t truncated_bytes_ = 0U;
};

}  // namespace detail
}  // namespace wiscdb

#endif  // WISCDB_META_JOURNAL_H_
