#include "f2fs/engine.hpp"

#include <cstddef>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace f2fs {
namespace {

std::size_t bitmap_index(std::uint32_t offset) {
  return static_cast<std::size_t>(offset);
}

segno_t segment_of(blkaddr_t blkaddr) {
  return static_cast<segno_t>(blkaddr / kBlocksPerSegment);
}

std::uint32_t offset_in_segment(blkaddr_t blkaddr) {
  return static_cast<std::uint32_t>(blkaddr % kBlocksPerSegment);
}

blkaddr_t make_blkaddr(segno_t segno, std::uint32_t offset) {
  return static_cast<blkaddr_t>(static_cast<std::uint64_t>(segno) * kBlocksPerSegment +
                                static_cast<std::uint64_t>(offset));
}

bool valid_stream_id(StreamId id) {
  return static_cast<std::uint8_t>(id) < kStreamCount;
}

bool valid_policy(GcPolicy policy) {
  return policy == GcPolicy::Greedy || policy == GcPolicy::CostBenefit;
}

}  // namespace

Engine::Engine(Config config) : config_(config) {
  if (config_.segment_count == 0U || config_.max_nids == 0U) {
    throw std::invalid_argument("f2fs::Engine requires non-zero segment_count and max_nids");
  }
  if (config_.segment_count > kMaxSegments) {
    throw std::invalid_argument("f2fs::Engine segment_count exceeds addressable range");
  }

  segments_.resize(static_cast<std::size_t>(config_.segment_count));
  nat_.assign(static_cast<std::size_t>(config_.max_nids), NatEntry{});
  ssa_.assign(static_cast<std::size_t>(config_.segment_count) * kBlocksPerSegment, SsaEntry{});

  for (segno_t segno = 0U; segno < config_.segment_count; ++segno) {
    free_segments_.insert(segno);
  }
  epoch_ = 0U;
  save_snapshot_locked();
}

Engine::~Engine() = default;

std::uint32_t Engine::total_blocks_locked() const {
  return static_cast<std::uint32_t>(ssa_.size());
}

bool Engine::blkaddr_in_range_locked(blkaddr_t blkaddr) const {
  return blkaddr < total_blocks_locked();
}

WriteResult Engine::write_block(nid_t nid, std::uint16_t ofs_in_node, StreamId stream,
                                std::uint64_t payload) {
  std::lock_guard<std::mutex> lock(mutex_);
  return write_block_locked(nid, ofs_in_node, stream, payload);
}

WriteResult Engine::write_block_locked(nid_t nid, std::uint16_t ofs_in_node, StreamId stream,
                                       std::uint64_t payload) {
  WriteResult result;
  if (nid >= config_.max_nids || !valid_stream_id(stream)) {
    result.status = Status::InvalidArgument;
    return result;
  }

  blkaddr_t blkaddr = kInvalidBlkaddr;
  const Status alloc_status = allocate_block_locked(stream, &blkaddr);
  if (alloc_status != Status::Ok) {
    result.status = alloc_status;
    return result;
  }

  const segno_t segno = segment_of(blkaddr);
  const std::uint32_t offset = offset_in_segment(blkaddr);
  SegmentEntry& entry = segments_[static_cast<std::size_t>(segno)];
  if (entry.cur_valid.test(bitmap_index(offset))) {
    result.status = Status::Corrupted;
    return result;
  }

  NatEntry& nat = nat_[static_cast<std::size_t>(nid)];
  if (nat.valid && nat.blkaddr != kInvalidBlkaddr) {
    invalidate_block_locked(nat.blkaddr);
  }

  entry.cur_valid.set(bitmap_index(offset));
  ++entry.vblocks;
  entry.mtime = epoch_;

  ssa_[static_cast<std::size_t>(blkaddr)] = SsaEntry{nid, ofs_in_node, true};
  payload_[blkaddr] = payload;

  nat.blkaddr = blkaddr;
  ++nat.version;
  nat.valid = true;

  refresh_free_locked(segno);

  result.status = Status::Ok;
  result.blkaddr = blkaddr;
  result.segno = segno;
  result.offset = offset;
  return result;
}

