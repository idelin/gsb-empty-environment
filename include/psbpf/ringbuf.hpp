#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <vector>

#include "psbpf/bpf_map.hpp"

namespace psbpf {

// Linux BPF ringbuf inspired 8-byte record header, packed into one atomic
// 64-bit word:
//   low 32 bits  length_flags:
//     bit 31       BUSY     - producer reserved, record not committed
//     bit 30       DISCARD  - producer abandoned the record
//     bit 29       PAD      - wrap gap marker (payload length field holds
//                              the gap size for this marker)
//     bits 0..28   length   - payload length (or gap length for PAD)
//   high 32 bits  lap      - monotonic wrap generation: logical byte
//     offset of this header divided by the ring capacity.
//
// The lap tag closes the reserve publication window: a producer claims the
// monotonic producer position with CAS before it writes the BUSY header. A
// consumer reaching that slot in the window can only observe the previous
// lap's contents; the lap mismatch makes the consumer stop and retry instead
// of parsing stale bytes as a record.
inline constexpr uint32_t kRingBusyBit = 1u << 31;
inline constexpr uint32_t kRingDiscardBit = 1u << 30;
inline constexpr uint32_t kRingPadBit = 1u << 29;
inline constexpr uint32_t kRingLengthMask = 0x1FFFFFFFu;  // bits 0..28

inline constexpr std::size_t kRingMinCapacity = 64;
inline constexpr std::size_t kRingMaxCapacity = 1u << 28;  // 256 MiB

inline std::size_t ring_align_up_8(std::size_t value) noexcept {
  return (value + 7U) & ~static_cast<std::size_t>(7U);
}

inline std::size_t ring_round_up_pow2(std::size_t value) noexcept {
  std::size_t result = kRingMinCapacity;
  while (result < value) result <<= 1;
  return result;
}

struct Event {
  uint32_t lap = 0;
  std::vector<uint8_t> payload;

  Event() = default;
  Event(uint32_t wrap_generation, const uint8_t* data, std::size_t size)
      : lap(wrap_generation), payload(data, data + size) {}

  bool operator==(const Event& other) const {
    return lap == other.lap && payload == other.payload;
  }
};

// Zero-copy view of a committed record valid only inside the drain callback.
struct EventView {
  uint32_t lap = 0;
  const uint8_t* data = nullptr;
  uint32_t size = 0;
};

struct BatchLimits {
  std::size_t max_records = 0;          // 0 = unlimited
  std::size_t max_payload_bytes = 0;    // 0 = unlimited (soft target)
};

struct RingStats {
  std::size_t capacity_bytes = 0;
  uint64_t reserve_attempts = 0;
  uint64_t reserve_granted = 0;
  uint64_t reserve_rejected_full = 0;
  uint64_t producer_discards = 0;
  uint64_t records_committed = 0;
  uint64_t consumer_delivered_records = 0;
  uint64_t consumer_delivered_bytes = 0;
  uint64_t consumer_discarded_records = 0;
  uint64_t head_not_ready_encounters = 0;
  uint64_t padding_skips = 0;
  uint64_t peak_used_bytes = 0;
};

// Lock-free MPSC variable-length event ring with a single consumer.
// Producers claim disjoint byte ranges with CAS on a monotonic producer
// position; the consumer advances a monotonic consumer position. Positions
// never wrap themselves; physical indexing uses a power-of-two mask. Records
// stay contiguous and 8-byte aligned; a record that would cross the ring tail
// is preceded by a PAD gap so no record is ever split.
class RingBuf {
 public:
  explicit RingBuf(std::size_t capacity_bytes = 1u << 20)
      : capacity_(ring_round_up_pow2(
            std::max(capacity_bytes, kRingMinCapacity))),
        mask_(static_cast<uint64_t>(capacity_) - 1U),
        words_(capacity_ / 8U) {
    if (capacity_ > kRingMaxCapacity) {
      throw std::invalid_argument("RingBuf capacity exceeds kRingMaxCapacity");
    }
    for (auto& word : words_) word.store(0U, std::memory_order_relaxed);
  }

  ~RingBuf() = default;
  RingBuf(const RingBuf&) = delete;
  RingBuf& operator=(const RingBuf&) = delete;

  std::size_t capacity() const noexcept { return capacity_; }
  std::size_t max_payload() const noexcept { return capacity_ - 8U; }

