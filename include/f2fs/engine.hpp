#ifndef F2FS_ENGINE_HPP
#define F2FS_ENGINE_HPP

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace f2fs {

using blkaddr_t = std::uint32_t;
using nid_t = std::uint32_t;
using segno_t = std::uint32_t;

constexpr std::uint32_t kBlockSize = 4096U;
constexpr std::uint32_t kBlocksPerSegment = 512U;
constexpr std::uint32_t kStreamCount = 6U;
constexpr std::uint32_t kMaxSegments = 0x007FFFFFU;

constexpr blkaddr_t kInvalidBlkaddr = 0xFFFFFFFFU;
constexpr nid_t kInvalidNid = 0xFFFFFFFFU;
constexpr segno_t kInvalidSegno = 0xFFFFFFFFU;

using SegmentBitmap = std::bitset<kBlocksPerSegment>;

enum class StreamKind : std::uint8_t { Data = 0, Node = 1 };

enum class Temperature : std::uint8_t { Hot = 0, Warm = 1, Cold = 2 };

enum class StreamId : std::uint8_t {
  HotData = 0,
  WarmData = 1,
  ColdData = 2,
  HotNode = 3,
  WarmNode = 4,
  ColdNode = 5
};

enum class GcPolicy : std::uint8_t { Greedy = 0, CostBenefit = 1 };

enum class Status : std::uint8_t {
  Ok = 0,
  InvalidArgument,
  NotFound,
  NoSpace,
  NoVictim,
  Corrupted
};

constexpr StreamKind stream_kind(StreamId id) {
  return static_cast<std::uint8_t>(id) < 3U ? StreamKind::Data : StreamKind::Node;
}

constexpr Temperature stream_temperature(StreamId id) {
  switch (id) {
    case StreamId::HotData:
    case StreamId::HotNode:
      return Temperature::Hot;
    case StreamId::WarmData:
    case StreamId::WarmNode:
      return Temperature::Warm;
    case StreamId::ColdData:
    case StreamId::ColdNode:
      return Temperature::Cold;
  }
  return Temperature::Cold;
}

constexpr std::size_t stream_index(StreamId id) {
  return static_cast<std::size_t>(id);
}

struct Config {
  std::uint32_t segment_count = 32U;
  std::uint32_t max_nids = 8192U;
  std::uint32_t lfs_free_segment_threshold = 4U;
  bool enable_foreground_gc = true;
};

struct NatEntry {
  blkaddr_t blkaddr = kInvalidBlkaddr;
  std::uint32_t version = 0U;
  bool valid = false;
};

struct SsaEntry {
  nid_t nid = kInvalidNid;
  std::uint16_t ofs_in_node = 0U;
  bool valid = false;
};

struct SegmentInfo {
  segno_t segno = kInvalidSegno;
  std::uint32_t vblocks = 0U;
  std::uint32_t ckpt_vblocks = 0U;
  std::uint64_t age = 0U;
  StreamKind kind = StreamKind::Data;
  Temperature temperature = Temperature::Cold;
  bool kind_assigned = false;
  bool is_current = false;
  bool is_free_safe = false;
};

struct StreamInfo {
  StreamId id = StreamId::HotData;
  segno_t segno = kInvalidSegno;
  std::uint32_t next_offset = 0U;
  bool active = false;
};

struct WriteResult {
  Status status = Status::Ok;
  blkaddr_t blkaddr = kInvalidBlkaddr;
  segno_t segno = kInvalidSegno;
  std::uint32_t offset = 0U;
};

struct GcResult {
  Status status = Status::Ok;
  segno_t victim = kInvalidSegno;
  segno_t target = kInvalidSegno;
  std::uint32_t migrated = 0U;
};

struct Stats {
  std::uint64_t lfs_allocations = 0U;
  std::uint64_t ssr_allocations = 0U;
  std::uint64_t gc_runs = 0U;
  std::uint64_t gc_migrated_blocks = 0U;
  std::uint64_t ssr_protected_skips = 0U;
  std::uint64_t checkpoints = 0U;
  std::uint32_t free_segments = 0U;
  std::uint32_t partial_segments = 0U;
  std::uint32_t full_segments = 0U;
};

class Engine {
 public:
  struct ConsistencyReport {
    bool ok = true;
    std::string detail;
  };

  explicit Engine(Config config = Config{});
  ~Engine();

  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;
  Engine(Engine&&) = delete;
  Engine& operator=(Engine&&) = delete;

  WriteResult write_block(nid_t nid, std::uint16_t ofs_in_node, StreamId stream,
                          std::uint64_t payload);
  Status free_nid(nid_t nid);
  std::optional<std::uint64_t> read_payload(nid_t nid) const;

  Status checkpoint();
  Status recover();

  GcResult run_gc(GcPolicy policy);
  Status select_gc_victim(GcPolicy policy, segno_t* victim) const;
  double gc_score(segno_t segno, GcPolicy policy) const;

  Status close_stream(StreamId stream);
  StreamInfo stream_info(StreamId stream) const;
  std::optional<SegmentInfo> segment_info(segno_t segno) const;

  std::optional<NatEntry> nat_entry(nid_t nid) const;
  std::optional<SsaEntry> ssa_entry(blkaddr_t blkaddr) const;
  std::optional<std::uint64_t> block_payload(blkaddr_t blkaddr) const;
  std::optional<SegmentBitmap> cur_valid_map(segno_t segno) const;
  std::optional<SegmentBitmap> ckpt_valid_map(segno_t segno) const;

  bool is_block_valid(blkaddr_t blkaddr) const;
  bool is_block_free_for_allocation(blkaddr_t blkaddr) const;

  std::uint32_t segment_count() const;
  std::uint32_t total_blocks() const;
  std::uint32_t free_segment_count() const;
  std::uint64_t epoch() const;
  Stats stats() const;

  ConsistencyReport verify_consistency() const;

 private:
  struct SegmentEntry {
    SegmentBitmap cur_valid;
    SegmentBitmap ckpt_valid;
    std::uint32_t vblocks = 0U;
    std::uint32_t ckpt_vblocks = 0U;
    std::uint64_t mtime = 0U;
    StreamKind kind = StreamKind::Data;
    Temperature temperature = Temperature::Cold;
    bool kind_assigned = false;
  };

  struct StreamState {
    segno_t segno = kInvalidSegno;
    std::uint32_t next_offset = 0U;
    bool active = false;
  };

  struct Snapshot {
    std::vector<SegmentEntry> segments;
    std::vector<NatEntry> nat;
    std::vector<SsaEntry> ssa;
    std::array<StreamState, kStreamCount> streams{};
    std::unordered_map<blkaddr_t, std::uint64_t> payload;
    std::set<segno_t> free_segments;
    std::uint64_t epoch = 0U;
    bool valid = false;
  };

  WriteResult write_block_locked(nid_t nid, std::uint16_t ofs_in_node, StreamId stream,
                                 std::uint64_t payload);
  Status allocate_block_locked(StreamId stream, blkaddr_t* out);
  Status bind_lfs_locked(StreamId stream, blkaddr_t* out);
  Status bind_ssr_locked(StreamId stream, blkaddr_t* out);
  segno_t find_ssr_segment_locked(StreamId stream, std::uint32_t* offset);
  bool find_free_offset_locked(segno_t segno, std::uint32_t start, std::uint32_t* offset);
  void invalidate_block_locked(blkaddr_t blkaddr);
  void refresh_free_locked(segno_t segno);
  bool is_current_locked(segno_t segno) const;

  Status checkpoint_locked();
  void save_snapshot_locked();

  GcResult gc_locked(GcPolicy policy);
  segno_t select_victim_locked(GcPolicy policy) const;
  bool is_victim_candidate_locked(segno_t segno) const;
  double gc_score_locked(segno_t segno, GcPolicy policy) const;

  std::uint32_t total_blocks_locked() const;
  bool blkaddr_in_range_locked(blkaddr_t blkaddr) const;

  Config config_;
  std::vector<SegmentEntry> segments_;
  std::vector<NatEntry> nat_;
  std::vector<SsaEntry> ssa_;
  std::array<StreamState, kStreamCount> streams_{};
  std::unordered_map<blkaddr_t, std::uint64_t> payload_;
  std::set<segno_t> free_segments_;
  Snapshot snapshot_;
  std::uint64_t epoch_ = 0U;
  Stats stats_{};
  mutable std::mutex mutex_;
};

}  // namespace f2fs

#endif  // F2FS_ENGINE_HPP
