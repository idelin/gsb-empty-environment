#pragma once

#include <atomic>
#include <utility>
#include <vector>

#include "sequence.hpp"
#include "wait_strategy.hpp"

namespace disruptor {

// Tracks the minimum of a fixed set of sequences. Used by barriers that
// depend on several upstream consumers (diamond / join topologies).
class FixedSequenceGroup {
public:
  FixedSequenceGroup() = default;
  explicit FixedSequenceGroup(std::vector<Sequence*> sequences)
      : sequences_(std::move(sequences)) {}

  std::int64_t Get() const noexcept { return MinSequenceOf(sequences_); }

  void Set(std::vector<Sequence*> sequences) {
    sequences_ = std::move(sequences);
  }

private:
  std::vector<Sequence*> sequences_;
};

// Coordinates a consumer with the ring buffer cursor and, optionally, a set
// of upstream consumer sequences. With no dependencies the barrier tracks
// the cursor directly; otherwise it tracks min(dependencies).
template <typename WaitStrategyT> class SequenceBarrier {
public:
  SequenceBarrier(WaitStrategyT& waitStrategy, const Sequence& cursorSequence,
                  std::vector<Sequence*> dependentSequences)
      : waitStrategy_(waitStrategy),
        cursorSequence_(cursorSequence),
        hasDependencies_(!dependentSequences.empty()),
        dependentGroup_(std::move(dependentSequences)) {}

  SequenceBarrier(const SequenceBarrier&) = delete;
  SequenceBarrier& operator=(const SequenceBarrier&) = delete;

  SequenceBarrier(SequenceBarrier&& other) noexcept
      : waitStrategy_(other.waitStrategy_),
        cursorSequence_(other.cursorSequence_),
        hasDependencies_(other.hasDependencies_),
        dependentGroup_(std::move(other.dependentGroup_)),
        alerted_(other.alerted_.load(std::memory_order_acquire)) {}

  std::int64_t WaitFor(std::int64_t sequence) {
    if (hasDependencies_) {
      return waitStrategy_.WaitFor(sequence, cursorSequence_, dependentGroup_,
                                   *this);
    }
    return waitStrategy_.WaitFor(sequence, cursorSequence_, cursorSequence_,
                                 *this);
  }

  std::int64_t GetCursor() const {
    return hasDependencies_ ? dependentGroup_.Get() : cursorSequence_.Get();
  }

  bool IsAlerted() const { return alerted_.load(std::memory_order_acquire); }

  void Alert() {
    alerted_.store(true, std::memory_order_release);
    waitStrategy_.SignalAllWhenBlocking();
  }

  void ClearAlert() { alerted_.store(false, std::memory_order_release); }

  void CheckAlert() const {
    if (IsAlerted()) {
      throw AlertException();
    }
  }

private:
  WaitStrategyT& waitStrategy_;
  const Sequence& cursorSequence_;
  bool hasDependencies_;
  FixedSequenceGroup dependentGroup_;
  std::atomic<bool> alerted_{false};
};

} // namespace disruptor
