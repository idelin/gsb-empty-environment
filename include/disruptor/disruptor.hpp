#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "event_processor.hpp"
#include "ring_buffer.hpp"
#include "sequence.hpp"
#include "sequence_barrier.hpp"
#include "wait_strategy.hpp"

namespace disruptor {

template <typename T, typename WaitStrategyT> class Disruptor;

// A group of consumers whose sequences can be used as the dependency of a
// downstream stage: group.Then(handlers...) wires handlers behind
// min(group sequences), enabling both pipelines and diamond topologies.
template <typename T, typename WaitStrategyT = BlockingWaitStrategy>
class EventHandlerGroup {
public:
  EventHandlerGroup(Disruptor<T, WaitStrategyT>& disruptor,
                    std::vector<Sequence*> sequences)
      : disruptor_(disruptor), sequences_(std::move(sequences)) {}

  template <typename... Handlers>
  EventHandlerGroup Then(Handlers&... handlers) {
    return disruptor_.CreateEventProcessors(sequences_, handlers...);
  }

  // Union of two groups' sequences, for joining parallel branches.
  EventHandlerGroup And(const EventHandlerGroup& other) const {
    std::vector<Sequence*> combined = sequences_;
    combined.insert(combined.end(), other.sequences_.begin(),
                    other.sequences_.end());
    return EventHandlerGroup(disruptor_, std::move(combined));
  }

  const std::vector<Sequence*>& GetSequences() const { return sequences_; }

private:
  Disruptor<T, WaitStrategyT>& disruptor_;
  std::vector<Sequence*> sequences_;
};

template <typename T, typename WaitStrategyT = BlockingWaitStrategy>
class Disruptor {
public:
  explicit Disruptor(std::size_t bufferSize,
                     ProducerType producerType = ProducerType::kMulti)
      : ownedWaitStrategy_(std::make_unique<WaitStrategyT>()),
        ringBuffer_(producerType, bufferSize, *ownedWaitStrategy_) {}

  Disruptor(std::size_t bufferSize, ProducerType producerType,
            WaitStrategyT& waitStrategy)
      : ringBuffer_(producerType, bufferSize, waitStrategy) {}

  Disruptor(const Disruptor&) = delete;
  Disruptor& operator=(const Disruptor&) = delete;

  // First stage: handlers consume directly from the ring cursor. Multiple
  // handlers in one call run concurrently (diamond fan-out).
  template <typename... Handlers>
  EventHandlerGroup<T, WaitStrategyT> HandleEventsWith(Handlers&... handlers) {
    return CreateEventProcessors({}, handlers...);
  }

  template <typename... Handlers>
  EventHandlerGroup<T, WaitStrategyT>
  CreateEventProcessors(const std::vector<Sequence*>& barrierSequences,
                        Handlers&... handlers) {
    if (started_.load(std::memory_order_acquire)) {
      throw std::runtime_error(
          "consumers must be registered before Disruptor::Start()");
    }

    std::vector<Sequence*> processorSequences;
    processorSequences.reserve(sizeof...(handlers));
    (CreateEventProcessor(barrierSequences, handlers, processorSequences),
     ...);
    ringBuffer_.AddGatingSequences(processorSequences);
    return EventHandlerGroup<T, WaitStrategyT>(*this,
                                               std::move(processorSequences));
  }

  void Start() {
    bool expected = false;
    if (!started_.compare_exchange_strong(expected, true,
                                          std::memory_order_acq_rel)) {
      throw std::runtime_error("Disruptor::Start() must only be called once");
    }
    threads_.reserve(processors_.size());
    for (auto& processor : processors_) {
      threads_.emplace_back([proc = processor.get()] { proc->Run(); });
    }
  }

  // Alerts every consumer (waking blocked waits) and joins their threads.
  void Shutdown() {
    for (auto& processor : processors_) {
      processor->Halt();
    }
    for (auto& thread : threads_) {
      if (thread.joinable()) {
        thread.join();
      }
    }
  }

  RingBuffer<T, WaitStrategyT>& GetRingBuffer() { return ringBuffer_; }
  std::int64_t GetCursor() const { return ringBuffer_.GetCursor(); }

  // Dynamic topology: add/remove gating consumers at runtime.
  void AddGatingSequences(const std::vector<Sequence*>& sequences) {
    ringBuffer_.AddGatingSequences(sequences);
  }
  bool RemoveGatingSequence(Sequence* sequence) {
    return ringBuffer_.RemoveGatingSequence(sequence);
  }

private:
  struct IProcessor {
    virtual ~IProcessor() = default;
    virtual void Run() = 0;
    virtual void Halt() = 0;
  };

  template <typename EventHandlerT>
  struct ProcessorHolder final : IProcessor {
    ProcessorHolder(RingBuffer<T, WaitStrategyT>& ringBuffer,
                    SequenceBarrier<WaitStrategyT>& barrier,
                    EventHandlerT& handler)
        : processor(ringBuffer, barrier, handler) {}

    void Run() override { processor.Run(); }
    void Halt() override { processor.Halt(); }

    BatchEventProcessor<T, WaitStrategyT, EventHandlerT> processor;
  };

  template <typename EventHandlerT>
  void CreateEventProcessor(const std::vector<Sequence*>& barrierSequences,
                            EventHandlerT& handler,
                            std::vector<Sequence*>& processorSequences) {
    barriers_.push_back(
        std::make_unique<SequenceBarrier<WaitStrategyT>>(
            ringBuffer_.NewBarrier(barrierSequences)));
    auto holder = std::make_unique<ProcessorHolder<EventHandlerT>>(
        ringBuffer_, *barriers_.back(), handler);
    processorSequences.push_back(&holder->processor.GetSequence());
    processors_.push_back(std::move(holder));
  }

  std::unique_ptr<WaitStrategyT> ownedWaitStrategy_;
  RingBuffer<T, WaitStrategyT> ringBuffer_;
  std::vector<std::unique_ptr<SequenceBarrier<WaitStrategyT>>> barriers_;
  std::vector<std::unique_ptr<IProcessor>> processors_;
  std::vector<std::thread> threads_;
  std::atomic<bool> started_{false};
};

} // namespace disruptor