  BpfMapInfo map_info() const {
    BpfMapInfo info;
    info.type = BpfMapType::RingBuf;
    info.name = "psbpf_ringbuf";
    info.key_size = 0;
    info.value_size = 0;
    info.max_entries = static_cast<uint32_t>(capacity_ / 8U);
    return info;
  }

  // Move-only reservation ticket implementing reserve/commit/discard.
  class Reservation {
   public:
    Reservation() = default;

    ~Reservation() {
      if (rb_ != nullptr && !finished_) discard();
    }

    Reservation(Reservation&& other) noexcept
        : rb_(other.rb_), slot_(other.slot_), length_(other.length_),
          sequence_(other.sequence_), finished_(other.finished_) {
      other.rb_ = nullptr;
      other.finished_ = true;
    }

    Reservation& operator=(Reservation&& other) noexcept {
      if (this != &other) {
        if (rb_ != nullptr && !finished_) discard();
        rb_ = other.rb_;
        slot_ = other.slot_;
        length_ = other.length_;
        sequence_ = other.sequence_;
        finished_ = other.finished_;
        other.rb_ = nullptr;
        other.finished_ = true;
      }
      return *this;
    }

    Reservation(const Reservation&) = delete;
    Reservation& operator=(const Reservation&) = delete;

    bool valid() const noexcept { return rb_ != nullptr; }
    bool finished() const noexcept { return finished_; }
    uint32_t sequence() const noexcept { return sequence_; }
    std::size_t size() const noexcept { return static_cast<std::size_t>(length_); }

    // Writable payload pointer (8-byte aligned), valid until commit/discard.
    uint8_t* data() const noexcept {
      return rb_ == nullptr ? nullptr : rb_->payload_pointer(slot_);
    }

    void commit() {
      if (rb_ == nullptr || finished_) return;
      rb_->commit_record(slot_, length_);
      finished_ = true;
    }

    void discard() {
      if (rb_ == nullptr || finished_) return;
      rb_->discard_record(slot_, length_);
      finished_ = true;
    }

   private:
    friend class RingBuf;
    Reservation(RingBuf* ring, std::size_t slot, uint32_t length,
                uint32_t sequence)
        : rb_(ring), slot_(slot), length_(length), sequence_(sequence) {}

    RingBuf* rb_ = nullptr;
    std::size_t slot_ = 0;
    uint32_t length_ = 0;
    uint32_t sequence_ = 0;
    bool finished_ = false;
  };

  // Reserves a contiguous payload region. Returns an invalid ticket when the
  // record is too large or the ring has insufficient free space (backpressure).
  Reservation try_reserve(std::size_t payload_length) {
    stats_attempts_.fetch_add(1U, std::memory_order_relaxed);
    if (payload_length > static_cast<std::size_t>(kRingLengthMask)) {
      return Reservation{};
    }
    const std::size_t payload_bytes = ring_align_up_8(payload_length);
    const std::size_t record_bytes = 8U + payload_bytes;
    if (record_bytes > capacity_) return Reservation{};

    for (;;) {
      uint64_t producer = producer_pos_.load(std::memory_order_acquire);
      const uint64_t consumer = consumer_pos_.load(std::memory_order_acquire);
      const uint64_t physical = producer & mask_;

      uint64_t padding = 0;
      if (physical + static_cast<uint64_t>(record_bytes) > capacity_) {
        padding = static_cast<uint64_t>(capacity_) - physical;
      }
      const uint64_t needed = static_cast<uint64_t>(record_bytes) + padding;
      const uint64_t used = producer - consumer;
      if (used + needed > static_cast<uint64_t>(capacity_)) {
        stats_rejected_.fetch_add(1U, std::memory_order_relaxed);
        return Reservation{};
      }

      const uint64_t new_producer = producer + needed;
      if (producer_pos_.compare_exchange_weak(
              producer, new_producer, std::memory_order_acq_rel,
              std::memory_order_acquire)) {
        // On success `producer` retains the old claimed position. On a
        // spurious/failed CAS it is refreshed and the loop retries.
        const uint32_t gap_lap = static_cast<uint32_t>(producer / capacity_);
        if (padding != 0) {
          const std::size_t padding_slot =
              static_cast<std::size_t>(physical >> 3);
          const uint32_t gap_flags =
              static_cast<uint32_t>(padding & static_cast<uint64_t>(kRingLengthMask)) |
              kRingPadBit;
          words_[padding_slot].store(pack_header(gap_flags, gap_lap),
                                     std::memory_order_release);
          stats_padding_.fetch_add(1U, std::memory_order_relaxed);
        }

        const uint64_t record_logical = producer + padding;
        const std::size_t slot =
            static_cast<std::size_t>((record_logical & mask_) >> 3);
        const uint32_t record_lap =
            static_cast<uint32_t>(record_logical / capacity_);
        const uint32_t sequence =
            seq_counter_.fetch_add(1U, std::memory_order_relaxed) + 1U;
        const uint32_t busy_flags =
            static_cast<uint32_t>(payload_length) | kRingBusyBit;
        words_[slot].store(pack_header(busy_flags, record_lap),
                           std::memory_order_release);

        stats_granted_.fetch_add(1U, std::memory_order_relaxed);
        const uint64_t current_consumer =
            consumer_pos_.load(std::memory_order_acquire);
        update_peak(new_producer - current_consumer);

        return Reservation(this, slot, static_cast<uint32_t>(payload_length),
                           sequence);
      }
    }
  }

