// SPDX-License-Identifier: MIT
//
// HDM (Host-Managed Device Memory) decoder register model with the CXL 3.0
// commit / lock / ordering rules.
//
// Rules modelled (CXL 3.0 section 8.2.4.20 and the HDM decoder register
// definitions):
//   * Base and Size are 256 MiB aligned, Size must be non-zero.
//   * Interleave granularity is one of 256B .. 16KiB.
//   * Interleave ways is one of 1,2,3,4,6,8,12,16 and equals the number of
//     targets in the decoder target list.
//   * A decoder may be committed only when every lower-indexed decoder is
//     already committed (in-order commit).
//   * A decoder may be uncommitted only when every higher-indexed decoder is
//     already uncommitted (reverse-order uncommit).
//   * Lock-on-Commit: a committed decoder is read-only; programming it fails
//     with Errc::Locked until it is uncommitted again.
//   * A commit is rejected when its HPA window overlaps any other committed
//     window in the same set.
//   * A failed commit (including injected hardware failures) leaves the
//     decoder untouched, so a caller can roll back cleanly.
#ifndef CXL_DECODER_HPP
#define CXL_DECODER_HPP

#include <cstddef>
#include <utility>
#include <vector>

#include "cxl/interleave.hpp"
#include "cxl/types.hpp"

namespace cxl {

// Register image of one HDM decoder.
struct DecoderConfig {
  u64 base = 0;      // CXL_HDM_DECODERn_BASE, 256 MiB aligned
  u64 size = 0;      // CXL_HDM_DECODERn_SIZE, 256 MiB aligned, non-zero
  u32 ig = 256;      // CXL_HDM_DECODERn_CTRL.InterleaveGranularity
  u32 iw = 1;        // CXL_HDM_DECODERn_CTRL.InterleaveWays
  u64 dpa_skip = 0;  // CXL_HDM_DECODERn_DPA_SKIP
  std::vector<u32> targets;  // target list entries (one per interleave way)
};

// Validate the static register constraints of a decoder configuration.
Status validate_decoder_config(const DecoderConfig& cfg);

class HdmDecoder {
 public:
  enum class State : u8 { Reset, Programmed, Committed };

  HdmDecoder() = default;

  // Program the register image.  Only legal from the Reset/Programmed states
  // while the decoder is not locked.
  Status program(const DecoderConfig& cfg);

  // Commit the programmed configuration.  Enforces the local register rules
  // (not cross-decoder ordering/overlap, which is the decoder set's job).
  Status commit();

  // Reverse a commit.  Restores the Programmed state and clears the lock.
  Status uncommit();

  // Hard reset back to the unprogrammed state.
  void reset() noexcept;

  State state() const noexcept { return state_; }
  bool committed() const noexcept { return state_ == State::Committed; }
  bool locked() const noexcept { return locked_; }
  const DecoderConfig& config() const noexcept { return cfg_; }

  // Absolute inclusive/exclusive HPA window of the programmed decoder.
  u64 base() const noexcept { return cfg_.base; }
  u64 size() const noexcept { return cfg_.size; }
  u64 end() const noexcept { return cfg_.base + cfg_.size; }
  bool contains(u64 hpa) const noexcept { return hpa >= cfg_.base && hpa < end(); }

  // Simulate an upstream/hardware NAK for the next commit attempt.  The
  // decoder state is left unchanged, which is what makes rollback testable.
  void inject_commit_failure(bool v = true) noexcept { inject_fail_ = v; }

 private:
  DecoderConfig cfg_{};
  State state_ = State::Reset;
  bool locked_ = false;
  bool inject_fail_ = false;
};

// A set of HDM decoders sharing one register group (a host bridge, a switch
// port group, or an endpoint).  Owns commit ordering, overlap rejection and
// transactional multi-decoder commit.
class DecoderSet {
 public:
  explicit DecoderSet(u32 count = 1) : decoders_(static_cast<std::size_t>(count)) {}

