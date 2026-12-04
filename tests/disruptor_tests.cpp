#include <algorithm>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

#include "disruptor/disruptor.hpp"

namespace {

int g_failures = 0;

#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "CHECK failed %s:%d: %s\n", __FILE__, __LINE__,   \
                   #cond);                                                   \
      ++g_failures;                                                          \
    }                                                                        \
  } while (0)

void WaitUntil(const std::atomic<std::int64_t>& counter, std::int64_t target) {
  while (counter.load(std::memory_order_acquire) < target) {
    std::this_thread::yield();
  }
}

// 1. Single producer, batch publish, contiguous in-order delivery.
void TestSingleProducerBatch() {
  struct Event {
    std::int64_t value = -1;
  };

  constexpr std::int64_t kCount = 100000;
  disruptor::Disruptor<Event> disruptor(1024, disruptor::ProducerType::kSingle);

  struct Handler {
    std::int64_t lastSequence = -1;
    std::int64_t lastValue = -1;
    std::atomic<std::int64_t> processed{0};
    int failures = 0;
    void operator()(Event& event, std::int64_t sequence, bool /*eob*/) {
      if (sequence != lastSequence + 1 || event.value != lastValue + 1) {
        ++failures;
      }
      lastSequence = sequence;
      lastValue = event.value;
      processed.fetch_add(1, std::memory_order_release);
    }
  } handler;

  disruptor.HandleEventsWith(handler);
  disruptor.Start();

  auto& ring = disruptor.GetRingBuffer();
  std::int64_t value = 0;
  while (value < kCount) {
    const std::int64_t batch = std::min<std::int64_t>(7, kCount - value);
    ring.PublishEvents(batch,
                       [&](Event& e, std::int64_t) { e.value = value++; });
  }

  WaitUntil(handler.processed, kCount);
  disruptor.Shutdown();

  CHECK(handler.failures == 0);
  CHECK(handler.lastValue == kCount - 1);
  std::printf("ok: single producer batch publish\n");
}

// 2. Multi-producer stress: out-of-order commits must not create visibility
//    holes; every event delivered exactly once.
void TestMultiProducerNoGapsNoDuplicates() {
  struct Event {
    std::int64_t producer = -1;
    std::int64_t counter = -1;
  };

  constexpr std::int64_t kProducers = 4;
  constexpr std::int64_t kPerProducer = 100000;
  constexpr std::int64_t kTotal = kProducers * kPerProducer;

  disruptor::Disruptor<Event> disruptor(1024, disruptor::ProducerType::kMulti);

  struct Handler {
    std::int64_t expected[kProducers] = {};
    std::atomic<std::int64_t> processed{0};
    int failures = 0;
    void operator()(Event& event, std::int64_t /*seq*/, bool /*eob*/) {
      if (event.producer < 0 || event.producer >= kProducers) {
        ++failures;
        return;
      }
      const auto p = static_cast<std::size_t>(event.producer);
      if (event.counter != expected[p]) {
        ++failures;
      } else {
        ++expected[p];
      }
      processed.fetch_add(1, std::memory_order_release);
    }
  } handler;

  disruptor.HandleEventsWith(handler);
  disruptor.Start();

  auto& ring = disruptor.GetRingBuffer();
  std::vector<std::thread> producers;
  producers.reserve(kProducers);
  for (std::int64_t p = 0; p < kProducers; ++p) {
    producers.emplace_back([&ring, p] {
      std::int64_t counter = 0;
      while (counter < kPerProducer) {
        // Mix single and batched publishes to maximise interleavings.
        const std::int64_t batch =
            std::min<std::int64_t>((counter % 3) + 1, kPerProducer - counter);
        ring.PublishEvents(batch, [&](Event& e, std::int64_t) {
          e.producer = p;
          e.counter = counter++;
        });
      }
    });
  }
  for (auto& t : producers) {
    t.join();
  }

  WaitUntil(handler.processed, kTotal);
  disruptor.Shutdown();

  CHECK(handler.failures == 0);
  for (std::int64_t p = 0; p < kProducers; ++p) {
    CHECK(handler.expected[static_cast<std::size_t>(p)] == kPerProducer);
  }
  std::printf("ok: multi producer no gaps / no duplicates (%" PRId64
              " events)\n",
              kTotal);
}