  // Convenience single-producer publish (reserve + copy + commit).
  bool publish(const uint8_t* data, std::size_t length) {
    Reservation reservation = try_reserve(length);
    if (!reservation.valid()) return false;
    if (length != 0U && data != nullptr) {
      std::memcpy(reservation.data(), data, length);
    }
    reservation.commit();
    return true;
  }

  bool publish_bytes(const std::vector<uint8_t>& payload) {
    return publish(payload.data(), payload.size());
  }

  // Non-blocking drain of all currently ready records up to `limits`.
  // The sink receives an EventView valid for the callback duration.
  // Stops at the first head that is not ready (lap mismatch or BUSY).
  std::size_t drain_batch(const BatchLimits& limits,
                          const std::function<void(const EventView&)>& sink) {
    uint64_t consumer = consumer_pos_.load(std::memory_order_acquire);
    std::size_t record_count = 0;
    std::size_t payload_bytes = 0;

    for (;;) {
      const uint64_t producer = producer_pos_.load(std::memory_order_acquire);
      if (consumer >= producer) break;

      const std::size_t slot =
          static_cast<std::size_t>((consumer & mask_) >> 3);
      const uint64_t header_word = words_[slot].load(std::memory_order_acquire);
      const uint32_t length_flags = header_low(header_word);
      const uint32_t lap = header_high(header_word);
      const uint32_t expected_lap =
          static_cast<uint32_t>(consumer / static_cast<uint64_t>(capacity_));

      // The header for this lap has not been published yet (producer is in
      // the claim-to-header window); the slot still holds the previous lap's
      // bytes. Wait for the next drain rather than parsing stale data.
      if (lap != expected_lap) {
        stats_head_not_ready_.fetch_add(1U, std::memory_order_relaxed);
        break;
      }

      if ((length_flags & kRingPadBit) != 0U) {
        const uint64_t gap =
            static_cast<uint64_t>(length_flags & kRingLengthMask);
        consumer += gap;
        consumer_pos_.store(consumer, std::memory_order_release);
        stats_padding_.fetch_add(1U, std::memory_order_relaxed);
        continue;
      }

      if ((length_flags & kRingBusyBit) != 0U) {
        stats_head_not_ready_.fetch_add(1U, std::memory_order_relaxed);
        break;
      }

      const uint32_t length = length_flags & kRingLengthMask;
      const uint64_t record_total =
          8ULL + static_cast<uint64_t>(
                     ring_align_up_8(static_cast<std::size_t>(length)));

      if ((length_flags & kRingDiscardBit) != 0U) {
        stats_consumer_discard_.fetch_add(1U, std::memory_order_relaxed);
        consumer += record_total;
        consumer_pos_.store(consumer, std::memory_order_release);
        continue;
      }

      if (limits.max_records != 0U && record_count >= limits.max_records) break;

      const uint8_t* payload =
          reinterpret_cast<const uint8_t*>(words_.data() + slot + 1U);
      const EventView view{lap, payload, length};
      sink(view);

      stats_delivered_records_.fetch_add(1U, std::memory_order_relaxed);
      stats_delivered_bytes_.fetch_add(static_cast<uint64_t>(length),
                                       std::memory_order_relaxed);
      ++record_count;
      payload_bytes += static_cast<std::size_t>(length);

      consumer += record_total;
      consumer_pos_.store(consumer, std::memory_order_release);

      if (limits.max_records != 0U && record_count >= limits.max_records) break;
      if (limits.max_payload_bytes != 0U &&
          payload_bytes >= limits.max_payload_bytes) {
        break;
      }
    }
    return record_count;
  }

