#include "wiscdb/kv_store.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "meta_journal.h"

namespace wiscdb {
namespace detail {
namespace {

constexpr std::uint64_t kNoSequence = 0U;

std::string JoinPath(const std::string& directory, std::string_view name) {
  return (std::filesystem::path(directory) / std::string(name)).string();
}

}  // namespace

struct SegmentUsage {
  std::atomic<std::uint64_t> total_bytes{0U};
  std::atomic<std::uint64_t> dead_bytes{0U};
  std::atomic<std::uint64_t> ref_objects{0U};
};

struct RecordRef {
  mutable std::mutex mutex;
  Location location;
  std::uint64_t record_bytes = 0U;
  std::shared_ptr<SegmentUsage> usage;
  std::atomic<bool> is_current{false};
  std::atomic<bool> dead_accounted{false};

  RecordRef(Location loc, std::uint64_t bytes,
            std::shared_ptr<SegmentUsage> segment_usage)
      : location(loc), record_bytes(bytes), usage(std::move(segment_usage)) {
    if (usage) {
      usage->ref_objects.fetch_add(1U, std::memory_order_relaxed);
    }
  }

  ~RecordRef() {
    if (!is_current.load(std::memory_order_acquire)) {
      MarkDeadOnce();
    }
    if (usage) {
      usage->ref_objects.fetch_sub(1U, std::memory_order_relaxed);
    }
  }

  RecordRef(const RecordRef&) = delete;
  RecordRef& operator=(const RecordRef&) = delete;

  [[nodiscard]] Location GetLocation() const {
    std::lock_guard<std::mutex> lock(mutex);
    return location;
  }

  void MarkDeadOnce() noexcept {
    if (!dead_accounted.exchange(true, std::memory_order_acq_rel) &&
        usage) {
      usage->dead_bytes.fetch_add(record_bytes, std::memory_order_relaxed);
    }
  }

  void Retire() noexcept {
    is_current.store(false, std::memory_order_release);
    MarkDeadOnce();
  }

  bool Redirect(const Location& expected, const Location& replacement,
                std::shared_ptr<SegmentUsage> replacement_usage,
                std::uint64_t replacement_bytes, bool current) {
    std::lock_guard<std::mutex> lock(mutex);
    if (location != expected) {
      return false;
    }
    if (usage != replacement_usage) {
      if (usage) {
        usage->ref_objects.fetch_sub(1U, std::memory_order_relaxed);
      }
      if (replacement_usage) {
        replacement_usage->ref_objects.fetch_add(1U,
                                                 std::memory_order_relaxed);
      }
    }
    location = replacement;
    usage = std::move(replacement_usage);
    record_bytes = replacement_bytes;
    dead_accounted.store(false, std::memory_order_release);
    is_current.store(current, std::memory_order_release);
    return true;
  }
};

struct IndexEntry {
  std::uint64_t seq_num = 0U;
  std::string inline_value;
  std::shared_ptr<RecordRef> ref;
};

struct SnapshotEntry {
  std::uint64_t seq_num = 0U;
  std::string inline_value;
  std::shared_ptr<RecordRef> ref;
};

struct SnapshotState {
  std::uint64_t sequence = 0U;
  std::uint64_t epoch = 0U;
  std::unordered_map<std::string, SnapshotEntry> entries;
};

struct StoreCore : public std::enable_shared_from_this<StoreCore> {
  StoreCore(std::string dir, StoreOptions opts)
      : directory(std::move(dir)), options(opts) {}

  ~StoreCore() { (void)Close(); }

  std::string directory;
  StoreOptions options;
  std::atomic<bool> open{false};

  mutable std::shared_mutex lifecycle_mutex;
  mutable std::shared_mutex index_mutex;
  mutable std::mutex snapshot_mutex;
  mutable std::mutex write_mutex;
  mutable std::mutex gc_mutex;
  mutable std::mutex usage_mutex;

  std::unordered_map<std::string, IndexEntry> index;
  std::vector<std::weak_ptr<const SnapshotState>> snapshots;
  std::unordered_map<std::uint64_t, std::shared_ptr<SegmentUsage>> usage;
  std::atomic<std::uint64_t> next_sequence{1U};
  std::atomic<std::uint64_t> epoch{0U};

  std::unique_ptr<ValueLog> vlog;
  std::unique_ptr<MetaJournal> journal;

  std::mutex background_mutex;
  std::condition_variable background_cv;
  std::thread background_thread;
  bool background_stop = false;