Status Engine::free_nid(nid_t nid) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (nid >= config_.max_nids) {
    return Status::InvalidArgument;
  }

  NatEntry& nat = nat_[static_cast<std::size_t>(nid)];
  if (!nat.valid) {
    return Status::NotFound;
  }

  if (nat.blkaddr != kInvalidBlkaddr) {
    invalidate_block_locked(nat.blkaddr);
  }
  nat.blkaddr = kInvalidBlkaddr;
  nat.valid = false;
  ++nat.version;
  return Status::Ok;
}

std::optional<std::uint64_t> Engine::read_payload(nid_t nid) const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (nid >= config_.max_nids) {
    return std::nullopt;
  }
  const NatEntry& nat = nat_[static_cast<std::size_t>(nid)];
  if (!nat.valid || nat.blkaddr == kInvalidBlkaddr) {
    return std::nullopt;
  }
  const auto it = payload_.find(nat.blkaddr);
  if (it == payload_.end()) {
    return std::nullopt;
  }
  return it->second;
}

void Engine::invalidate_block_locked(blkaddr_t blkaddr) {
  if (!blkaddr_in_range_locked(blkaddr)) {
    return;
  }

  const segno_t segno = segment_of(blkaddr);
  const std::uint32_t offset = offset_in_segment(blkaddr);
  SegmentEntry& entry = segments_[static_cast<std::size_t>(segno)];
  const std::size_t index = bitmap_index(offset);

  if (entry.cur_valid.test(index)) {
    entry.cur_valid.reset(index);
    if (entry.vblocks > 0U) {
      --entry.vblocks;
    }
  }

  ssa_[static_cast<std::size_t>(blkaddr)] = SsaEntry{};
  if (!entry.ckpt_valid.test(index)) {
    payload_.erase(blkaddr);
  }
  refresh_free_locked(segno);
}

bool Engine::find_free_offset_locked(segno_t segno, std::uint32_t start,
                                     std::uint32_t* offset) {
  const SegmentEntry& entry = segments_[static_cast<std::size_t>(segno)];
  for (std::uint32_t candidate = start; candidate < kBlocksPerSegment; ++candidate) {
    const std::size_t index = bitmap_index(candidate);
    if (entry.cur_valid.test(index)) {
      continue;
    }
    if (entry.ckpt_valid.test(index)) {
      ++stats_.ssr_protected_skips;
      continue;
    }
    *offset = candidate;
    return true;
  }
  return false;
}

bool Engine::is_current_locked(segno_t segno) const {
  for (const StreamState& state : streams_) {
    if (state.active && state.segno == segno) {
      return true;
    }
  }
  return false;
}

void Engine::refresh_free_locked(segno_t segno) {
  if (segno >= config_.segment_count) {
    return;
  }
  const SegmentEntry& entry = segments_[static_cast<std::size_t>(segno)];
  const bool safe_free =
      entry.vblocks == 0U && entry.ckpt_vblocks == 0U && !is_current_locked(segno);
  if (safe_free) {
    free_segments_.insert(segno);
  } else {
    free_segments_.erase(segno);
  }
}

Status Engine::bind_lfs_locked(StreamId stream, blkaddr_t* out) {
  segno_t segno = kInvalidSegno;
  for (auto it = free_segments_.begin(); it != free_segments_.end(); ++it) {
    if (is_current_locked(*it)) {
      continue;
    }
    const SegmentEntry& candidate = segments_[static_cast<std::size_t>(*it)];
    if (candidate.cur_valid.any() || candidate.ckpt_valid.any()) {
      continue;
    }
    segno = *it;
    free_segments_.erase(it);
    break;
  }
  if (segno == kInvalidSegno) {
    return Status::NoSpace;
  }

  SegmentEntry& entry = segments_[static_cast<std::size_t>(segno)];
  entry.kind = stream_kind(stream);
  entry.temperature = stream_temperature(stream);
  entry.kind_assigned = true;
  entry.mtime = epoch_;

  StreamState& state = streams_[stream_index(stream)];
  state.active = true;
  state.segno = segno;
  state.next_offset = 1U;

  *out = make_blkaddr(segno, 0U);
  ++stats_.lfs_allocations;
  return Status::Ok;
}