  // Non-blocking batch that copies payloads into owning Events.
  std::vector<Event> drain_batch_copy(const BatchLimits& limits) {
    std::vector<Event> batch;
    drain_batch(limits, [&batch](const EventView& view) {
      batch.emplace_back(view.lap, view.data,
                        static_cast<std::size_t>(view.size));
    });
    return batch;
  }

  // Assembles one batch: drains ready records, then keeps waiting (on commit
  // notifications) until the assembly window elapses after the first record
  // or a record/byte threshold is reached. With window == 0 this is a single
  // non-blocking drain. Returns an empty batch after idle_timeout with no data.
  std::vector<Event> read_batch(std::chrono::milliseconds window,
                                const BatchLimits& limits,
                                std::chrono::milliseconds idle_timeout) {
    if (window.count() == 0) return drain_batch_copy(limits);

    using clock = std::chrono::steady_clock;
    const clock::time_point start = clock::now();
    std::optional<clock::time_point> first_record;
    std::vector<Event> batch;
    std::size_t batch_bytes = 0;

    for (;;) {
      BatchLimits pass = limits;
      if (limits.max_records != 0U) {
        if (batch.size() >= limits.max_records) return batch;
        pass.max_records = limits.max_records - batch.size();
      }
      if (limits.max_payload_bytes != 0U) {
        if (batch_bytes >= limits.max_payload_bytes) return batch;
        pass.max_payload_bytes = limits.max_payload_bytes - batch_bytes;
      }

      const std::size_t before = batch.size();
      drain_batch(pass, [&](const EventView& view) {
        batch.emplace_back(view.lap, view.data,
                           static_cast<std::size_t>(view.size));
        batch_bytes += static_cast<std::size_t>(view.size);
      });
      if (batch.size() > before && !first_record.has_value()) {
        first_record = clock::now();
      }

      const clock::time_point now = clock::now();
      if (limits.max_records != 0U && batch.size() >= limits.max_records) {
        return batch;
      }
      if (limits.max_payload_bytes != 0U &&
          batch_bytes >= limits.max_payload_bytes) {
        return batch;
      }
      if (!first_record.has_value()) {
        if (now - start >= idle_timeout) return batch;
      } else if (now - *first_record >= window) {
        return batch;
      }

      std::unique_lock<std::mutex> lock(wait_mutex_);
      wait_cv_.wait_for(lock, std::chrono::milliseconds(5));
    }
  }

  // True when the next header at the consumer head carries the BUSY bit.
  bool head_is_busy() const noexcept {
    const uint64_t consumer = consumer_pos_.load(std::memory_order_acquire);
    const uint64_t producer = producer_pos_.load(std::memory_order_acquire);
    if (consumer >= producer) return false;
    const std::size_t slot =
        static_cast<std::size_t>((consumer & mask_) >> 3);
    const uint32_t flags =
        header_low(words_[slot].load(std::memory_order_acquire));
    return (flags & kRingBusyBit) != 0U;
  }

  // Monotonic logical byte positions (diagnostics/tests; physical offset is
  // position & (capacity - 1)).
  uint64_t producer_position() const noexcept {
    return producer_pos_.load(std::memory_order_acquire);
  }
  uint64_t consumer_position() const noexcept {
    return consumer_pos_.load(std::memory_order_acquire);
  }

  RingStats stats() const noexcept {
    RingStats snapshot;
    snapshot.capacity_bytes = capacity_;
    snapshot.reserve_attempts = stats_attempts_.load(std::memory_order_relaxed);
    snapshot.reserve_granted = stats_granted_.load(std::memory_order_relaxed);
    snapshot.reserve_rejected_full =
        stats_rejected_.load(std::memory_order_relaxed);
    snapshot.producer_discards =
        stats_pdiscard_.load(std::memory_order_relaxed);
    snapshot.records_committed =
        stats_committed_.load(std::memory_order_relaxed);
    snapshot.consumer_delivered_records =
        stats_delivered_records_.load(std::memory_order_relaxed);
    snapshot.consumer_delivered_bytes =
        stats_delivered_bytes_.load(std::memory_order_relaxed);
    snapshot.consumer_discarded_records =
        stats_consumer_discard_.load(std::memory_order_relaxed);
    snapshot.head_not_ready_encounters =
        stats_head_not_ready_.load(std::memory_order_relaxed);
    snapshot.padding_skips = stats_padding_.load(std::memory_order_relaxed);
    snapshot.peak_used_bytes = stats_peak_.load(std::memory_order_relaxed);
    return snapshot;
  }