// 3. Pipeline P -> C1 -> C2: strict stage ordering.
void TestPipelineOrder() {
  struct Event {
    std::int64_t value = -1;
    std::int64_t stage1Seq = -1;
    std::int64_t stage2Seq = -1;
  };

  constexpr std::int64_t kCount = 200000;
  disruptor::Disruptor<Event> disruptor(1024, disruptor::ProducerType::kSingle);

  struct Stage1 {
    std::int64_t expected = 0;
    int failures = 0;
    void operator()(Event& event, std::int64_t, bool) {
      if (event.value != expected) {
        ++failures;
      }
      ++expected;
      event.stage1Seq = event.value;
    }
  } stage1;

  struct Stage2 {
    std::int64_t expected = 0;
    std::atomic<std::int64_t> processed{0};
    int failures = 0;
    void operator()(Event& event, std::int64_t, bool) {
      // stage1Seq must have been written by C1 for *this* round; a stale
      // value from a previous wrap would not match event.value.
      if (event.value != expected || event.stage1Seq != event.value) {
        ++failures;
      }
      ++expected;
      event.stage2Seq = event.value;
      processed.fetch_add(1, std::memory_order_release);
    }
  } stage2;

  auto g1 = disruptor.HandleEventsWith(stage1);
  g1.Then(stage2);
  disruptor.Start();

  auto& ring = disruptor.GetRingBuffer();
  for (std::int64_t i = 0; i < kCount; ++i) {
    ring.PublishEvent([i](Event& e, std::int64_t) { e.value = i; });
  }

  WaitUntil(stage2.processed, kCount);
  disruptor.Shutdown();

  CHECK(stage1.failures == 0);
  CHECK(stage2.failures == 0);
  std::printf("ok: pipeline P -> C1 -> C2 ordering\n");
}

// 4. Diamond P -> {C1, C2} -> C3: C3 must observe both branches complete.
void TestDiamondTopology() {
  struct Event {
    std::int64_t value = -1;
    std::int64_t done1 = -1;
    std::int64_t done2 = -1;
  };

  constexpr std::int64_t kCount = 200000;
  disruptor::Disruptor<Event> disruptor(1024, disruptor::ProducerType::kMulti);

  struct Branch1 {
    void operator()(Event& event, std::int64_t, bool) {
      event.done1 = event.value;
    }
  } branch1;
  struct Branch2 {
    void operator()(Event& event, std::int64_t, bool) {
      event.done2 = event.value;
    }
  } branch2;

  struct Join {
    std::atomic<std::int64_t> processed{0};
    int failures = 0;
    void operator()(Event& event, std::int64_t, bool) {
      if (event.done1 != event.value || event.done2 != event.value) {
        ++failures;
      }
      processed.fetch_add(1, std::memory_order_release);
    }
  } join;

  auto fanOut = disruptor.HandleEventsWith(branch1, branch2);
  fanOut.Then(join);
  disruptor.Start();

  auto& ring = disruptor.GetRingBuffer();
  constexpr std::int64_t kProducers = 3;
  std::vector<std::thread> producers;
  for (std::int64_t p = 0; p < kProducers; ++p) {
    producers.emplace_back([&ring, p] {
      for (std::int64_t i = p; i < kCount; i += kProducers) {
        ring.PublishEvent([i](Event& e, std::int64_t) { e.value = i; });
      }
    });
  }
  for (auto& t : producers) {
    t.join();
  }

  WaitUntil(join.processed, kCount);
  disruptor.Shutdown();

  CHECK(join.failures == 0);
  std::printf("ok: diamond P -> {C1, C2} -> C3 join ordering\n");
}