segno_t Engine::find_ssr_segment_locked(StreamId stream, std::uint32_t* offset) {
  const StreamKind kind = stream_kind(stream);
  const Temperature temperature = stream_temperature(stream);

  for (int pass = 0; pass < 2; ++pass) {
    for (segno_t segno = 0U; segno < config_.segment_count; ++segno) {
      const SegmentEntry& entry = segments_[static_cast<std::size_t>(segno)];
      if (!entry.kind_assigned || entry.kind != kind) {
        continue;
      }
      if (entry.vblocks == 0U || entry.vblocks >= kBlocksPerSegment) {
        continue;
      }
      if (is_current_locked(segno)) {
        continue;
      }
      if (pass == 0 && entry.temperature != temperature) {
        continue;
      }
      std::uint32_t candidate = 0U;
      if (find_free_offset_locked(segno, 0U, &candidate)) {
        *offset = candidate;
        return segno;
      }
    }
  }
  return kInvalidSegno;
}

Status Engine::bind_ssr_locked(StreamId stream, blkaddr_t* out) {
  std::uint32_t offset = 0U;
  const segno_t segno = find_ssr_segment_locked(stream, &offset);
  if (segno == kInvalidSegno) {
    return Status::NoSpace;
  }

  StreamState& state = streams_[stream_index(stream)];
  state.active = true;
  state.segno = segno;
  state.next_offset = offset + 1U;

  *out = make_blkaddr(segno, offset);
  ++stats_.ssr_allocations;
  return Status::Ok;
}

Status Engine::allocate_block_locked(StreamId stream, blkaddr_t* out) {
  StreamState& state = streams_[stream_index(stream)];
  if (state.active) {
    std::uint32_t offset = 0U;
    if (find_free_offset_locked(state.segno, state.next_offset, &offset)) {
      state.next_offset = offset + 1U;
      *out = make_blkaddr(state.segno, offset);
      return Status::Ok;
    }
    const segno_t closed = state.segno;
    state = StreamState{};
    refresh_free_locked(closed);
  }

  if (free_segments_.size() > static_cast<std::size_t>(config_.lfs_free_segment_threshold)) {
    const Status status = bind_lfs_locked(stream, out);
    if (status == Status::Ok) {
      return Status::Ok;
    }
    return status;
  }

  Status status = bind_ssr_locked(stream, out);
  if (status == Status::Ok) {
    return Status::Ok;
  }
  if (status != Status::NoSpace) {
    return status;
  }
  if (!config_.enable_foreground_gc) {
    return Status::NoSpace;
  }

  const GcResult gc = gc_locked(GcPolicy::Greedy);
  if (gc.status != Status::Ok) {
    return gc.status;
  }

  status = checkpoint_locked();
  if (status != Status::Ok) {
    return status;
  }
  return bind_lfs_locked(stream, out);
}

Status Engine::close_stream(StreamId stream) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!valid_stream_id(stream)) {
    return Status::InvalidArgument;
  }

  StreamState& state = streams_[stream_index(stream)];
  if (!state.active) {
    return Status::Ok;
  }
  const segno_t segno = state.segno;
  state = StreamState{};
  refresh_free_locked(segno);
  return Status::Ok;
}

Status Engine::checkpoint() {
  std::lock_guard<std::mutex> lock(mutex_);
  return checkpoint_locked();
}

Status Engine::checkpoint_locked() {
  for (SegmentEntry& entry : segments_) {
    entry.ckpt_valid = entry.cur_valid;
    entry.ckpt_vblocks = entry.vblocks;
  }
  ++epoch_;

  for (segno_t segno = 0U; segno < config_.segment_count; ++segno) {
    const SegmentEntry& entry = segments_[static_cast<std::size_t>(segno)];
    for (std::uint32_t offset = 0U; offset < kBlocksPerSegment; ++offset) {
      if (!entry.cur_valid.test(bitmap_index(offset))) {
        payload_.erase(make_blkaddr(segno, offset));
      }
    }
  }

  for (segno_t segno = 0U; segno < config_.segment_count; ++segno) {
    refresh_free_locked(segno);
  }

  save_snapshot_locked();
  ++stats_.checkpoints;
  return Status::Ok;
}

