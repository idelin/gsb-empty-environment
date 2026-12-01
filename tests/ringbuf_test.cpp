#include <chrono>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

#include <psbpf/psbpf.hpp>

#include "packet.hpp"
#include "test_util.hpp"

using namespace psbpf;
using namespace psbpf_test;

namespace {

void test_capacity_and_map_info() {
  RingBuf rounded(100);
  PSBPF_CHECK_EQ(rounded.capacity(), 128U);
  PSBPF_CHECK_EQ(rounded.max_payload(), 120U);

  RingBuf exact(64);
  PSBPF_CHECK_EQ(exact.capacity(), 64U);

  RingBuf large(100000);
  PSBPF_CHECK_EQ(large.capacity(), 131072U);

  const BpfMapInfo info = rounded.map_info();
  PSBPF_CHECK(info.type == BpfMapType::RingBuf);
}

void test_reserve_commit_drain() {
  RingBuf ring(4096);
  const std::vector<uint8_t> packet = make_packet(1, 1, 100);

  RingBuf::Reservation reservation = ring.try_reserve(packet.size());
  PSBPF_CHECK(reservation.valid());
  PSBPF_CHECK(!reservation.finished());
  PSBPF_CHECK_EQ(reservation.size(), packet.size());
  std::memcpy(reservation.data(), packet.data(), packet.size());
  const uint32_t ticket_sequence = reservation.sequence();
  PSBPF_CHECK_EQ(ticket_sequence, 1U);
  reservation.commit();
  PSBPF_CHECK(reservation.finished());

  std::vector<Event> batch = ring.drain_batch_copy(BatchLimits{});
  PSBPF_CHECK_EQ(batch.size(), 1U);
  PSBPF_CHECK_EQ(batch[0].lap, 0U);  // first record lives in lap 0
  uint32_t producer = 0;
  uint32_t sequence = 0;
  PSBPF_CHECK(verify_event(batch[0], producer, sequence));
  PSBPF_CHECK_EQ(producer, 1U);
  PSBPF_CHECK_EQ(sequence, 1U);

  const RingStats stats = ring.stats();
  PSBPF_CHECK_EQ(stats.reserve_granted, 1U);
  PSBPF_CHECK_EQ(stats.records_committed, 1U);
  PSBPF_CHECK_EQ(stats.consumer_delivered_records, 1U);
  PSBPF_CHECK_EQ(stats.consumer_delivered_bytes, packet.size());
  PSBPF_CHECK_EQ(stats.consumer_discarded_records, 0U);
}

void test_busy_blocks_consumer_and_head_of_line() {
  RingBuf ring(4096);

  RingBuf::Reservation busy = ring.try_reserve(64);
  PSBPF_CHECK(busy.valid());
  std::memset(busy.data(), 0xAB, 64);
  PSBPF_CHECK(ring.head_is_busy());

  std::vector<Event> blocked = ring.drain_batch_copy(BatchLimits{});
  PSBPF_CHECK_EQ(blocked.size(), 0U);
  PSBPF_CHECK(ring.stats().head_not_ready_encounters >= 1U);

  // A committed record behind the BUSY head cannot bypass it.
  RingBuf::Reservation behind = ring.try_reserve(32);
  PSBPF_CHECK(behind.valid());
  std::memset(behind.data(), 0xCD, 32);
  behind.commit();
  PSBPF_CHECK_EQ(ring.drain_batch_copy(BatchLimits{}).size(), 0U);

  busy.commit();
  std::vector<Event> batch = ring.drain_batch_copy(BatchLimits{});
  PSBPF_CHECK_EQ(batch.size(), 2U);
  PSBPF_CHECK_EQ(batch[0].payload.size(), 64U);
  PSBPF_CHECK(batch[0].payload[0] == 0xAB);
  PSBPF_CHECK(batch[0].payload[63] == 0xAB);
  PSBPF_CHECK_EQ(batch[1].payload.size(), 32U);
  PSBPF_CHECK(batch[1].payload[0] == 0xCD);
  PSBPF_CHECK(!ring.head_is_busy());
}

void test_discard_skips_record_and_counts() {
  RingBuf ring(8192);

  RingBuf::Reservation first = ring.try_reserve(10);
  PSBPF_CHECK(first.valid());
  std::memset(first.data(), 'A', 10);
  first.commit();

  RingBuf::Reservation dropped = ring.try_reserve(20);
  PSBPF_CHECK(dropped.valid());
  std::memset(dropped.data(), 'B', 20);
  dropped.discard();
  PSBPF_CHECK(dropped.finished());

  RingBuf::Reservation third = ring.try_reserve(30);
  PSBPF_CHECK(third.valid());
  std::memset(third.data(), 'C', 30);
  third.commit();

  std::vector<Event> batch = ring.drain_batch_copy(BatchLimits{});
  PSBPF_CHECK_EQ(batch.size(), 2U);
  PSBPF_CHECK_EQ(batch[0].payload.size(), 10U);
  PSBPF_CHECK(batch[0].payload[0] == 'A');
  PSBPF_CHECK_EQ(batch[1].payload.size(), 30U);
  PSBPF_CHECK(batch[1].payload[0] == 'C');

  const RingStats stats = ring.stats();
  PSBPF_CHECK_EQ(stats.producer_discards, 1U);
  PSBPF_CHECK_EQ(stats.consumer_discarded_records, 1U);
  PSBPF_CHECK_EQ(stats.consumer_delivered_records, 2U);
}

void test_reservation_auto_discard_on_destruction() {
  RingBuf ring(4096);
  {
    RingBuf::Reservation pending = ring.try_reserve(16);
    PSBPF_CHECK(pending.valid());
    std::memset(pending.data(), 0x11, 16);
    // Neither commit() nor discard(): the destructor must discard safely.
  }
  std::vector<Event> batch = ring.drain_batch_copy(BatchLimits{});
  PSBPF_CHECK_EQ(batch.size(), 0U);
  PSBPF_CHECK_EQ(ring.stats().producer_discards, 1U);
  PSBPF_CHECK_EQ(ring.stats().consumer_discarded_records, 1U);
}

void test_zero_length_payload() {
  RingBuf ring(256);
  PSBPF_CHECK(ring.publish(nullptr, 0));
  std::vector<Event> batch = ring.drain_batch_copy(BatchLimits{});
  PSBPF_CHECK_EQ(batch.size(), 1U);
  PSBPF_CHECK_EQ(batch[0].payload.size(), 0U);
}

void test_wrap_padding_keeps_records_contiguous() {
  RingBuf ring(256);

  // Record A: 200-byte payload -> 208-byte record, fits at offset 0.
  {
    RingBuf::Reservation reservation = ring.try_reserve(200);
    PSBPF_CHECK(reservation.valid());
    for (std::size_t i = 0; i < 200; ++i) {
      reservation.data()[i] = static_cast<uint8_t>(i & 0xFFU);
    }
    reservation.commit();
  }
  std::vector<Event> first = ring.drain_batch_copy(BatchLimits{});
  PSBPF_CHECK_EQ(first.size(), 1U);
  PSBPF_CHECK_EQ(first[0].payload.size(), 200U);
  PSBPF_CHECK(first[0].payload[199] == static_cast<uint8_t>(199 & 0xFF));
  PSBPF_CHECK_EQ(ring.consumer_position(), 208ULL);

  // Record B: 72-byte payload -> 80-byte record. At producer offset 208
  // the tail room is 48 bytes, so a 48-byte padding gap is inserted and B
  // is written contiguously at physical offset 0.
  {
    RingBuf::Reservation reservation = ring.try_reserve(72);
    PSBPF_CHECK(reservation.valid());
    for (std::size_t i = 0; i < 72; ++i) {
      reservation.data()[i] = static_cast<uint8_t>((0x40U + i) & 0xFFU);
    }
    reservation.commit();
  }
  std::vector<Event> second = ring.drain_batch_copy(BatchLimits{});
  PSBPF_CHECK_EQ(second.size(), 1U);
  PSBPF_CHECK_EQ(second[0].payload.size(), 72U);
  for (std::size_t i = 0; i < 72; ++i) {
    PSBPF_CHECK(second[0].payload[i] == static_cast<uint8_t>((0x40U + i) & 0xFFU));
  }
  PSBPF_CHECK(ring.stats().padding_skips >= 1U);
  PSBPF_CHECK_EQ(ring.consumer_position(), 336ULL);
  PSBPF_CHECK_EQ(ring.producer_position(), 336ULL);
}

void test_wrap_many_sizes_no_corruption() {
  RingBuf ring(1024);
  Xorshift64 rng(777);
  std::vector<Event> all;
  uint32_t expected_sequence = 1;

  auto drain_into = [&] {
    std::vector<Event> batch = ring.drain_batch_copy(BatchLimits{});
    for (Event& event : batch) all.push_back(std::move(event));
  };

  for (int iteration = 0; iteration < 6000; ++iteration) {
    const std::size_t body_length = static_cast<std::size_t>(rng.below(300));
    std::vector<uint8_t> packet = make_packet(1, expected_sequence, body_length);
    RingBuf::Reservation reservation = ring.try_reserve(packet.size());
    if (!reservation.valid()) {
      drain_into();
      reservation = ring.try_reserve(packet.size());
    }
    PSBPF_CHECK(reservation.valid());
    std::memcpy(reservation.data(), packet.data(), packet.size());
    reservation.commit();
    ++expected_sequence;
    if ((iteration & 7) == 0) drain_into();
  }
  drain_into();

  const uint32_t total = expected_sequence - 1U;
  PSBPF_CHECK_EQ(static_cast<uint32_t>(all.size()), total);
  for (uint32_t i = 0; i < total; ++i) {
    uint32_t producer = 0;
    uint32_t sequence = 0;
    PSBPF_CHECK(verify_event(all[i], producer, sequence));
    PSBPF_CHECK_EQ(producer, 1U);
    PSBPF_CHECK_EQ(sequence, i + 1U);
  }
  const RingStats stats = ring.stats();
  PSBPF_CHECK_EQ(stats.consumer_delivered_records, static_cast<uint64_t>(total));
  PSBPF_CHECK_EQ(stats.consumer_discarded_records, 0U);
  PSBPF_CHECK(stats.padding_skips > 0U);
  PSBPF_CHECK(stats.peak_used_bytes <= ring.capacity());
}

void test_batch_limits_records_and_bytes() {
  RingBuf ring(65536);
  for (uint32_t i = 1; i <= 10; ++i) {
    const std::vector<uint8_t> packet = make_packet(2, i, 84);  // 100 B total
    PSBPF_CHECK(ring.publish_bytes(packet));
  }

  std::vector<Event> by_records = ring.drain_batch_copy(BatchLimits{3, 0});
  PSBPF_CHECK_EQ(by_records.size(), 3U);

  // Each record payload is exactly 100 bytes; a 300-byte soft target fills 3.
  std::vector<Event> by_bytes = ring.drain_batch_copy(BatchLimits{0, 300});
  PSBPF_CHECK_EQ(by_bytes.size(), 3U);

  // A 250-byte target still completes the third 100-byte record (soft cap).
  std::vector<Event> by_bytes_250 = ring.drain_batch_copy(BatchLimits{0, 250});
  PSBPF_CHECK_EQ(by_bytes_250.size(), 3U);

  std::vector<Event> last = ring.drain_batch_copy(BatchLimits{});
  PSBPF_CHECK_EQ(last.size(), 1U);

  uint32_t producer = 0;
  uint32_t sequence = 0;
  PSBPF_CHECK(verify_event(last[0], producer, sequence));
  PSBPF_CHECK_EQ(sequence, 10U);
}

void test_read_batch_time_window_coalesces() {
  RingBuf ring(65536);
  std::thread producer([&] {
    for (uint32_t i = 1; i <= 5; ++i) {
      const std::vector<uint8_t> packet = make_packet(7, i, 40);
      bool published = false;
      for (int attempt = 0; attempt < 200 && !published; ++attempt) {
        published = ring.publish_bytes(packet);
        if (!published) std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      PSBPF_CHECK(published);
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  });

  const std::vector<Event> batch = ring.read_batch(
      std::chrono::milliseconds(250), BatchLimits{},
      std::chrono::milliseconds(3000));
  producer.join();

  PSBPF_CHECK_EQ(batch.size(), 5U);
  for (uint32_t i = 0; i < 5; ++i) {
    uint32_t producer = 0;
    uint32_t sequence = 0;
    PSBPF_CHECK(verify_event(batch[i], producer, sequence));
    PSBPF_CHECK_EQ(producer, 7U);
    PSBPF_CHECK_EQ(sequence, i + 1U);
  }
}

void test_read_batch_zero_window_is_non_blocking() {
  RingBuf ring(4096);
  const std::vector<uint8_t> packet = make_packet(3, 1, 16);
  PSBPF_CHECK(ring.publish(packet.data(), packet.size()));
  const std::vector<Event> batch = ring.read_batch(
      std::chrono::milliseconds(0), BatchLimits{},
      std::chrono::milliseconds(100));
  PSBPF_CHECK_EQ(batch.size(), 1U);
}

void test_backpressure_full_and_watermark() {
  RingBuf ring(512);
  std::size_t granted = 0;
  while (true) {
    RingBuf::Reservation reservation = ring.try_reserve(64);
    if (!reservation.valid()) break;
    std::memset(reservation.data(), 1, 64);
    reservation.commit();
    ++granted;
  }
  PSBPF_CHECK(granted >= 6U);
  const RingStats full_stats = ring.stats();
  PSBPF_CHECK(full_stats.reserve_rejected_full >= 1U);
  PSBPF_CHECK(full_stats.peak_used_bytes > 0U);
  PSBPF_CHECK(full_stats.peak_used_bytes <= ring.capacity());

  // Consuming two records relieves backpressure.
  std::vector<Event> two = ring.drain_batch_copy(BatchLimits{2, 0});
  PSBPF_CHECK_EQ(two.size(), 2U);

  RingBuf::Reservation extra = ring.try_reserve(64);
  PSBPF_CHECK(extra.valid());
  extra.discard();

  std::vector<Event> rest = ring.drain_batch_copy(BatchLimits{});
  PSBPF_CHECK(rest.size() == granted - 2U);

  const RingStats final_stats = ring.stats();
  PSBPF_CHECK_EQ(final_stats.consumer_delivered_records,
                 static_cast<uint64_t>(granted));
  PSBPF_CHECK_EQ(final_stats.consumer_discarded_records, 1U);
  PSBPF_CHECK_EQ(final_stats.producer_discards, 1U);
}

}  // namespace

PSBPF_TEST_MAIN(
    "ringbuf-single-thread",
    {"capacity-and-map-info", test_capacity_and_map_info},
    {"reserve-commit-drain", test_reserve_commit_drain},
    {"busy-blocks-consumer-head-of-line", test_busy_blocks_consumer_and_head_of_line},
    {"discard-skips-record-and-counts", test_discard_skips_record_and_counts},
    {"reservation-auto-discard", test_reservation_auto_discard_on_destruction},
    {"zero-length-payload", test_zero_length_payload},
    {"wrap-padding-contiguous", test_wrap_padding_keeps_records_contiguous},
    {"wrap-many-sizes-no-corruption", test_wrap_many_sizes_no_corruption},
    {"batch-limits-records-and-bytes", test_batch_limits_records_and_bytes},
    {"read-batch-time-window-coalesces", test_read_batch_time_window_coalesces},
    {"read-batch-zero-window", test_read_batch_zero_window_is_non_blocking},
    {"backpressure-full-and-watermark", test_backpressure_full_and_watermark})
