#pragma once

#include <condition_variable>
#include <exception>
#include <mutex>
#include <thread>

#include "sequence.hpp"

namespace disruptor {

// Thrown from SequenceBarrier::CheckAlert() to unwind a blocked consumer when
// the barrier is alerted (e.g. during shutdown).
class AlertException final : public std::exception {
public:
  const char* what() const noexcept override { return "disruptor alert"; }
};

// Blocks on a condition variable while waiting for the cursor to advance,
// then spins briefly on the dependent sequence. Signalled by the sequencer
// on every publish.
class BlockingWaitStrategy {
public:
  template <typename DependentSequence, typename Barrier>
  std::int64_t WaitFor(std::int64_t sequence, const Sequence& cursor,
                       const DependentSequence& dependentSequence,
                       Barrier& barrier) {
    if (cursor.Get() < sequence) {
      std::unique_lock<std::mutex> lock(mutex_);
      while (cursor.Get() < sequence) {
        barrier.CheckAlert();
        condition_.wait(lock);
      }
    }

    std::int64_t availableSequence;
    while ((availableSequence = dependentSequence.Get()) < sequence) {
      barrier.CheckAlert();
      std::this_thread::yield();
    }
    return availableSequence;
  }

  void SignalAllWhenBlocking() {
    std::lock_guard<std::mutex> lock(mutex_);
    condition_.notify_all();
  }

private:
  std::mutex mutex_;
  std::condition_variable condition_;
};

// Lowest-latency strategy: never blocks the OS thread, just yields.
class YieldingWaitStrategy {
public:
  template <typename DependentSequence, typename Barrier>
  std::int64_t WaitFor(std::int64_t sequence, const Sequence& /*cursor*/,
                       const DependentSequence& dependentSequence,
                       Barrier& barrier) {
    std::int64_t availableSequence;
    while ((availableSequence = dependentSequence.Get()) < sequence) {
      barrier.CheckAlert();
      std::this_thread::yield();
    }
    return availableSequence;
  }

  void SignalAllWhenBlocking() {}
};

} // namespace disruptor