void Engine::save_snapshot_locked() {
  Snapshot next;
  next.segments = segments_;
  next.nat = nat_;
  next.ssa = ssa_;
  next.streams = streams_;
  next.payload = payload_;
  next.free_segments = free_segments_;
  next.epoch = epoch_;
  next.valid = true;
  snapshot_ = std::move(next);
}

Status Engine::recover() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!snapshot_.valid) {
    return Status::Corrupted;
  }

  segments_ = snapshot_.segments;
  nat_ = snapshot_.nat;
  ssa_ = snapshot_.ssa;
  streams_ = snapshot_.streams;
  payload_ = snapshot_.payload;
  free_segments_ = snapshot_.free_segments;
  epoch_ = snapshot_.epoch;
  return Status::Ok;
}

bool Engine::is_victim_candidate_locked(segno_t segno) const {
  const SegmentEntry& entry = segments_[static_cast<std::size_t>(segno)];
  if (entry.vblocks == 0U || entry.vblocks >= kBlocksPerSegment) {
    return false;
  }
  if (!entry.kind_assigned) {
    return false;
  }
  return !is_current_locked(segno);
}

double Engine::gc_score_locked(segno_t segno, GcPolicy policy) const {
  if (segno >= config_.segment_count || !is_victim_candidate_locked(segno)) {
    return std::numeric_limits<double>::lowest();
  }

  const SegmentEntry& entry = segments_[static_cast<std::size_t>(segno)];
  if (policy == GcPolicy::Greedy) {
    return -static_cast<double>(entry.vblocks);
  }

  const double utilization =
      static_cast<double>(entry.vblocks) / static_cast<double>(kBlocksPerSegment);
  const std::uint64_t age = epoch_ >= entry.mtime ? epoch_ - entry.mtime : 0U;
  return ((1.0 - utilization) / (2.0 * utilization)) * static_cast<double>(age);
}

segno_t Engine::select_victim_locked(GcPolicy policy) const {
  segno_t best = kInvalidSegno;
  double best_score = std::numeric_limits<double>::lowest();
  for (segno_t segno = 0U; segno < config_.segment_count; ++segno) {
    if (!is_victim_candidate_locked(segno)) {
      continue;
    }
    const double score = gc_score_locked(segno, policy);
    if (best == kInvalidSegno || score > best_score) {
      best = segno;
      best_score = score;
    }
  }
  return best;
}

GcResult Engine::run_gc(GcPolicy policy) {
  std::lock_guard<std::mutex> lock(mutex_);
  return gc_locked(policy);
}

Status Engine::select_gc_victim(GcPolicy policy, segno_t* victim) const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (victim == nullptr || !valid_policy(policy)) {
    return Status::InvalidArgument;
  }
  const segno_t selected = select_victim_locked(policy);
  if (selected == kInvalidSegno) {
    return Status::NoVictim;
  }
  *victim = selected;
  return Status::Ok;
}

double Engine::gc_score(segno_t segno, GcPolicy policy) const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!valid_policy(policy)) {
    return std::numeric_limits<double>::lowest();
  }
  return gc_score_locked(segno, policy);
}

