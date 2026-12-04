#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "sequence.hpp"
#include "sequence_barrier.hpp"

namespace disruptor {

inline constexpr std::uint32_t Log2(std::size_t value) noexcept {
  std::uint32_t shift = 0;
  while (value > 1) {
    value >>= 1;
    ++shift;
  }
  return shift;
}

// Common gating-sequence bookkeeping shared by both sequencers. Gating
// sequences can be added/removed at runtime (dynamic consumer topologies);
// all access is serialised through gatingMutex_.
template <typename WaitStrategyT> class AbstractSequencer {
public:
  AbstractSequencer(std::size_t bufferSize, WaitStrategyT& waitStrategy)
      : bufferSize_(static_cast<std::int64_t>(bufferSize)),
        waitStrategy_(waitStrategy) {
    if (bufferSize < 1 || (bufferSize & (bufferSize - 1)) != 0) {
      throw std::invalid_argument("bufferSize must be a power of 2");
    }
  }

  virtual ~AbstractSequencer() = default;

  std::int64_t GetCursor() const { return cursor_.Get(); }

  std::size_t GetBufferSize() const {
    return static_cast<std::size_t>(bufferSize_);
  }

  void AddGatingSequences(const std::vector<Sequence*>& sequences) {
    std::lock_guard<std::mutex> lock(gatingMutex_);
    for (Sequence* sequence : sequences) {
      sequence->Set(cursor_.Get());
      gatingSequences_.push_back(sequence);
    }
  }

  bool RemoveGatingSequence(Sequence* sequence) {
    std::lock_guard<std::mutex> lock(gatingMutex_);
    const auto it = std::find(gatingSequences_.begin(), gatingSequences_.end(),
                              sequence);
    if (it == gatingSequences_.end()) {
      return false;
    }
    gatingSequences_.erase(it);
    return true;
  }

  std::int64_t GetMinimumSequence() {
    return GetMinimumGatingSequence(cursor_.Get());
  }

  SequenceBarrier<WaitStrategyT>
  NewBarrier(const std::vector<Sequence*>& sequencesToTrack = {}) {
    return SequenceBarrier<WaitStrategyT>(waitStrategy_, cursor_,
                                          sequencesToTrack);
  }

  virtual bool HasAvailableCapacity(std::int64_t requiredCapacity) = 0;
  virtual std::int64_t Next() = 0;
  virtual std::int64_t Next(std::int64_t n) = 0;
  virtual bool TryNext(std::int64_t& nextSequence) = 0;
  virtual bool TryNext(std::int64_t n, std::int64_t& nextSequence) = 0;
  virtual std::int64_t GetRemainingCapacity() = 0;
  virtual void Publish(std::int64_t sequence) = 0;
  virtual void Publish(std::int64_t lo, std::int64_t hi) = 0;
  virtual bool IsAvailable(std::int64_t sequence) const = 0;
  virtual std::int64_t
  GetHighestPublishedSequence(std::int64_t lowerBound,
                              std::int64_t availableSequence) const = 0;

protected:
  std::int64_t GetMinimumGatingSequence(std::int64_t minimum) {
    std::lock_guard<std::mutex> lock(gatingMutex_);
    return MinSequenceOf(gatingSequences_, minimum);
  }

  std::int64_t bufferSize_;
  WaitStrategyT& waitStrategy_;
  Sequence cursor_;
  std::mutex gatingMutex_;
  std::vector<Sequence*> gatingSequences_;
};

// Fast path for a single publishing thread: nextValue_/cachedValue_ are plain
// integers, no CAS on the claim path.
template <typename WaitStrategyT>
class SingleProducerSequencer final : public AbstractSequencer<WaitStrategyT> {
public:
  SingleProducerSequencer(std::size_t bufferSize, WaitStrategyT& waitStrategy)
      : AbstractSequencer<WaitStrategyT>(bufferSize, waitStrategy) {}

