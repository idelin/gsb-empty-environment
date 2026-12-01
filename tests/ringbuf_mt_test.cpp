#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <future>
#include <thread>
#include <vector>

#include <psbpf/psbpf.hpp>

#include "packet.hpp"
#include "test_util.hpp"

using namespace psbpf;
using namespace psbpf_test;

namespace {

// Multiple producers reserve/commit concurrently against a tiny ring so
// wrap padding and CAS contention happen continuously. One consumer drains
// and verifies every packet byte plus per-producer ordering.
void test_mpsc_producers_consumer_wrap() {
  constexpr unsigned kProducers = 6;
  constexpr uint32_t kPerProducer = 4000;
  constexpr uint64_t kTotal = static_cast<uint64_t>(kProducers) * kPerProducer;

  RingBuf ring(4096);
  std::atomic<unsigned> corrupt_packets{0};
  std::vector<std::atomic<uint32_t>> next_local_seq(kProducers);
  for (auto& counter : next_local_seq) counter.store(1U, std::memory_order_relaxed);

  std::thread consumer([&] {
    while (ring.stats().consumer_delivered_records < kTotal) {
      std::vector<Event> batch = ring.drain_batch_copy(BatchLimits{256, 1u << 20});
      for (const Event& event : batch) {
        uint32_t producer = 0;
        uint32_t sequence = 0;
        if (!verify_event(event, producer, sequence) || producer >= kProducers) {
          corrupt_packets.fetch_add(1U, std::memory_order_relaxed);
          continue;
        }
        const uint32_t expected =
            next_local_seq[producer].fetch_add(1U, std::memory_order_relaxed);
        if (sequence != expected) {
          corrupt_packets.fetch_add(1U, std::memory_order_relaxed);
        }
      }
      if (batch.empty()) std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
  });

  Barrier start(kProducers + 1U);
  std::vector<std::thread> producers;
  producers.reserve(kProducers);
  for (unsigned producer_id = 0; producer_id < kProducers; ++producer_id) {
    producers.emplace_back([&, producer_id] {
      start.wait();
      Xorshift64 rng(0x1000ULL + producer_id * 0x9E3779B1ULL);
      for (uint32_t local_seq = 1; local_seq <= kPerProducer; ++local_seq) {
        const std::size_t body_length = static_cast<std::size_t>(rng.below(200));
        std::vector<uint8_t> packet =
            make_packet(producer_id, local_seq, body_length);
        RingBuf::Reservation reservation = ring.try_reserve(packet.size());
        while (!reservation.valid()) {
          std::this_thread::yield();
          reservation = ring.try_reserve(packet.size());
        }
        std::memcpy(reservation.data(), packet.data(), packet.size());
        reservation.commit();
      }
    });
  }

  start.wait();
  for (std::thread& producer : producers) producer.join();

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (ring.stats().consumer_delivered_records < kTotal &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  consumer.join();

  const RingStats stats = ring.stats();
  PSBPF_CHECK_EQ(corrupt_packets.load(std::memory_order_relaxed), 0U);
  PSBPF_CHECK_EQ(stats.reserve_granted, kTotal);
  PSBPF_CHECK_EQ(stats.records_committed, kTotal);
  PSBPF_CHECK_EQ(stats.consumer_delivered_records, kTotal);
  PSBPF_CHECK_EQ(stats.consumer_discarded_records, 0U);
  PSBPF_CHECK(stats.padding_skips > 100U);
  PSBPF_CHECK(stats.peak_used_bytes <= ring.capacity());
}

// Mixed commit/discard traffic from several producers; the consumer must
// skip every DISCARD record and deliver exactly the committed subset with
// intact payloads, even while the ring wraps repeatedly.
void test_mpsc_mixed_discard_and_wrap() {
  constexpr unsigned kProducers = 4;
  constexpr uint32_t kPerProducer = 2000;

  RingBuf ring(2048);
  std::atomic<unsigned> corrupt_packets{0};
  std::atomic<uint64_t> expected_delivered{0};
  std::atomic<uint64_t> expected_discarded{0};
  std::atomic<bool> producers_done{false};

  std::thread consumer([&] {
    while (true) {
      std::vector<Event> batch = ring.drain_batch_copy(BatchLimits{512, 1u << 20});
      for (const Event& event : batch) {
        uint32_t producer = 0;
        uint32_t sequence = 0;
        if (!verify_event(event, producer, sequence)) {
          corrupt_packets.fetch_add(1U, std::memory_order_relaxed);
        }
      }
      if (batch.empty()) {
        if (producers_done.load(std::memory_order_acquire)) break;
        std::this_thread::sleep_for(std::chrono::microseconds(200));
      }
    }
  });

  Barrier start(kProducers + 1U);
  std::vector<std::thread> producers;
  producers.reserve(kProducers);
  for (unsigned producer_id = 0; producer_id < kProducers; ++producer_id) {
    producers.emplace_back([&, producer_id] {
      start.wait();
      for (uint32_t local_seq = 1; local_seq <= kPerProducer; ++local_seq) {
        const std::size_t body_length = (local_seq * 13U + producer_id * 7U) % 180U;
        std::vector<uint8_t> packet =
            make_packet(producer_id, local_seq, body_length);
        RingBuf::Reservation reservation = ring.try_reserve(packet.size());
        while (!reservation.valid()) {
          std::this_thread::yield();
          reservation = ring.try_reserve(packet.size());
        }
        std::memcpy(reservation.data(), packet.data(), packet.size());
        if (local_seq % 7U == 0U) {
          reservation.discard();
          expected_discarded.fetch_add(1U, std::memory_order_relaxed);
        } else {
          reservation.commit();
          expected_delivered.fetch_add(1U, std::memory_order_relaxed);
        }
      }
    });
  }
  start.wait();
  for (std::thread& producer : producers) producer.join();
  producers_done.store(true, std::memory_order_release);

  const uint64_t target_delivered = expected_delivered.load();
  const uint64_t target_discarded = expected_discarded.load();
  consumer.join();

  const RingStats stats = ring.stats();
  PSBPF_CHECK_EQ(corrupt_packets.load(std::memory_order_relaxed), 0U);
  PSBPF_CHECK_EQ(stats.consumer_delivered_records, target_delivered);
  PSBPF_CHECK_EQ(stats.consumer_discarded_records, target_discarded);
  PSBPF_CHECK_EQ(stats.producer_discards, target_discarded);
  PSBPF_CHECK(stats.padding_skips > 0U);
}

// A consumer blocked in read_batch must stay blocked while the head record is
// BUSY and must wake and return the batch shortly after commit.
void test_blocking_consumer_wakes_on_commit() {
  RingBuf ring(4096);
  RingBuf::Reservation reservation = ring.try_reserve(64);
  PSBPF_CHECK(reservation.valid());
  std::memset(reservation.data(), 0x5A, 64);

  std::promise<std::vector<Event>> result_promise;
  std::future<std::vector<Event>> result_future = result_promise.get_future();
  std::thread consumer([&] {
    std::vector<Event> batch = ring.read_batch(
        std::chrono::milliseconds(120), BatchLimits{},
        std::chrono::milliseconds(5000));
    result_promise.set_value(std::move(batch));
  });

  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  PSBPF_CHECK(result_future.wait_for(std::chrono::milliseconds(20)) ==
              std::future_status::timeout);
  PSBPF_CHECK(ring.head_is_busy());

  reservation.commit();
  PSBPF_CHECK(result_future.wait_for(std::chrono::seconds(3)) ==
              std::future_status::ready);
  consumer.join();

  std::vector<Event> batch = result_future.get();
  PSBPF_CHECK_EQ(batch.size(), 1U);
  PSBPF_CHECK_EQ(batch[0].payload.size(), 64U);
  PSBPF_CHECK(batch[0].payload[0] == 0x5A);
  PSBPF_CHECK(batch[0].payload[63] == 0x5A);
}

// Producer-side backpressure under contention: a full ring makes try_reserve
// fail; consumers draining eventually unblock producers without loss.
void test_backpressure_recovery_under_threads() {
  constexpr unsigned kProducers = 3;
  constexpr uint32_t kPerProducer = 1000;
  RingBuf ring(1024);
  std::atomic<uint64_t> produced{0};
  std::atomic<unsigned> failed_retries_seen{0};
  std::atomic<bool> consumer_done{false};

  std::thread consumer([&] {
    uint64_t received = 0;
    while (received < static_cast<uint64_t>(kProducers) * kPerProducer) {
      std::vector<Event> batch = ring.drain_batch_copy(BatchLimits{64, 0});
      received += batch.size();
      if (batch.empty()) std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    consumer_done.store(true, std::memory_order_release);
  });

  Barrier start(kProducers + 1U);
  std::vector<std::thread> producers;
  for (unsigned id = 0; id < kProducers; ++id) {
    producers.emplace_back([&, id] {
      start.wait();
      for (uint32_t i = 1; i <= kPerProducer; ++i) {
        const std::vector<uint8_t> packet = make_packet(id, i, 40);
        RingBuf::Reservation reservation = ring.try_reserve(packet.size());
        int retries = 0;
        while (!reservation.valid()) {
          if ((++retries & 0xFF) == 0) failed_retries_seen.fetch_add(1U);
          std::this_thread::yield();
          reservation = ring.try_reserve(packet.size());
        }
        std::memcpy(reservation.data(), packet.data(), packet.size());
        reservation.commit();
        produced.fetch_add(1U, std::memory_order_relaxed);
      }
    });
  }
  start.wait();
  for (std::thread& producer : producers) producer.join();

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (!consumer_done.load(std::memory_order_acquire) &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  consumer.join();

  PSBPF_CHECK_EQ(produced.load(), static_cast<uint64_t>(kProducers) * kPerProducer);
  PSBPF_CHECK(consumer_done.load());
  const RingStats stats = ring.stats();
  PSBPF_CHECK_EQ(stats.consumer_delivered_records,
                 static_cast<uint64_t>(kProducers) * kPerProducer);
  PSBPF_CHECK(stats.reserve_rejected_full > 0U || failed_retries_seen.load() > 0U);
  PSBPF_CHECK(stats.peak_used_bytes <= ring.capacity());
}

}  // namespace

PSBPF_TEST_MAIN(
    "ringbuf-mt",
    {"mpsc-producers-consumer-wrap", test_mpsc_producers_consumer_wrap},
    {"mpsc-mixed-discard-wrap", test_mpsc_mixed_discard_and_wrap},
    {"blocking-consumer-wakes-on-commit", test_blocking_consumer_wakes_on_commit},
    {"backpressure-recovery-under-threads", test_backpressure_recovery_under_threads})