GcResult Engine::gc_locked(GcPolicy policy) {
  GcResult result;
  if (!valid_policy(policy)) {
    result.status = Status::InvalidArgument;
    return result;
  }

  const segno_t victim = select_victim_locked(policy);
  if (victim == kInvalidSegno) {
    result.status = Status::NoVictim;
    return result;
  }
  result.victim = victim;

  segno_t target = kInvalidSegno;
  for (const segno_t candidate : free_segments_) {
    if (!is_current_locked(candidate)) {
      target = candidate;
      break;
    }
  }
  if (target == kInvalidSegno) {
    result.status = Status::NoSpace;
    return result;
  }

  const SegmentEntry& source = segments_[static_cast<std::size_t>(victim)];
  const SegmentEntry& destination = segments_[static_cast<std::size_t>(target)];
  const std::uint32_t expected = source.vblocks;
  if (expected == 0U || expected >= kBlocksPerSegment) {
    result.status = Status::NoVictim;
    return result;
  }

  if (destination.cur_valid.any() || destination.ckpt_valid.any()) {
    result.status = Status::Corrupted;
    return result;
  }

  struct Move {
    blkaddr_t from;
    std::uint32_t to_offset;
    nid_t nid;
    std::uint16_t ofs_in_node;
    std::uint64_t payload;
  };

  std::vector<Move> moves;
  moves.reserve(static_cast<std::size_t>(expected));

  std::uint32_t slot = 0U;
  for (std::uint32_t offset = 0U; offset < kBlocksPerSegment; ++offset) {
    if (!source.cur_valid.test(bitmap_index(offset))) {
      continue;
    }
    const blkaddr_t from = make_blkaddr(victim, offset);
    const SsaEntry& ssa = ssa_[static_cast<std::size_t>(from)];
    if (!ssa.valid || ssa.nid >= config_.max_nids) {
      result.status = Status::Corrupted;
      return result;
    }
    const NatEntry& nat = nat_[static_cast<std::size_t>(ssa.nid)];
    if (!nat.valid || nat.blkaddr != from) {
      result.status = Status::Corrupted;
      return result;
    }
    const auto payload = payload_.find(from);
    if (payload == payload_.end()) {
      result.status = Status::Corrupted;
      return result;
    }
    moves.push_back(Move{from, slot, ssa.nid, ssa.ofs_in_node, payload->second});
    ++slot;
  }

  if (slot != expected) {
    result.status = Status::Corrupted;
    return result;
  }

  free_segments_.erase(target);

  SegmentEntry& target_entry = segments_[static_cast<std::size_t>(target)];
  target_entry.kind = source.kind;
  target_entry.temperature = source.temperature;
  target_entry.kind_assigned = true;
  target_entry.mtime = epoch_;

  for (const Move& move : moves) {
    SegmentEntry& source_entry =
        segments_[static_cast<std::size_t>(segment_of(move.from))];
    source_entry.cur_valid.reset(bitmap_index(offset_in_segment(move.from)));
    if (source_entry.vblocks > 0U) {
      --source_entry.vblocks;
    }
    ssa_[static_cast<std::size_t>(move.from)] = SsaEntry{};
    if (!source_entry.ckpt_valid.test(bitmap_index(offset_in_segment(move.from)))) {
      payload_.erase(move.from);
    }

    const blkaddr_t to = make_blkaddr(target, move.to_offset);
    target_entry.cur_valid.set(bitmap_index(move.to_offset));
    ++target_entry.vblocks;
    ssa_[static_cast<std::size_t>(to)] = SsaEntry{move.nid, move.ofs_in_node, true};
    payload_[to] = move.payload;

    NatEntry& nat = nat_[static_cast<std::size_t>(move.nid)];
    nat.blkaddr = to;
    ++nat.version;
  }

  SegmentEntry& source_entry = segments_[static_cast<std::size_t>(victim)];
  source_entry.vblocks = 0U;
  source_entry.mtime = epoch_;

  refresh_free_locked(victim);
  refresh_free_locked(target);

  ++stats_.gc_runs;
  stats_.gc_migrated_blocks += static_cast<std::uint64_t>(moves.size());

  result.status = Status::Ok;
  result.target = target;
  result.migrated = static_cast<std::uint32_t>(moves.size());
  return result;
}