  void notify_waiters() { wait_cv_.notify_all(); }

  // Snapshot of the consumer head for diagnostics / stall analysis.
  struct HeadDebug {
    bool has_header = false;
    uint64_t consumer_pos = 0;
    uint64_t producer_pos = 0;
    std::size_t slot = 0;
    uint64_t word = 0;
    uint32_t flags = 0;
    uint32_t lap = 0;
    uint32_t expected_lap = 0;
  };

  HeadDebug debug_head() const noexcept {
    HeadDebug debug;
    debug.consumer_pos = consumer_pos_.load(std::memory_order_acquire);
    debug.producer_pos = producer_pos_.load(std::memory_order_acquire);
    if (debug.consumer_pos >= debug.producer_pos) return debug;
    debug.has_header = true;
    debug.slot = static_cast<std::size_t>((debug.consumer_pos & mask_) >> 3);
    debug.word = words_[debug.slot].load(std::memory_order_acquire);
    debug.flags = header_low(debug.word);
    debug.lap = header_high(debug.word);
    debug.expected_lap =
        static_cast<uint32_t>(debug.consumer_pos / static_cast<uint64_t>(capacity_));
    return debug;
  }

 private:
  friend class Reservation;

  static uint64_t pack_header(uint32_t length_flags, uint32_t lap) noexcept {
    return (static_cast<uint64_t>(lap) << 32) |
           static_cast<uint64_t>(length_flags);
  }
  static uint32_t header_low(uint64_t word) noexcept {
    return static_cast<uint32_t>(word & 0xFFFFFFFFULL);
  }
  static uint32_t header_high(uint64_t word) noexcept {
    return static_cast<uint32_t>(word >> 32);
  }

  uint8_t* payload_pointer(std::size_t header_slot) noexcept {
    return reinterpret_cast<uint8_t*>(words_.data() + header_slot + 1U);
  }

  void commit_record(std::size_t slot, uint32_t length) {
    const uint64_t current = words_[slot].load(std::memory_order_acquire);
    const uint64_t lap_hi = current & 0xFFFFFFFF00000000ULL;
    const uint32_t flags = length & kRingLengthMask;  // clears BUSY/PAD/DISCARD
    words_[slot].store(lap_hi | static_cast<uint64_t>(flags),
                       std::memory_order_release);
    stats_committed_.fetch_add(1U, std::memory_order_relaxed);
    wait_cv_.notify_all();
  }

  void discard_record(std::size_t slot, uint32_t length) {
    const uint64_t current = words_[slot].load(std::memory_order_acquire);
    const uint64_t lap_hi = current & 0xFFFFFFFF00000000ULL;
    const uint32_t flags = (length & kRingLengthMask) | kRingDiscardBit;
    words_[slot].store(lap_hi | static_cast<uint64_t>(flags),
                       std::memory_order_release);
    stats_pdiscard_.fetch_add(1U, std::memory_order_relaxed);
    wait_cv_.notify_all();
  }

  void update_peak(uint64_t used) noexcept {
    uint64_t current_peak = stats_peak_.load(std::memory_order_relaxed);
    while (used > current_peak &&
           !stats_peak_.compare_exchange_weak(
               current_peak, used, std::memory_order_acq_rel,
               std::memory_order_relaxed)) {
      // current_peak is refreshed by compare_exchange_weak on failure.
    }
  }

  std::size_t capacity_;
  uint64_t mask_;
  std::vector<std::atomic<uint64_t>> words_;

  std::atomic<uint64_t> producer_pos_{0};
  std::atomic<uint64_t> consumer_pos_{0};
  std::atomic<uint32_t> seq_counter_{0};

  std::mutex wait_mutex_;
  std::condition_variable wait_cv_;

  std::atomic<uint64_t> stats_attempts_{0};
  std::atomic<uint64_t> stats_granted_{0};
  std::atomic<uint64_t> stats_rejected_{0};
  std::atomic<uint64_t> stats_pdiscard_{0};
  std::atomic<uint64_t> stats_committed_{0};
  std::atomic<uint64_t> stats_delivered_records_{0};
  std::atomic<uint64_t> stats_delivered_bytes_{0};
  std::atomic<uint64_t> stats_consumer_discard_{0};
  std::atomic<uint64_t> stats_head_not_ready_{0};
  std::atomic<uint64_t> stats_padding_{0};
  std::atomic<uint64_t> stats_peak_{0};
};

}  // namespace psbpf