  Status Open();
  Status Close();
  Status RebuildIndex(const std::vector<MetaEntry>& entries);
  Status Put(std::string_view key, std::string_view value,
             std::uint64_t* seq_num);
  Status Get(std::string_view key, std::string* value,
             std::uint64_t* seq_num) const;
  Status Delete(std::string_view key, std::uint64_t* seq_num);
  std::shared_ptr<Snapshot> CreateSnapshot();
  GCStats RunGC(bool force);
  Status StartBackgroundGC(std::chrono::milliseconds interval);
  void StopBackgroundGC();

  std::shared_ptr<SegmentUsage> GetOrCreateUsage(std::uint64_t file_id);
  void RecordAppended(const Location& location, std::uint64_t record_bytes);
  std::shared_ptr<RecordRef> MakeRef(
      const Location& location, std::uint64_t record_bytes,
      const std::shared_ptr<SegmentUsage>& segment_usage, bool current);
  std::vector<std::shared_ptr<const SnapshotState>>
  LiveSnapshotsLocked() const;
  bool HasLiveReference(const std::string& key, const Location& location,
                        std::shared_ptr<RecordRef>* candidate,
                        bool* was_current) const;
  bool HasReferenceToFile(std::uint64_t file_id) const;
  void PruneSnapshotsLocked();