std::optional<SegmentInfo> Engine::segment_info(segno_t segno) const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (segno >= config_.segment_count) {
    return std::nullopt;
  }

  const SegmentEntry& entry = segments_[static_cast<std::size_t>(segno)];
  SegmentInfo info;
  info.segno = segno;
  info.vblocks = entry.vblocks;
  info.ckpt_vblocks = entry.ckpt_vblocks;
  info.age = epoch_ >= entry.mtime ? epoch_ - entry.mtime : 0U;
  info.kind = entry.kind;
  info.temperature = entry.temperature;
  info.kind_assigned = entry.kind_assigned;
  info.is_current = is_current_locked(segno);
  info.is_free_safe = free_segments_.count(segno) != 0U;
  return info;
}

StreamInfo Engine::stream_info(StreamId stream) const {
  std::lock_guard<std::mutex> lock(mutex_);
  StreamInfo info;
  info.id = stream;
  if (!valid_stream_id(stream)) {
    return info;
  }
  const StreamState& state = streams_[stream_index(stream)];
  info.segno = state.segno;
  info.next_offset = state.next_offset;
  info.active = state.active;
  return info;
}

std::optional<NatEntry> Engine::nat_entry(nid_t nid) const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (nid >= config_.max_nids) {
    return std::nullopt;
  }
  return nat_[static_cast<std::size_t>(nid)];
}

std::optional<SsaEntry> Engine::ssa_entry(blkaddr_t blkaddr) const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!blkaddr_in_range_locked(blkaddr)) {
    return std::nullopt;
  }
  return ssa_[static_cast<std::size_t>(blkaddr)];
}

std::optional<std::uint64_t> Engine::block_payload(blkaddr_t blkaddr) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = payload_.find(blkaddr);
  if (it == payload_.end()) {
    return std::nullopt;
  }
  return it->second;
}

std::optional<SegmentBitmap> Engine::cur_valid_map(segno_t segno) const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (segno >= config_.segment_count) {
    return std::nullopt;
  }
  return segments_[static_cast<std::size_t>(segno)].cur_valid;
}

std::optional<SegmentBitmap> Engine::ckpt_valid_map(segno_t segno) const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (segno >= config_.segment_count) {
    return std::nullopt;
  }
  return segments_[static_cast<std::size_t>(segno)].ckpt_valid;
}

bool Engine::is_block_valid(blkaddr_t blkaddr) const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!blkaddr_in_range_locked(blkaddr)) {
    return false;
  }
  const segno_t segno = segment_of(blkaddr);
  const std::uint32_t offset = offset_in_segment(blkaddr);
  return segments_[static_cast<std::size_t>(segno)].cur_valid.test(bitmap_index(offset));
}

bool Engine::is_block_free_for_allocation(blkaddr_t blkaddr) const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!blkaddr_in_range_locked(blkaddr)) {
    return false;
  }
  const segno_t segno = segment_of(blkaddr);
  const std::uint32_t offset = offset_in_segment(blkaddr);
  const SegmentEntry& entry = segments_[static_cast<std::size_t>(segno)];
  const std::size_t index = bitmap_index(offset);
  return !entry.cur_valid.test(index) && !entry.ckpt_valid.test(index);
}

std::uint32_t Engine::segment_count() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return config_.segment_count;
}

std::uint32_t Engine::total_blocks() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return total_blocks_locked();
}

std::uint32_t Engine::free_segment_count() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return static_cast<std::uint32_t>(free_segments_.size());
}

std::uint64_t Engine::epoch() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return epoch_;
}

Stats Engine::stats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  Stats result = stats_;
  result.free_segments = static_cast<std::uint32_t>(free_segments_.size());
  result.partial_segments = 0U;
  result.full_segments = 0U;
  for (const SegmentEntry& entry : segments_) {
    if (entry.vblocks == 0U) {
      continue;
    }
    if (entry.vblocks >= kBlocksPerSegment) {
      ++result.full_segments;
    } else {
      ++result.partial_segments;
    }
  }
  return result;
}

