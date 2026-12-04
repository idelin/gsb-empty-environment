#pragma once

#include <atomic>
#include <cstdint>
#include <stdexcept>

#include "ring_buffer.hpp"
#include "sequence.hpp"
#include "sequence_barrier.hpp"
#include "wait_strategy.hpp"

namespace disruptor {

// Pulls batches of events off the ring and dispatches them to the handler.
// The handler signature is void(T& event, int64_t sequence, bool endOfBatch).
template <typename T, typename WaitStrategyT, typename EventHandlerT>
class BatchEventProcessor {
public:
  BatchEventProcessor(RingBuffer<T, WaitStrategyT>& ringBuffer,
                      SequenceBarrier<WaitStrategyT>& barrier,
                      EventHandlerT& handler)
      : ringBuffer_(ringBuffer), barrier_(barrier), handler_(handler) {}

  Sequence& GetSequence() { return sequence_; }

  bool IsRunning() const {
    return state_.load(std::memory_order_acquire) == kRunning;
  }

  void Halt() {
    // Tri-state: a halt that lands before Run() starts is latched so the
    // processor thread exits immediately instead of clearing the alert.
    state_.store(kHalted, std::memory_order_release);
    barrier_.Alert();
  }

  void Run() {
    int expected = kIdle;
    if (!state_.compare_exchange_strong(expected, kRunning,
                                        std::memory_order_acq_rel)) {
      return; // halted before the thread had a chance to start
    }
    barrier_.ClearAlert();

    try {
      while (true) {
        try {
          std::int64_t nextSequence = sequence_.Get() + 1;
          std::int64_t availableSequence = barrier_.WaitFor(nextSequence);

          // The cursor may run ahead of committed slots (multi-producer
          // claims); clamp to the highest contiguous published sequence.
          if (availableSequence >= nextSequence) {
            availableSequence =
                ringBuffer_.GetSequencer().GetHighestPublishedSequence(
                    nextSequence, availableSequence);
          }

          if (nextSequence <= availableSequence) {
            while (nextSequence <= availableSequence) {
              T& event = ringBuffer_.Get(nextSequence);
              handler_(event, nextSequence, nextSequence == availableSequence);
              ++nextSequence;
            }
            sequence_.Set(availableSequence);
          }
        } catch (const AlertException&) {
          if (state_.load(std::memory_order_acquire) != kRunning) {
            break;
          }
        }
      }
    } catch (...) {
      state_.store(kIdle, std::memory_order_release);
      throw;
    }
    state_.store(kIdle, std::memory_order_release);
  }

private:
  static constexpr int kIdle = 0;
  static constexpr int kRunning = 1;
  static constexpr int kHalted = 2;

  RingBuffer<T, WaitStrategyT>& ringBuffer_;
  SequenceBarrier<WaitStrategyT>& barrier_;
  EventHandlerT& handler_;
  Sequence sequence_;
  std::atomic<int> state_{kIdle};
};

} // namespace disruptor