  bool HasAvailableCapacity(std::int64_t requiredCapacity) override {
    const std::int64_t nextValue = nextValue_;
    const std::int64_t wrapPoint =
        (nextValue + requiredCapacity) - this->bufferSize_;
    const std::int64_t cachedGatingSequence = cachedValue_;

    if (wrapPoint > cachedGatingSequence || cachedGatingSequence > nextValue) {
      const std::int64_t minSequence = this->GetMinimumGatingSequence(nextValue);
      cachedValue_ = minSequence;
      if (wrapPoint > minSequence) {
        return false;
      }
    }
    return true;
  }

  std::int64_t Next() override { return Next(1); }

  std::int64_t Next(std::int64_t n) override {
    if (n < 1 || n > this->bufferSize_) {
      throw std::invalid_argument("n must be in [1, bufferSize]");
    }

    const std::int64_t nextValue = nextValue_;
    const std::int64_t nextSequence = nextValue + n;
    const std::int64_t wrapPoint = nextSequence - this->bufferSize_;
    const std::int64_t cachedGatingSequence = cachedValue_;

    if (wrapPoint > cachedGatingSequence || cachedGatingSequence > nextValue) {
      std::int64_t minSequence;
      // Back-pressure: wait until the slowest gating consumer frees slots.
      while (wrapPoint > (minSequence = this->GetMinimumGatingSequence(nextValue))) {
        std::this_thread::yield();
      }
      cachedValue_ = minSequence;
    }

    nextValue_ = nextSequence;
    return nextSequence;
  }

  bool TryNext(std::int64_t& nextSequence) override {
    return TryNext(1, nextSequence);
  }

  bool TryNext(std::int64_t n, std::int64_t& nextSequence) override {
    if (n < 1 || n > this->bufferSize_) {
      throw std::invalid_argument("n must be in [1, bufferSize]");
    }
    if (!HasAvailableCapacity(n)) {
      return false;
    }
    nextSequence = nextValue_ + n;
    nextValue_ = nextSequence;
    return true;
  }

  std::int64_t GetRemainingCapacity() override {
    const std::int64_t consumed = this->GetMinimumGatingSequence(nextValue_);
    return this->bufferSize_ - (nextValue_ - consumed);
  }

  void Publish(std::int64_t sequence) override {
    this->cursor_.Set(sequence);
    this->waitStrategy_.SignalAllWhenBlocking();
  }

  void Publish(std::int64_t lo, std::int64_t hi) override {
    (void)lo;
    Publish(hi);
  }

  bool IsAvailable(std::int64_t sequence) const override {
    return this->cursor_.Get() >= sequence;
  }

  std::int64_t
  GetHighestPublishedSequence(std::int64_t /*lowerBound*/,
                              std::int64_t availableSequence) const override {
    return availableSequence;
  }

private:
  alignas(kCacheLineSize) std::int64_t nextValue_{kInitialCursorValue};
  alignas(kCacheLineSize) std::int64_t cachedValue_{kInitialCursorValue};
};

// Multi-producer sequencer. Claims go through a CAS loop on the cursor; the
// publication-visibility problem (producers commit out of order after
// claiming) is solved with a per-slot availability flag array. Each slot
// stores the "wrap count" (sequence >> indexShift) with release semantics;
// consumers read it with acquire semantics and may only advance to the
// highest contiguous published sequence.
template <typename WaitStrategyT>
class MultiProducerSequencer final : public AbstractSequencer<WaitStrategyT> {
public:
  MultiProducerSequencer(std::size_t bufferSize, WaitStrategyT& waitStrategy)
      : AbstractSequencer<WaitStrategyT>(bufferSize, waitStrategy),
        indexMask_(static_cast<std::int64_t>(bufferSize) - 1),
        indexShift_(Log2(bufferSize)),
        availableBuffer_(bufferSize) {
    for (auto& slot : availableBuffer_) {
      slot.store(-1, std::memory_order_relaxed);
    }
  }