Engine::ConsistencyReport Engine::verify_consistency() const {
  std::lock_guard<std::mutex> lock(mutex_);
  ConsistencyReport report;
  std::ostringstream oss;

  const auto fail = [&oss](const std::string& message) { oss << message << "; "; };
  const std::size_t expected_blocks =
      static_cast<std::size_t>(config_.segment_count) * kBlocksPerSegment;
  if (ssa_.size() != expected_blocks) {
    fail("SSA size does not match segment geometry");
  }

  std::set<segno_t> expected_free;
  for (segno_t segno = 0U; segno < config_.segment_count; ++segno) {
    const SegmentEntry& entry = segments_[static_cast<std::size_t>(segno)];
    const std::uint32_t cur_count = static_cast<std::uint32_t>(entry.cur_valid.count());
    const std::uint32_t ckpt_count = static_cast<std::uint32_t>(entry.ckpt_valid.count());
    if (entry.vblocks != cur_count) {
      fail("SIT vblocks mismatch on segment " + std::to_string(segno));
    }
    if (entry.ckpt_vblocks != ckpt_count) {
      fail("SIT checkpoint vblocks mismatch on segment " + std::to_string(segno));
    }
    if (entry.vblocks == 0U && entry.ckpt_vblocks == 0U && !is_current_locked(segno)) {
      expected_free.insert(segno);
    }
  }
  if (expected_free != free_segments_) {
    fail("free segment set disagrees with SIT checkpoint state");
  }

  for (blkaddr_t blkaddr = 0U; blkaddr < total_blocks_locked(); ++blkaddr) {
    const segno_t segno = segment_of(blkaddr);
    const std::uint32_t offset = offset_in_segment(blkaddr);
    const bool valid =
        segments_[static_cast<std::size_t>(segno)].cur_valid.test(bitmap_index(offset));
    const SsaEntry& ssa = ssa_[static_cast<std::size_t>(blkaddr)];
    if (valid) {
      if (!ssa.valid) {
        fail("valid SIT bit without SSA owner at block " + std::to_string(blkaddr));
        continue;
      }
      if (ssa.nid >= config_.max_nids) {
        fail("SSA nid out of range at block " + std::to_string(blkaddr));
        continue;
      }
      const NatEntry& nat = nat_[static_cast<std::size_t>(ssa.nid)];
      if (!nat.valid || nat.blkaddr != blkaddr) {
        fail("NAT does not point back to valid block " + std::to_string(blkaddr));
      }
    } else if (ssa.valid) {
      fail("SSA owner present for invalid block " + std::to_string(blkaddr));
    }
  }

  for (nid_t nid = 0U; nid < config_.max_nids; ++nid) {
    const NatEntry& nat = nat_[static_cast<std::size_t>(nid)];
    if (!nat.valid) {
      continue;
    }
    if (!blkaddr_in_range_locked(nat.blkaddr)) {
      fail("NAT address out of range for nid " + std::to_string(nid));
      continue;
    }
    const segno_t segno = segment_of(nat.blkaddr);
    const std::uint32_t offset = offset_in_segment(nat.blkaddr);
    if (!segments_[static_cast<std::size_t>(segno)].cur_valid.test(bitmap_index(offset))) {
      fail("NAT points to an invalid SIT block for nid " + std::to_string(nid));
    }
    const SsaEntry& ssa = ssa_[static_cast<std::size_t>(nat.blkaddr)];
    if (!ssa.valid || ssa.nid != nid) {
      fail("SSA reverse mapping mismatch for nid " + std::to_string(nid));
    }
    if (payload_.find(nat.blkaddr) == payload_.end()) {
      fail("missing payload for nid " + std::to_string(nid));
    }
  }

  for (std::size_t index = 0U; index < streams_.size(); ++index) {
    const StreamState& state = streams_[index];
    if (!state.active) {
      continue;
    }
    if (state.segno >= config_.segment_count) {
      fail("active stream points outside segment range");
      continue;
    }
    if (state.next_offset > kBlocksPerSegment) {
      fail("active stream offset exceeds segment size");
    }
    const auto id = static_cast<StreamId>(static_cast<std::uint8_t>(index));
    if (segments_[static_cast<std::size_t>(state.segno)].kind != stream_kind(id)) {
      fail("active stream kind does not match its segment");
    }
  }

  report.ok = oss.str().empty();
  if (!report.ok) {
    report.detail = oss.str();
  }
  return report;
}

}  // namespace f2fs
