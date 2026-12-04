#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "sequencer.hpp"
#include "wait_strategy.hpp"

namespace disruptor {

enum class ProducerType { kSingle, kMulti };

// Pre-allocated power-of-two ring of slots. Entries are constructed once and
// mutated in place; producers claim a sequence, write into the slot, then
// publish.
template <typename T, typename WaitStrategyT = BlockingWaitStrategy>
class RingBuffer {
public:
  RingBuffer(ProducerType producerType, std::size_t bufferSize,
             WaitStrategyT& waitStrategy)
      : indexMask_(bufferSize - 1), entries_(bufferSize) {
    if (producerType == ProducerType::kSingle) {
      sequencer_ = std::make_unique<SingleProducerSequencer<WaitStrategyT>>(
          bufferSize, waitStrategy);
    } else {
      sequencer_ = std::make_unique<MultiProducerSequencer<WaitStrategyT>>(
          bufferSize, waitStrategy);
    }
  }

  RingBuffer(const RingBuffer&) = delete;
  RingBuffer& operator=(const RingBuffer&) = delete;

  T& Get(std::int64_t sequence) {
    return entries_[static_cast<std::size_t>(sequence) & indexMask_];
  }

  std::size_t GetBufferSize() const { return entries_.size(); }
  std::int64_t GetCursor() const { return sequencer_->GetCursor(); }

  std::int64_t Next() { return sequencer_->Next(); }
  std::int64_t Next(std::int64_t n) { return sequencer_->Next(n); }
  bool TryNext(std::int64_t& nextSequence) {
    return sequencer_->TryNext(nextSequence);
  }
  bool TryNext(std::int64_t n, std::int64_t& nextSequence) {
    return sequencer_->TryNext(n, nextSequence);
  }
  bool HasAvailableCapacity(std::int64_t requiredCapacity) {
    return sequencer_->HasAvailableCapacity(requiredCapacity);
  }
  std::int64_t GetRemainingCapacity() {
    return sequencer_->GetRemainingCapacity();
  }

  void Publish(std::int64_t sequence) { sequencer_->Publish(sequence); }
  void Publish(std::int64_t lo, std::int64_t hi) {
    sequencer_->Publish(lo, hi);
  }
  bool IsAvailable(std::int64_t sequence) const {
    return sequencer_->IsAvailable(sequence);
  }
  std::int64_t GetHighestPublishedSequence(std::int64_t lowerBound,
                                           std::int64_t availableSequence) const {
    return sequencer_->GetHighestPublishedSequence(lowerBound,
                                                   availableSequence);
  }

  // Convenience: claim one slot, translate, publish.
  template <typename Translator> void PublishEvent(Translator&& translator) {
    const std::int64_t sequence = Next();
    translator(Get(sequence), sequence);
    Publish(sequence);
  }

  // Convenience: claim a batch of n slots, translate each, publish the range.
  template <typename Translator>
  void PublishEvents(std::int64_t n, Translator&& translator) {
    const std::int64_t hi = Next(n);
    const std::int64_t lo = hi - (n - 1);
    for (std::int64_t sequence = lo; sequence <= hi; ++sequence) {
      translator(Get(sequence), sequence);
    }
    Publish(lo, hi);
  }

  void AddGatingSequences(const std::vector<Sequence*>& sequences) {
    sequencer_->AddGatingSequences(sequences);
  }
  bool RemoveGatingSequence(Sequence* sequence) {
    return sequencer_->RemoveGatingSequence(sequence);
  }

  SequenceBarrier<WaitStrategyT>
  NewBarrier(const std::vector<Sequence*>& sequencesToTrack = {}) {
    return sequencer_->NewBarrier(sequencesToTrack);
  }

  AbstractSequencer<WaitStrategyT>& GetSequencer() { return *sequencer_; }

private:
  std::size_t indexMask_;
  std::vector<T> entries_;
  std::unique_ptr<AbstractSequencer<WaitStrategyT>> sequencer_;
};

} // namespace disruptor