  bool HasAvailableCapacity(std::int64_t requiredCapacity) override {
    const std::int64_t cursorValue = this->cursor_.Get();
    const std::int64_t wrapPoint =
        (cursorValue + requiredCapacity) - this->bufferSize_;
    const std::int64_t cachedGatingSequence = gatingSequenceCache_.Get();

    if (wrapPoint > cachedGatingSequence || cachedGatingSequence > cursorValue) {
      const std::int64_t minSequence =
          this->GetMinimumGatingSequence(cursorValue);
      gatingSequenceCache_.Set(minSequence);
      if (wrapPoint > minSequence) {
        return false;
      }
    }
    return true;
  }

  std::int64_t Next() override { return Next(1); }

  std::int64_t Next(std::int64_t n) override {
    if (n < 1 || n > this->bufferSize_) {
      throw std::invalid_argument("n must be in [1, bufferSize]");
    }

    std::int64_t current;
    std::int64_t next;
    do {
      current = this->cursor_.Get();
      next = current + n;

      const std::int64_t wrapPoint = next - this->bufferSize_;
      const std::int64_t cachedGatingSequence = gatingSequenceCache_.Get();

      if (wrapPoint > cachedGatingSequence || cachedGatingSequence > current) {
        const std::int64_t gatingSequence =
            this->GetMinimumGatingSequence(current);
        if (wrapPoint > gatingSequence) {
          // Back-pressure: buffer is full relative to the slowest consumer.
          std::this_thread::yield();
          continue;
        }
        gatingSequenceCache_.Set(gatingSequence);
      } else if (this->cursor_.CompareAndSet(current, next)) {
        break;
      }
    } while (true);

    return next;
  }

  bool TryNext(std::int64_t& nextSequence) override {
    return TryNext(1, nextSequence);
  }

  bool TryNext(std::int64_t n, std::int64_t& nextSequence) override {
    if (n < 1 || n > this->bufferSize_) {
      throw std::invalid_argument("n must be in [1, bufferSize]");
    }

    std::int64_t current;
    std::int64_t next;
    do {
      current = this->cursor_.Get();
      next = current + n;
      if (!HasAvailableCapacity(n)) {
        return false;
      }
    } while (!this->cursor_.CompareAndSet(current, next));

    nextSequence = next;
    return true;
  }

  std::int64_t GetRemainingCapacity() override {
    const std::int64_t consumed =
        this->GetMinimumGatingSequence(this->cursor_.Get());
    const std::int64_t produced = this->cursor_.Get();
    return this->bufferSize_ - (produced - consumed);
  }

  void Publish(std::int64_t sequence) override {
    SetAvailable(sequence);
    this->waitStrategy_.SignalAllWhenBlocking();
  }

  void Publish(std::int64_t lo, std::int64_t hi) override {
    for (std::int64_t sequence = lo; sequence <= hi; ++sequence) {
      SetAvailable(sequence);
    }
    this->waitStrategy_.SignalAllWhenBlocking();
  }

  bool IsAvailable(std::int64_t sequence) const override {
    const auto index = static_cast<std::size_t>(sequence & indexMask_);
    const auto flag = static_cast<std::int32_t>(sequence >> indexShift_);
    return availableBuffer_[index].load(std::memory_order_acquire) == flag;
  }

  // Consumers may only advance to the highest contiguous published sequence;
  // a slot claimed but not yet committed stops the scan (visibility hole).
  std::int64_t
  GetHighestPublishedSequence(std::int64_t lowerBound,
                              std::int64_t availableSequence) const override {
    for (std::int64_t sequence = lowerBound; sequence <= availableSequence;
         ++sequence) {
      if (!IsAvailable(sequence)) {
        return sequence - 1;
      }
    }
    return availableSequence;
  }

private:
  void SetAvailable(std::int64_t sequence) {
    const auto index = static_cast<std::size_t>(sequence & indexMask_);
    const auto flag = static_cast<std::int32_t>(sequence >> indexShift_);
    availableBuffer_[index].store(flag, std::memory_order_release);
  }

  Sequence gatingSequenceCache_;
  std::int64_t indexMask_;
  std::uint32_t indexShift_;
  std::vector<std::atomic<std::int32_t>> availableBuffer_;
};

} // namespace disruptor