  u32 count() const noexcept { return static_cast<u32>(decoders_.size()); }

  HdmDecoder& at(u32 index) { return decoders_[static_cast<std::size_t>(index)]; }
  const HdmDecoder& at(u32 index) const { return decoders_[static_cast<std::size_t>(index)]; }

  bool index_ok(u32 index) const noexcept { return static_cast<std::size_t>(index) < decoders_.size(); }

  Status program(u32 index, const DecoderConfig& cfg);
  Status commit(u32 index);
  Status uncommit(u32 index);

  // Commit every programmed decoder in ascending index order.  If any commit
  // fails, the decoders already committed by this call are uncommitted again
  // in descending index order and Errc::RolledBack is returned.
  Status commit_all();

  // Uncommit every committed decoder in descending index order.
  Status uncommit_all();

  // Highest index that is currently committed, or -1 when none is.
  i64 highest_committed() const noexcept;
  u32 committed_count() const noexcept;

  // True when decoder `index` can be committed without violating ordering or
  // overlapping another committed window.  Returns the reason otherwise.
  Status can_commit(u32 index) const;

 private:
  Status check_overlap(u32 index) const;
  std::vector<HdmDecoder> decoders_;
};

// ---------------------------------------------------------------------------
// Inline implementation
// ---------------------------------------------------------------------------

inline Status validate_decoder_config(const DecoderConfig& cfg) {
  if (!valid_granularity(cfg.ig)) {
    return Status::fail(Errc::InvalidGranularity, "interleave granularity must be 256B..16KiB power of two");
  }
  if (!valid_ways(cfg.iw)) {
    return Status::fail(Errc::InvalidInterleaveWays, "interleave ways must be 1/2/3/4/6/8/12/16");
  }
  if (!is_aligned(cfg.base, kDecoderAlign)) {
    return Status::fail(Errc::UnalignedBase, "decoder base must be 256 MiB aligned");
  }
  if (cfg.size == 0) {
    return Status::fail(Errc::ZeroSize, "decoder size must be non-zero");
  }
  if (!is_aligned(cfg.size, kDecoderAlign)) {
    return Status::fail(Errc::UnalignedSize, "decoder size must be 256 MiB aligned");
  }
  if (cfg.base > (~0ull - cfg.size)) {
    return Status::fail(Errc::SizeOverflow, "decoder window wraps the address space");
  }
  if (cfg.targets.size() != static_cast<std::size_t>(cfg.iw)) {
    return Status::fail(Errc::TargetCountMismatch, "target list length must equal interleave ways");
  }
  for (std::size_t i = 0; i < cfg.targets.size(); ++i) {
    for (std::size_t j = i + 1; j < cfg.targets.size(); ++j) {
      if (cfg.targets[i] == cfg.targets[j]) {
        return Status::fail(Errc::DuplicateTarget, "target list contains a duplicate entry");
      }
    }
  }
  return Status::success();
}

inline Status HdmDecoder::program(const DecoderConfig& cfg) {
  if (locked_ || state_ == State::Committed) {
    return Status::fail(Errc::Locked, "decoder is locked by a previous commit");
  }
  Status st = validate_decoder_config(cfg);
  if (!st.ok()) {
    return st;
  }
  cfg_ = cfg;
  state_ = State::Programmed;
  return Status::success();
}

inline Status HdmDecoder::commit() {
  if (state_ == State::Committed) {
    return Status::fail(Errc::AlreadyCommitted, "decoder is already committed");
  }
  if (state_ != State::Programmed) {
    return Status::fail(Errc::NotProgrammed, "decoder has not been programmed");
  }
  if (inject_fail_) {
    inject_fail_ = false;
    return Status::fail(Errc::CommitInjectedFailure, "injected commit failure");
  }
  Status st = validate_decoder_config(cfg_);
  if (!st.ok()) {
    return st;
  }
  state_ = State::Committed;
  locked_ = true;
  return Status::success();
}

inline Status HdmDecoder::uncommit() {
  if (state_ != State::Committed) {
    return Status::fail(Errc::NotCommitted);
  }
  state_ = State::Programmed;
  locked_ = false;
  return Status::success();
}

inline void HdmDecoder::reset() noexcept {
  cfg_ = DecoderConfig{};
  state_ = State::Reset;
  locked_ = false;
  inject_fail_ = false;
}

inline i64 DecoderSet::highest_committed() const noexcept {
  for (std::size_t i = decoders_.size(); i > 0; --i) {
    if (decoders_[i - 1].committed()) {
      return static_cast<i64>(i - 1);
    }
  }
  return static_cast<i64>(-1);
}

inline u32 DecoderSet::committed_count() const noexcept {
  u32 n = 0;
  for (const auto& d : decoders_) {
    if (d.committed()) {
      ++n;
    }
  }
  return n;
}

inline Status DecoderSet::check_overlap(u32 index) const {
  const HdmDecoder& self = at(index);
  const u64 lo = self.base();
  const u64 hi = self.end();
  for (u32 j = 0; j < count(); ++j) {
    if (j == index) {
      continue;
    }
    const HdmDecoder& other = at(j);
    if (!other.committed()) {
      continue;
    }
    if (lo < other.end() && other.base() < hi) {
      return Status::fail(Errc::Overlap, "decoder window overlaps a committed decoder");
    }
  }
  return Status::success();
}

inline Status DecoderSet::can_commit(u32 index) const {
  if (!index_ok(index)) {
    return Status::fail(Errc::NotFound, "decoder index out of range");
  }
  const HdmDecoder& self = at(index);
  if (self.committed()) {
    return Status::fail(Errc::AlreadyCommitted);
  }
  if (self.state() != HdmDecoder::State::Programmed) {
    return Status::fail(Errc::NotProgrammed);
  }
  for (u32 j = 0; j < index; ++j) {
    if (!at(j).committed()) {
      return Status::fail(Errc::CommitOrderViolation, "lower-indexed decoder is not committed");
    }
  }
  return check_overlap(index);
}

inline Status DecoderSet::program(u32 index, const DecoderConfig& cfg) {
  if (!index_ok(index)) {
    return Status::fail(Errc::NotFound, "decoder index out of range");
  }
  return at(index).program(cfg);
}

inline Status DecoderSet::commit(u32 index) {
  if (!index_ok(index)) {
    return Status::fail(Errc::NotFound, "decoder index out of range");
  }
  Status st = can_commit(index);
  if (!st.ok()) {
    return st;
  }
  return at(index).commit();
}

inline Status DecoderSet::uncommit(u32 index) {
  if (!index_ok(index)) {
    return Status::fail(Errc::NotFound, "decoder index out of range");
  }
  for (u32 j = index + 1; j < count(); ++j) {
    if (at(j).committed()) {
      return Status::fail(Errc::UncommitOrderViolation, "higher-indexed decoder is still committed");
    }
  }
  return at(index).uncommit();
}

inline Status DecoderSet::commit_all() {
  std::vector<u32> done;
  for (u32 i = 0; i < count(); ++i) {
    if (at(i).committed() || at(i).state() == HdmDecoder::State::Reset) {
      continue;
    }
    Status st = commit(i);
    if (!st.ok()) {
      for (std::size_t r = done.size(); r > 0; --r) {
        (void)uncommit(done[r - 1]);
      }
      return Status::fail(Errc::RolledBack, std::string("commit failed: ") + to_string(st.code));
    }
    done.push_back(i);
  }
  return Status::success();
}

inline Status DecoderSet::uncommit_all() {
  for (std::size_t i = decoders_.size(); i > 0; --i) {
    if (decoders_[i - 1].committed()) {
      Status st = uncommit(static_cast<u32>(i - 1));
      if (!st.ok()) {
        return st;
      }
    }
  }
  return Status::success();
}

}  // namespace cxl

#endif  // CXL_DECODER_HPP