  std::uint64_t ValueLogBytes() const;
  std::uint64_t IndexLogBytes() const;
  std::uint64_t InlineKeyCount() const;
  std::uint64_t LargeKeyCount() const;
  std::uint64_t NextSequence() const;
};

Status StoreCore::Open() {
  std::unique_lock<std::shared_mutex> lifecycle(lifecycle_mutex);
  if (open.load(std::memory_order_acquire)) {
    return Status::Ok();
  }

  std::error_code error;
  std::filesystem::create_directories(directory, error);
  if (error) {
    return Status::IoError("create store directory '" + directory +
                           "': " + error.message());
  }

  options.gc_min_dirty_percent =
      std::min<std::uint32_t>(options.gc_min_dirty_percent, 100U);

  auto new_vlog =
      std::make_unique<ValueLog>(directory, VLogOptions{options.segment_bytes,
                                                        options.sync_vlog,
                                                        true});
  Status status = new_vlog->Open();
  if (!status.ok()) {
    return status;
  }

  auto new_journal = std::make_unique<MetaJournal>(JoinPath(directory, "index.log"));
  std::vector<MetaEntry> entries;
  status = new_journal->Open(&entries);
  if (!status.ok()) {
    (void)new_vlog->Close();
    return status;
  }

  vlog = std::move(new_vlog);
  journal = std::move(new_journal);
  status = RebuildIndex(entries);
  if (!status.ok()) {
    (void)journal->Close();
    (void)vlog->Close();
    journal.reset();
    vlog.reset();
    return status;
  }
  epoch.fetch_add(1U, std::memory_order_release);
  open.store(true, std::memory_order_release);
  return Status::Ok();
}

Status StoreCore::Close() {
  StopBackgroundGC();
  Status result = Status::Ok();
  {
    std::unique_lock<std::shared_mutex> lifecycle(lifecycle_mutex);
    if (!open.load(std::memory_order_acquire)) {
      return Status::Ok();
    }
    open.store(false, std::memory_order_release);
    epoch.fetch_add(1U, std::memory_order_release);
    {
      std::lock_guard<std::mutex> snapshot_lock(snapshot_mutex);
      snapshots.clear();
    }
    if (journal) {
      Status status = journal->Close();
      if (!status.ok()) {
        result = status;
      }
    }
    if (vlog) {
      Status status = vlog->Close();
      if (!status.ok() && result.ok()) {
        result = status;
      }
    }
    journal.reset();
    vlog.reset();
  }
  StopBackgroundGC();
  return result;
}

Status StoreCore::RebuildIndex(const std::vector<MetaEntry>& entries) {
  enum class Kind {
    kMissing,
    kInline,
    kLarge,
    kDeleted,
  };
  struct Recovered {
    Kind kind = Kind::kMissing;
    std::uint64_t seq_num = 0U;
    std::string inline_value;
    Location location;
    std::uint16_t flags = 0U;
    bool seen = false;
  };

  std::unordered_map<std::string, Recovered> recovered;
  std::uint64_t max_sequence = 0U;

  const auto observe_sequence = [&max_sequence](std::uint64_t value) {
    max_sequence = std::max(max_sequence, value);
  };

  for (const MetaEntry& entry : entries) {
    observe_sequence(entry.seq_num);
    Recovered& current = recovered[entry.key];
    switch (entry.op) {
      case MetaOp::kPutInline:
        if (entry.seq_num >= current.seq_num) {
          current.kind = Kind::kInline;
          current.seq_num = entry.seq_num;
          current.inline_value = entry.inline_value;
          current.location = Location{};
          current.flags = 0U;
        }
        break;
      case MetaOp::kPutLarge:
        if (entry.seq_num >= current.seq_num) {
          current.kind = Kind::kLarge;
          current.seq_num = entry.seq_num;
          current.inline_value.clear();
          current.location = entry.location;
          current.location.seq_num = entry.seq_num;
          current.flags = entry.record_flags;
        }
        break;
      case MetaOp::kDelete:
        if (entry.seq_num >= current.seq_num) {
          current.kind = Kind::kDeleted;
          current.seq_num = entry.seq_num;
          current.inline_value.clear();
          current.location = Location{};
          current.flags = 0U;
        }
        break;
      case MetaOp::kRelocate:
        if (entry.seq_num == current.seq_num &&
            current.kind == Kind::kLarge) {
          current.location = entry.location;
          current.location.seq_num = entry.seq_num;
          current.flags = entry.record_flags;
        }
        break;
    }
  }

  const std::vector<SegmentInfo> segments = vlog->Segments();
  if (entries.empty()) {
    for (const SegmentInfo& segment : segments) {
      Status status = vlog->ScanSegment(
          segment.file_id, [&](const ScannedRecord& record) {
            observe_sequence(record.location.seq_num);
            Recovered& current = recovered[std::string(record.key)];
            if (record.location.seq_num >= current.seq_num) {
              current.kind = Kind::kLarge;
              current.seq_num = record.location.seq_num;
              current.location = record.location;
              current.flags = record.flags;
              current.inline_value.clear();
            }
            return true;
          });
      if (!status.ok()) {
        return status;
      }
    }
  }

  {
    std::lock_guard<std::mutex> usage_lock(usage_mutex);
    usage.clear();
    for (const SegmentInfo& segment : segments) {
      usage.emplace(segment.file_id, std::make_shared<SegmentUsage>());
    }
  }

  for (const SegmentInfo& segment : segments) {
    Status status = vlog->ScanSegment(
        segment.file_id, [&](const ScannedRecord& record) {
          observe_sequence(record.location.seq_num);
          const std::shared_ptr<SegmentUsage> segment_usage =
              GetOrCreateUsage(segment.file_id);
          segment_usage->total_bytes.fetch_add(record.record_bytes);
          const auto it = recovered.find(std::string(record.key));
          bool current = false;
          if (it != recovered.end() && it->second.kind == Kind::kLarge &&
              it->second.location == record.location) {
            it->second.seen = true;
            it->second.flags = record.flags;
            current = true;
          }
          if (!current) {
            segment_usage->dead_bytes.fetch_add(record.record_bytes);
          }
          return true;
        });
    if (!status.ok()) {
      return status;
    }
  }

  std::unordered_map<std::string, IndexEntry> rebuilt;
  for (auto& item : recovered) {
    Recovered& entry = item.second;
    if (entry.kind == Kind::kInline) {
      IndexEntry index_entry;
      index_entry.seq_num = entry.seq_num;
      index_entry.inline_value = std::move(entry.inline_value);
      rebuilt.emplace(item.first, std::move(index_entry));
    } else if (entry.kind == Kind::kLarge && entry.seen) {
      const auto usage_it = usage.find(entry.location.file_id);
      if (usage_it == usage.end()) {
        continue;
      }
      const std::uint64_t record_bytes =
          VlogRecordBytes(item.first.size(), entry.location.length);
      std::shared_ptr<RecordRef> ref =
          MakeRef(entry.location, record_bytes, usage_it->second, true);
      IndexEntry index_entry;
      index_entry.seq_num = entry.seq_num;
      index_entry.ref = std::move(ref);
      rebuilt.emplace(item.first, std::move(index_entry));
    }
  }

  {
    std::unique_lock<std::shared_mutex> index_lock(index_mutex);
    index = std::move(rebuilt);
  }
  if (max_sequence == std::numeric_limits<std::uint64_t>::max()) {
    return Status::Corruption("sequence number space is exhausted");
  }
  next_sequence.store(max_sequence + 1U, std::memory_order_release);
  return Status::Ok();
}

std::shared_ptr<SegmentUsage> StoreCore::GetOrCreateUsage(
    std::uint64_t file_id) {
  std::lock_guard<std::mutex> lock(usage_mutex);
  auto it = usage.find(file_id);
  if (it != usage.end()) {
    return it->second;
  }
  auto created = std::make_shared<SegmentUsage>();
  usage.emplace(file_id, created);
  return created;
}

void StoreCore::RecordAppended(const Location& location,
                               std::uint64_t record_bytes) {
  const std::shared_ptr<SegmentUsage> segment_usage =
      GetOrCreateUsage(location.file_id);
  segment_usage->total_bytes.fetch_add(record_bytes, std::memory_order_relaxed);
}

std::shared_ptr<RecordRef> StoreCore::MakeRef(
    const Location& location, std::uint64_t record_bytes,
    const std::shared_ptr<SegmentUsage>& segment_usage, bool current) {
  auto ref = std::make_shared<RecordRef>(location, record_bytes, segment_usage);
  ref->is_current.store(current, std::memory_order_release);
  return ref;
}

Status StoreCore::Put(std::string_view key, std::string_view value,
                      std::uint64_t* seq_num) {
  std::shared_lock<std::shared_mutex> lifecycle(lifecycle_mutex);
  if (!open.load(std::memory_order_acquire)) {
    return Status::Closed();
  }
  std::lock_guard<std::mutex> write_lock(write_mutex);
  const std::uint64_t sequence = next_sequence.fetch_add(1U);
  if (sequence == 0U) {
    return Status::Conflict("sequence number space is exhausted");
  }

  if (value.size() <= options.inline_threshold) {
    Status status = journal->AppendPutInline(key, value, sequence);
    if (!status.ok()) {
      return status;
    }
    if (options.sync_metadata) {
      status = journal->Sync();
      if (!status.ok()) {
        return status;
      }
    }
    {
      std::unique_lock<std::shared_mutex> index_lock(index_mutex);
      auto existing = index.find(std::string(key));
      if (existing != index.end() && existing->second.ref) {
        existing->second.ref->Retire();
      }
      IndexEntry entry;
      entry.seq_num = sequence;
      entry.inline_value.assign(value.data(), value.size());
      index[std::string(key)] = std::move(entry);
    }
  } else {
    Location location;
    Status status =
        vlog->Append(key, value, sequence, ToFlags(RecordFlag::kNone), &location);
    if (!status.ok()) {
      return status;
    }
    const std::uint64_t record_bytes =
        VlogRecordBytes(key.size(), value.size());
    RecordAppended(location, record_bytes);
    status = journal->AppendPutLarge(key, location, ToFlags(RecordFlag::kNone),
                                     sequence);
    if (!status.ok()) {
      return status;
    }
    if (options.sync_metadata) {
      status = journal->Sync();
      if (!status.ok()) {
        return status;
      }
    }
    const std::shared_ptr<SegmentUsage> segment_usage =
        GetOrCreateUsage(location.file_id);
    std::shared_ptr<RecordRef> ref =
        MakeRef(location, record_bytes, segment_usage, false);
    {
      std::unique_lock<std::shared_mutex> index_lock(index_mutex);
      auto existing = index.find(std::string(key));
      if (existing != index.end() && existing->second.ref) {
        existing->second.ref->Retire();
      }
      ref->is_current.store(true, std::memory_order_release);
      IndexEntry entry;
      entry.seq_num = sequence;
      entry.ref = std::move(ref);
      index[std::string(key)] = std::move(entry);
    }
  }
  if (seq_num != nullptr) {
    *seq_num = sequence;
  }
  return Status::Ok();
}

Status StoreCore::Get(std::string_view key, std::string* value,
                      std::uint64_t* seq_num) const {
  if (value == nullptr) {
    return Status::InvalidArgument("value output must not be null");
  }
  std::shared_lock<std::shared_mutex> lifecycle(lifecycle_mutex);
  if (!open.load(std::memory_order_acquire)) {
    return Status::Closed();
  }

  std::shared_ptr<RecordRef> ref;
  std::uint64_t sequence = 0U;
  {
    std::shared_lock<std::shared_mutex> index_lock(index_mutex);
    const auto it = index.find(std::string(key));
    if (it == index.end()) {
      return Status::NotFound();
    }
    sequence = it->second.seq_num;
    if (!it->second.ref) {
      *value = it->second.inline_value;
      if (seq_num != nullptr) {
        *seq_num = sequence;
      }
      return Status::Ok();
    }
    ref = it->second.ref;
  }

  std::lock_guard<std::mutex> ref_lock(ref->mutex);
  const Location location = ref->location;
  Status status = vlog->Read(location, value);
  if (!status.ok()) {
    return status;
  }
  if (seq_num != nullptr) {
    *seq_num = location.seq_num;
  }
  return Status::Ok();
}

Status StoreCore::Delete(std::string_view key, std::uint64_t* seq_num) {
  std::shared_lock<std::shared_mutex> lifecycle(lifecycle_mutex);
  if (!open.load(std::memory_order_acquire)) {
    return Status::Closed();
  }
  std::lock_guard<std::mutex> write_lock(write_mutex);
  const std::uint64_t sequence = next_sequence.fetch_add(1U);
  if (sequence == 0U) {
    return Status::Conflict("sequence number space is exhausted");
  }
  Status status = journal->AppendDelete(key, sequence);
  if (!status.ok()) {
    return status;
  }
  if (options.sync_metadata) {
    status = journal->Sync();
    if (!status.ok()) {
      return status;
    }
  }
  {
    std::unique_lock<std::shared_mutex> index_lock(index_mutex);
    const auto it = index.find(std::string(key));
    if (it != index.end()) {
      if (it->second.ref) {
        it->second.ref->Retire();
      }
      index.erase(it);
    }
  }
  if (seq_num != nullptr) {
    *seq_num = sequence;
  }
  return Status::Ok();
}

void StoreCore::PruneSnapshotsLocked() {
  snapshots.erase(
      std::remove_if(snapshots.begin(), snapshots.end(),
                     [](const std::weak_ptr<const SnapshotState>& weak) {
                       return weak.expired();
                     }),
      snapshots.end());
}

std::vector<std::shared_ptr<const SnapshotState>>
StoreCore::LiveSnapshotsLocked() const {
  std::vector<std::shared_ptr<const SnapshotState>> live;
  live.reserve(snapshots.size());
  for (const auto& weak : snapshots) {
    if (auto state = weak.lock()) {
      live.push_back(std::move(state));
    }
  }
  return live;
}

std::shared_ptr<Snapshot> StoreCore::CreateSnapshot() {
  std::shared_lock<std::shared_mutex> lifecycle(lifecycle_mutex);
  if (!open.load(std::memory_order_acquire)) {
    return nullptr;
  }
  auto state = std::make_shared<SnapshotState>();
  const std::uint64_t next = next_sequence.load(std::memory_order_acquire);
  state->sequence = next == 0U ? 0U : next - 1U;
  state->epoch = epoch.load(std::memory_order_acquire);
  {
    std::lock_guard<std::mutex> snapshot_lock(snapshot_mutex);
    std::shared_lock<std::shared_mutex> index_lock(index_mutex);
    state->entries.reserve(index.size());
    for (const auto& item : index) {
      SnapshotEntry entry;
      entry.seq_num = item.second.seq_num;
      entry.inline_value = item.second.inline_value;
      entry.ref = item.second.ref;
      state->entries.emplace(item.first, std::move(entry));
    }
    PruneSnapshotsLocked();
    snapshots.push_back(state);
  }
  return std::shared_ptr<Snapshot>(
      new Snapshot(shared_from_this(), std::move(state)));
}

bool StoreCore::HasLiveReference(const std::string& key,
                                 const Location& location,
                                 std::shared_ptr<RecordRef>* candidate,
                                 bool* was_current) const {
  *was_current = false;
  std::lock_guard<std::mutex> snapshot_lock(snapshot_mutex);
  const auto states = LiveSnapshotsLocked();
  std::shared_lock<std::shared_mutex> index_lock(index_mutex);
  const auto it = index.find(key);
  if (it != index.end() && it->second.ref &&
      it->second.ref->GetLocation() == location) {
    *candidate = it->second.ref;
    *was_current = true;
    return true;
  }
  for (const auto& state : states) {
    const auto snapshot_it = state->entries.find(key);
    if (snapshot_it != state->entries.end() && snapshot_it->second.ref &&
        snapshot_it->second.ref->GetLocation() == location) {
      *candidate = snapshot_it->second.ref;
      return true;
    }
  }
  return false;
}

bool StoreCore::HasReferenceToFile(std::uint64_t file_id) const {
  std::lock_guard<std::mutex> snapshot_lock(snapshot_mutex);
  const auto states = LiveSnapshotsLocked();
  std::shared_lock<std::shared_mutex> index_lock(index_mutex);
  for (const auto& item : index) {
    if (item.second.ref &&
        item.second.ref->GetLocation().file_id == file_id) {
      return true;
    }
  }
  for (const auto& state : states) {
    for (const auto& item : state->entries) {
      if (item.second.ref &&
          item.second.ref->GetLocation().file_id == file_id) {
        return true;
      }
    }
  }
  return false;
}

GCStats StoreCore::RunGC(bool force) {
  GCStats stats;
  std::shared_lock<std::shared_mutex> lifecycle(lifecycle_mutex);
  if (!open.load(std::memory_order_acquire)) {
    return stats;
  }
  std::lock_guard<std::mutex> gc_lock(gc_mutex);
  if (!open.load(std::memory_order_acquire)) {
    return stats;
  }

  struct Candidate {
    std::uint64_t file_id = 0U;
    std::uint64_t total_bytes = 0U;
    std::uint64_t dead_bytes = 0U;
    double dirty_ratio = 0.0;
  };

  std::vector<Candidate> candidates;
  const std::vector<SegmentInfo> segments = vlog->Segments();
  for (const SegmentInfo& segment : segments) {
    if (segment.active) {
      continue;
    }
    Candidate candidate;
    candidate.file_id = segment.file_id;
    {
      std::lock_guard<std::mutex> usage_lock(usage_mutex);
      const auto it = usage.find(segment.file_id);
      if (it != usage.end()) {
        candidate.total_bytes = it->second->total_bytes.load();
        candidate.dead_bytes = it->second->dead_bytes.load();
      }
    }
    if (candidate.total_bytes == 0U) {
      candidate.dirty_ratio = force ? 1.0 : 0.0;
    } else {
      candidate.dirty_ratio =
          static_cast<double>(candidate.dead_bytes) /
          static_cast<double>(candidate.total_bytes);
    }
    const double threshold =
        static_cast<double>(options.gc_min_dirty_percent) / 100.0;
    const bool eligible =
        force || (candidate.dead_bytes > 0U &&
                  candidate.dirty_ratio >= threshold);
    if (eligible) {
      candidates.push_back(candidate);
    }
  }
  std::sort(candidates.begin(), candidates.end(),
            [](const Candidate& lhs, const Candidate& rhs) {
              if (lhs.dirty_ratio != rhs.dirty_ratio) {
                return lhs.dirty_ratio > rhs.dirty_ratio;
              }
              return lhs.file_id < rhs.file_id;
            });
  if (options.gc_max_segments_per_run > 0U &&
      candidates.size() > options.gc_max_segments_per_run) {
    candidates.resize(options.gc_max_segments_per_run);
  }
  stats.candidate_segments = static_cast<std::uint64_t>(candidates.size());

  for (const Candidate& candidate : candidates) {
    const std::uint64_t file_id = candidate.file_id;
    bool aborted = false;
    Status process_status = Status::Ok();

    Status scan_status = vlog->ScanSegment(
        file_id, [&](const ScannedRecord& record) {
          ++stats.records_scanned;
          const std::string key(record.key);
          const Location old_location = record.location;
          std::shared_ptr<RecordRef> candidate_ref;
          bool was_current = false;
          if (!HasLiveReference(key, old_location, &candidate_ref,
                                &was_current)) {
            ++stats.dead_records;
            return true;
          }

          const std::uint16_t flags =
              static_cast<std::uint16_t>(
                  record.flags |
                  ToFlags(RecordFlag::kRelocated) |
                  ToFlags(RecordFlag::kGcCopy));
          Location new_location;
          process_status =
              vlog->Append(record.key, record.value, old_location.seq_num,
                           flags, &new_location);
          if (!process_status.ok()) {
            aborted = true;
            return false;
          }
          const std::uint64_t new_bytes =
              VlogRecordBytes(record.key.size(), record.value.size());
          RecordAppended(new_location, new_bytes);
          const std::shared_ptr<SegmentUsage> new_usage =
              GetOrCreateUsage(new_location.file_id);

          process_status = journal->AppendRelocate(
              key, new_location, flags, old_location.seq_num);
          if (!process_status.ok()) {
            new_usage->dead_bytes.fetch_add(new_bytes);
            aborted = true;
            return false;
          }

          bool cas_success = false;
          bool snapshot_reference = false;
          {
            std::lock_guard<std::mutex> snapshot_lock(snapshot_mutex);
            const auto states = LiveSnapshotsLocked();
            std::unique_lock<std::shared_mutex> index_lock(index_mutex);

            const auto current_it = index.find(key);
            if (current_it != index.end() && current_it->second.ref) {
              if (current_it->second.ref->Redirect(
                      old_location, new_location, new_usage, new_bytes, true)) {
                cas_success = true;
              } else if (was_current) {
                ++stats.cas_conflicts;
              }
            } else if (was_current) {
              ++stats.cas_conflicts;
            }

            std::unordered_set<RecordRef*> redirected;
            for (const auto& state : states) {
              const auto snapshot_it = state->entries.find(key);
              if (snapshot_it == state->entries.end() ||
                  !snapshot_it->second.ref) {
                continue;
              }
              RecordRef* raw = snapshot_it->second.ref.get();
              if (!redirected.insert(raw).second) {
                continue;
              }
              if (snapshot_it->second.ref->GetLocation() == old_location) {
                snapshot_reference = true;
                (void)snapshot_it->second.ref->Redirect(
                    old_location, new_location, new_usage, new_bytes, false);
              }
            }
            if (candidate_ref &&
                redirected.insert(candidate_ref.get()).second) {
              if (candidate_ref->GetLocation() == old_location) {
                if (candidate_ref->Redirect(old_location, new_location,
                                            new_usage, new_bytes, false)) {
                  snapshot_reference = true;
                }
              }
            }
          }

          ++stats.records_relocated;
          stats.bytes_relocated += new_bytes;
          if (!cas_success && !snapshot_reference && candidate_ref) {
            candidate_ref->MarkDeadOnce();
          }
          return true;
        });
    if (!scan_status.ok()) {
      ++stats.deferred_segments;
      continue;
    }
    if (aborted) {
      ++stats.deferred_segments;
      continue;
    }

    Status sync_vlog = vlog->Sync();
    Status sync_journal = journal->Sync();
    bool ref_objects_outstanding = false;
    {
      std::lock_guard<std::mutex> usage_lock(usage_mutex);
      const auto it = usage.find(file_id);
      if (it != usage.end()) {
        ref_objects_outstanding =
            it->second->ref_objects.load(std::memory_order_acquire) != 0U;
      }
    }
    if (!sync_vlog.ok() || !sync_journal.ok() ||
        HasReferenceToFile(file_id) || ref_objects_outstanding) {
      ++stats.deferred_segments;
      continue;
    }

    std::uint64_t file_bytes = 0U;
    for (const SegmentInfo& info : vlog->Segments()) {
      if (info.file_id == file_id) {
        file_bytes = info.file_bytes;
        break;
      }
    }
    Status remove_status = vlog->RemoveSegment(file_id);
    if (!remove_status.ok()) {
      ++stats.deferred_segments;
      continue;
    }
    {
      std::lock_guard<std::mutex> usage_lock(usage_mutex);
      usage.erase(file_id);
    }
    ++stats.segments_scanned;
    ++stats.segments_removed;
    stats.bytes_reclaimed += file_bytes;
  }
  return stats;
}

Status StoreCore::StartBackgroundGC(std::chrono::milliseconds interval) {
  std::lock_guard<std::mutex> lock(background_mutex);
  if (!open.load(std::memory_order_acquire)) {
    return Status::Closed();
  }
  if (background_thread.joinable()) {
    return Status::Ok();
  }
  if (interval.count() <= 0) {
    interval = std::chrono::milliseconds(1);
  }
  background_stop = false;
  background_thread = std::thread([this, interval]() {
    std::unique_lock<std::mutex> wait_lock(background_mutex);
    while (!background_stop) {
      if (background_cv.wait_for(wait_lock, interval,
                                 [this]() { return background_stop; })) {
        break;
      }
      wait_lock.unlock();
      (void)RunGC(false);
      wait_lock.lock();
    }
  });
  return Status::Ok();
}

void StoreCore::StopBackgroundGC() {
  {
    std::lock_guard<std::mutex> lock(background_mutex);
    background_stop = true;
  }
  background_cv.notify_all();
  std::thread to_join;
  {
    std::lock_guard<std::mutex> lock(background_mutex);
    if (background_thread.joinable()) {
      to_join = std::move(background_thread);
    }
  }
  if (to_join.joinable()) {
    to_join.join();
  }
}

std::uint64_t StoreCore::ValueLogBytes() const {
  std::uint64_t total = 0U;
  for (const SegmentInfo& segment : vlog->Segments()) {
    total += segment.file_bytes;
  }
  return total;
}

std::uint64_t StoreCore::IndexLogBytes() const {
  return journal ? journal->file_bytes() : 0U;
}

std::uint64_t StoreCore::InlineKeyCount() const {
  std::shared_lock<std::shared_mutex> lock(index_mutex);
  std::uint64_t count = 0U;
  for (const auto& item : index) {
    if (!item.second.ref) {
      ++count;
    }
  }
  return count;
}

std::uint64_t StoreCore::LargeKeyCount() const {
  std::shared_lock<std::shared_mutex> lock(index_mutex);
  std::uint64_t count = 0U;
  for (const auto& item : index) {
    if (item.second.ref) {
      ++count;
    }
  }
  return count;
}

std::uint64_t StoreCore::NextSequence() const {
  return next_sequence.load(std::memory_order_acquire);
}

}  // namespace detail

Snapshot::Snapshot(std::shared_ptr<detail::StoreCore> core,
                   std::shared_ptr<const detail::SnapshotState> state) noexcept
    : core_(std::move(core)), state_(std::move(state)) {}

Snapshot::~Snapshot() = default;

Status Snapshot::Get(std::string_view key, std::string* value,
                     std::uint64_t* seq_num) const {
  if (value == nullptr) {
    return Status::InvalidArgument("value output must not be null");
  }
  if (!core_ || !state_) {
    return Status::Closed("snapshot is detached");
  }
  std::shared_lock<std::shared_mutex> lifecycle(core_->lifecycle_mutex);
  if (!core_->open.load(std::memory_order_acquire)) {
    return Status::Closed();
  }
  if (state_->epoch != core_->epoch.load(std::memory_order_acquire)) {
    return Status::Closed("snapshot belongs to a closed store instance");
  }
  const auto it = state_->entries.find(std::string(key));
  if (it == state_->entries.end()) {
    return Status::NotFound();
  }
  if (!it->second.ref) {
    *value = it->second.inline_value;
    if (seq_num != nullptr) {
      *seq_num = it->second.seq_num;
    }
    return Status::Ok();
  }
  const std::shared_ptr<detail::RecordRef>& ref = it->second.ref;
  std::lock_guard<std::mutex> ref_lock(ref->mutex);
  const Location location = ref->location;
  Status status = core_->vlog->Read(location, value);
  if (!status.ok()) {
    return status;
  }
  if (seq_num != nullptr) {
    *seq_num = location.seq_num;
  }
  return Status::Ok();
}

bool Snapshot::Contains(std::string_view key) const {
  return state_ && state_->entries.find(std::string(key)) !=
                       state_->entries.end();
}

std::size_t Snapshot::size() const noexcept {
  return state_ ? state_->entries.size() : 0U;
}

std::uint64_t Snapshot::sequence() const noexcept {
  return state_ ? state_->sequence : 0U;
}

KVStore::KVStore(std::string directory, StoreOptions options)
    : core_(std::make_shared<detail::StoreCore>(std::move(directory),
                                                options)) {}

KVStore::~KVStore() {
  if (core_) {
    (void)core_->Close();
  }
}

KVStore::KVStore(KVStore&&) noexcept = default;
KVStore& KVStore::operator=(KVStore&&) noexcept = default;

Status KVStore::Open() { return core_->Open(); }

Status KVStore::Close() { return core_->Close(); }

bool KVStore::is_open() const noexcept {
  return core_ && core_->open.load(std::memory_order_acquire);
}

Status KVStore::Put(std::string_view key, std::string_view value,
                    std::uint64_t* seq_num) {
  if (!core_) {
    return Status::Closed();
  }
  return core_->Put(key, value, seq_num);
}

Status KVStore::Get(std::string_view key, std::string* value,
                    std::uint64_t* seq_num) const {
  if (!core_) {
    return Status::Closed();
  }
  return core_->Get(key, value, seq_num);
}

Status KVStore::Delete(std::string_view key, std::uint64_t* seq_num) {
  if (!core_) {
    return Status::Closed();
  }
  return core_->Delete(key, seq_num);
}

std::shared_ptr<Snapshot> KVStore::CreateSnapshot() const {
  if (!core_) {
    return nullptr;
  }
  return core_->CreateSnapshot();
}

GCStats KVStore::RunGC(bool force) {
  if (!core_) {
    return GCStats{};
  }
  return core_->RunGC(force);
}

Status KVStore::StartBackgroundGC(std::chrono::milliseconds interval) {
  if (!core_) {
    return Status::Closed();
  }
  return core_->StartBackgroundGC(interval);
}

void KVStore::StopBackgroundGC() {
  if (core_) {
    core_->StopBackgroundGC();
  }
}

std::vector<SegmentInfo> KVStore::Segments() const {
  if (!core_ || !core_->vlog) {
    return {};
  }
  return core_->vlog->Segments();
}

std::uint64_t KVStore::ValueLogBytes() const {
  if (!core_ || !core_->vlog) {
    return 0U;
  }
  return core_->ValueLogBytes();
}

std::uint64_t KVStore::IndexLogBytes() const {
  if (!core_) {
    return 0U;
  }
  return core_->IndexLogBytes();
}

std::uint64_t KVStore::inline_key_count() const {
  return core_ ? core_->InlineKeyCount() : 0U;
}

std::uint64_t KVStore::large_key_count() const {
  return core_ ? core_->LargeKeyCount() : 0U;
}

std::uint64_t KVStore::next_sequence() const {
  return core_ ? core_->NextSequence() : 0U;
}

RecoveryReport KVStore::vlog_recovery_report() const {
  if (!core_ || !core_->vlog) {
    return RecoveryReport{};
  }
  return core_->vlog->recovery_report();
}

StoreOptions KVStore::options() const {
  return core_ ? core_->options : StoreOptions{};
}

Status KVStore::Sync() {
  if (!core_) {
    return Status::Closed();
  }
  std::shared_lock<std::shared_mutex> lifecycle(core_->lifecycle_mutex);
  if (!core_->open.load(std::memory_order_acquire)) {
    return Status::Closed();
  }
  std::lock_guard<std::mutex> write_lock(core_->write_mutex);
  Status vlog_status = core_->vlog->Sync();
  Status journal_status = core_->journal->Sync();
  return vlog_status.ok() ? journal_status : vlog_status;
}

}  // namespace wiscdb