// 5. Back-pressure: bounded buffer never overwritten; TryNext honours
//    capacity; dynamic gating add/remove unblocks producers.
void TestBackpressureAndDynamicGating() {
  disruptor::BlockingWaitStrategy waitStrategy;
  disruptor::RingBuffer<std::int64_t> ring(disruptor::ProducerType::kMulti, 8,
                                           waitStrategy);

  disruptor::Sequence gating;
  ring.AddGatingSequences({&gating});

  // Fill the whole buffer; the next claim must fail non-blocking.
  for (std::int64_t i = 0; i < 8; ++i) {
    std::int64_t seq = -1;
    CHECK(ring.TryNext(seq));
    CHECK(seq == i);
    ring.Get(seq) = seq;
    ring.Publish(seq);
  }
  std::int64_t seq = -1;
  CHECK(!ring.TryNext(seq));
  CHECK(!ring.HasAvailableCapacity(1));
  CHECK(ring.GetRemainingCapacity() == 0);

  // Advancing the gating consumer frees exactly one slot.
  gating.Set(0);
  CHECK(ring.TryNext(seq));
  CHECK(seq == 8);
  ring.Publish(seq);
  CHECK(!ring.TryNext(seq));

  // A producer blocked in Next() must resume once the gating sequence is
  // removed dynamically.
  gating.Set(1);
  std::atomic<bool> producerDone{false};
  std::thread producer([&] {
    const std::int64_t hi = ring.Next(8); // blocks until capacity frees
    ring.Publish(hi - 7, hi);
    producerDone.store(true, std::memory_order_release);
  });

  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  CHECK(!producerDone.load(std::memory_order_acquire));
  CHECK(ring.RemoveGatingSequence(&gating));
  CHECK(!ring.RemoveGatingSequence(&gating)); // already removed
  producer.join();
  CHECK(producerDone.load(std::memory_order_acquire));
  CHECK(ring.GetCursor() == 16);
  std::printf("ok: back-pressure, TryNext, dynamic gating add/remove\n");
}

// 6. Multi-producer visibility hole: GetHighestPublishedSequence stops at the
//    first uncommitted slot.
void TestHighestPublishedSequence() {
  disruptor::BlockingWaitStrategy waitStrategy;
  disruptor::MultiProducerSequencer<disruptor::BlockingWaitStrategy> sequencer(
      8, waitStrategy);

  const std::int64_t seq0 = sequencer.Next(); // 0
  const std::int64_t seq1 = sequencer.Next(); // 1
  CHECK(seq0 == 0 && seq1 == 1);

  // Commit out of order: slot 1 first, slot 0 still pending.
  sequencer.Publish(seq1);
  CHECK(!sequencer.IsAvailable(0));
  CHECK(sequencer.IsAvailable(1));
  CHECK(sequencer.GetHighestPublishedSequence(0, 1) == -1);

  sequencer.Publish(seq0);
  CHECK(sequencer.GetHighestPublishedSequence(0, 1) == 1);
  std::printf("ok: highest published sequence / visibility hole\n");
}

// 7. Alert mechanism: a consumer blocked in WaitFor wakes up on shutdown.
void TestAlertShutdown() {
  struct Event {
    std::int64_t value = 0;
  };

  disruptor::Disruptor<Event> disruptor(16, disruptor::ProducerType::kSingle);
  struct Handler {
    std::atomic<std::int64_t> processed{0};
    void operator()(Event&, std::int64_t, bool) {
      processed.fetch_add(1, std::memory_order_release);
    }
  } handler;

  disruptor.HandleEventsWith(handler);
  disruptor.Start();

  const auto start = std::chrono::steady_clock::now();
  disruptor.Shutdown(); // no events ever published; must not hang
  const auto elapsed = std::chrono::steady_clock::now() - start;

  CHECK(elapsed < std::chrono::seconds(5));
  std::printf("ok: alert wakes blocked consumer on shutdown\n");
}

} // namespace

int main() {
  TestSingleProducerBatch();
  TestMultiProducerNoGapsNoDuplicates();
  TestPipelineOrder();
  TestDiamondTopology();
  TestBackpressureAndDynamicGating();
  TestHighestPublishedSequence();
  TestAlertShutdown();

  if (g_failures != 0) {
    std::fprintf(stderr, "FAILED: %d check(s)\n", g_failures);
    return EXIT_FAILURE;
  }
  std::printf("ALL TESTS PASSED\n");
  return EXIT_SUCCESS;
}
