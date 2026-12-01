#ifndef WISCDB_KV_STORE_H_
#define WISCDB_KV_STORE_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "wiscdb/status.h"
#include "wiscdb/vlog.h"

namespace wiscdb {
namespace detail {
struct StoreCore;
struct SnapshotState;
}  // namespace detail

struct StoreOptions {
  std::uint64_t inline_threshold = 1024U;
  std::uint64_t segment_bytes = kDefaultSegmentBytes;

  std::uint32_t gc_min_dirty_percent = 50U;
  std::size_t gc_max_segments_per_run = 4U;

  bool sync_vlog = false;
  bool sync_metadata = false;
};

struct GCStats {
  std::uint64_t candidate_segments = 0U;
  std::uint64_t segments_scanned = 0U;
  std::uint64_t segments_removed = 0U;
  std::uint64_t records_scanned = 0U;
  std::uint64_t records_relocated = 0U;
  std::uint64_t dead_records = 0U;
  std::uint64_t bytes_relocated = 0U;
  std::uint64_t bytes_reclaimed = 0U;
  std::uint64_t cas_conflicts = 0U;
  std::uint64_t deferred_segments = 0U;
};

class Snapshot {
 public:
  ~Snapshot();

  Snapshot(const Snapshot&) = delete;
  Snapshot& operator=(const Snapshot&) = delete;

  Status Get(std::string_view key, std::string* value,
             std::uint64_t* seq_num = nullptr) const;
  [[nodiscard]] bool Contains(std::string_view key) const;
  [[nodiscard]] std::size_t size() const noexcept;
  [[nodiscard]] std::uint64_t sequence() const noexcept;

 private:
  friend class KVStore;
  friend struct detail::StoreCore;

  Snapshot(std::shared_ptr<detail::StoreCore> core,
           std::shared_ptr<const detail::SnapshotState> state) noexcept;

  std::shared_ptr<detail::StoreCore> core_;
  std::shared_ptr<const detail::SnapshotState> state_;
};

class KVStore {
 public:
  explicit KVStore(std::string directory, StoreOptions options = {});
  ~KVStore();

  KVStore(const KVStore&) = delete;
  KVStore& operator=(const KVStore&) = delete;
  KVStore(KVStore&&) noexcept;
  KVStore& operator=(KVStore&&) noexcept;

  Status Open();
  Status Close();
  [[nodiscard]] bool is_open() const noexcept;

  Status Put(std::string_view key, std::string_view value,
             std::uint64_t* seq_num = nullptr);
  Status Get(std::string_view key, std::string* value,
             std::uint64_t* seq_num = nullptr) const;
  Status Delete(std::string_view key, std::uint64_t* seq_num = nullptr);

  [[nodiscard]] std::shared_ptr<Snapshot> CreateSnapshot() const;

  GCStats RunGC(bool force = false);

  Status StartBackgroundGC(
      std::chrono::milliseconds interval = std::chrono::milliseconds(1000));
  void StopBackgroundGC();

  [[nodiscard]] std::vector<SegmentInfo> Segments() const;
  [[nodiscard]] std::uint64_t ValueLogBytes() const;
  [[nodiscard]] std::uint64_t IndexLogBytes() const;
  [[nodiscard]] std::uint64_t inline_key_count() const;
  [[nodiscard]] std::uint64_t large_key_count() const;
  [[nodiscard]] std::uint64_t next_sequence() const;
  [[nodiscard]] RecoveryReport vlog_recovery_report() const;
  [[nodiscard]] StoreOptions options() const;

  Status Sync();

 private:
  std::shared_ptr<detail::StoreCore> core_;
};

}  // namespace wiscdb

#endif  // WISCDB_KV_STORE_H_
