// gsb::MpscRing - embeddable C++17 fixed-capacity variable-length MPSC ring.
//
// Lock-free, wait-free-ish (CAS retry only) transport for one consumer and many
// producers. Producers reserve a contiguous record, fill a zero-copy payload and
// then commit (or cancel). The single consumer pulls a batch of committed frames
// as read-only contiguous FrameView slices; a batch that crosses the physical
// ring tail is exposed as at most two contiguous segments (scatter/gather) and
// frame iteration transparently crosses the boundary.
//
// Synchronization model
// ---------------------
// * A monotonic byte cursor is claimed with a CAS loop. The capacity check is
//   performed against the consumer's last *released* frontier, so a reservation
//   never overlaps bytes still in an outstanding batch.
// * Every 16-byte record-start quantum owns one atomic publish word. The word is
//   `monotonic_record_start | state`. The monotonic identity disambiguates ring
//   laps (no ABA / stale terminal state). A consumer only parses a header when the
//   loaded tag matches the exact position it is walking and the state is
//   terminal; the matching release/acquire pair publishes all header and payload
//   bytes. Thus a frame is never observed partially written.
// * A frame that would cross the physical end is preceded by a SKIP record that
//   fills the tail gap. Record starts and sizes are multiples of 16 and the
//   capacity is a power of two, so every non-empty tail gap is at least one
//   header and every frame stays physically contiguous.
// * Cancelled reservations are published with CANCELED and skipped by the
//   consumer exactly like a non-yielding record. Every allocated byte is traversed
//   exactly once and the ledger `reserved_cursor() == consumed_cursor()` at
//   quiescence (strict byte conservation).

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <thread>
#include <utility>

namespace gsb {

inline constexpr std::size_t kRecordAlign = 16;
inline constexpr std::size_t kMinCapacity = 4096;
inline constexpr std::size_t kCacheLine = 64;

inline constexpr std::uint64_t kPublishCommitted = 1;
inline constexpr std::uint64_t kPublishCanceled = 2;
inline constexpr std::uint64_t kStateMask = 0x3ULL;
inline constexpr std::uint64_t kIdentityMask = ~kStateMask;

enum class ReserveStatus : std::uint8_t { Ok = 0, Full = 1, TooLarge = 2 };

enum class RecordType : std::uint32_t { Frame = 0, Skip = 1, Canceled = 2 };

inline std::size_t align_up(std::size_t value, std::size_t alignment) noexcept {
  return (value + (alignment - 1)) & ~(alignment - 1);
}

inline std::size_t next_power_of_two(std::size_t value, std::size_t minimum) noexcept {
  std::size_t result = minimum;
  while (result < value) {
    result <<= 1;
  }
  return result;
}

// Lightweight spin hint. Falls back to a standard yield on unknown arches.
inline void cpu_relax() noexcept {
#if defined(__aarch64__) || defined(_M_ARM64)
  __asm__ __volatile__("yield" ::: "memory");
#elif defined(__x86_64__) || defined(_M_X64)
  __asm__ __volatile__("pause" ::: "memory");
#else
  std::this_thread::yield();
#endif
}

// In-band record header. Plain (non-atomic) fields are published through the
// side-car publish word's release/acquire handshake.
struct RecordHeader {
  std::uint32_t total_len;    // Whole record bytes incl. header + alignment pad.
  std::uint32_t payload_len;  // Tensor payload bytes (0..max_payload_size()).
  std::uint32_t type;         // RecordType.
  std::uint32_t flags;        // Reserved for future use.
};

static_assert(sizeof(RecordHeader) == 16, "RecordHeader must be exactly 16 bytes");

// One contiguous, read-only frame payload view. The pointed memory is owned by
// the ring and remains valid until the owning Batch is released.
class FrameView {
public:
  FrameView() noexcept = default;
  FrameView(const std::byte* data, std::uint32_t size, std::uint64_t ticket) noexcept
      : data_(data), size_(size), ticket_(ticket) {}

  const std::byte* data() const noexcept { return data_; }
  const unsigned char* bytes() const noexcept {
    return reinterpret_cast<const unsigned char*>(data_);
  }
  std::uint32_t size() const noexcept { return size_; }
  // Monotonic start offset of the frame record; globally unique and strictly
  // increasing in reservation (ring) order.
  std::uint64_t ticket() const noexcept { return ticket_; }
  bool empty() const noexcept { return size_ == 0; }

private:
  const std::byte* data_ = nullptr;
  std::uint32_t size_ = 0;
  std::uint64_t ticket_ = 0;
};

class MpscRing;

// A reserved-but-not-yet-published frame slot. Move-only. Exactly one of
// commit()/cancel() runs; the destructor cancels an outstanding reservation.
class Reservation {
public:
  Reservation() noexcept = default;
  ~Reservation() {
    if (active_) {
      cancel();
    }
  }

  Reservation(Reservation&& other) noexcept { move_from(other); }
  Reservation& operator=(Reservation&& other) noexcept {
    if (this != &other) {
      if (active_) {
        cancel();
      }
      move_from(other);
    }
    return *this;
  }

  Reservation(const Reservation&) = delete;
  Reservation& operator=(const Reservation&) = delete;

  bool valid() const noexcept { return publish_word_ != nullptr; }
  bool active() const noexcept { return active_; }
  ReserveStatus error() const noexcept { return error_; }

  std::uint64_t ticket() const noexcept { return identity_; }
  std::uint32_t payload_size() const noexcept { return payload_len_; }

  // Writable payload storage; valid from reservation until commit/cancel.
  std::byte* data() const noexcept { return payload_; }
  unsigned char* bytes() const noexcept {
    return reinterpret_cast<unsigned char*>(payload_);
  }
  template <class T>
  T* as() const noexcept {
    return reinterpret_cast<T*>(payload_);
  }

  // Publish the frame as complete. All payload/header writes precede this store.
  void commit() noexcept { publish(kPublishCommitted); }
  // Withdraw the reservation; the consumer skips the record and bytes are
  // reclaimed through the normal frontier protocol.
  void cancel() noexcept {
    if (active_ && header_ != nullptr) {
      header_->type = static_cast<std::uint32_t>(RecordType::Canceled);
    }
    publish(kPublishCanceled);
  }

private:
  friend class MpscRing;

  static Reservation invalid(ReserveStatus status) noexcept {
    Reservation result;
    result.error_ = status;
    return result;
  }

  void move_from(Reservation& other) noexcept {
    publish_word_ = other.publish_word_;
    header_ = other.header_;
    identity_ = other.identity_;
    payload_ = other.payload_;
    payload_len_ = other.payload_len_;
    total_len_ = other.total_len_;
    active_ = other.active_;
    error_ = other.error_;
    other.publish_word_ = nullptr;
    other.header_ = nullptr;
    other.payload_ = nullptr;
    other.active_ = false;
    other.error_ = ReserveStatus::Ok;
  }

  void publish(std::uint64_t state) noexcept {
    if (!active_ || publish_word_ == nullptr) {
      return;
    }
    publish_word_->store(identity_ | state, std::memory_order_release);
    active_ = false;
  }

  std::atomic<std::uint64_t>* publish_word_ = nullptr;
  RecordHeader* header_ = nullptr;
  std::uint64_t identity_ = 0;
  std::byte* payload_ = nullptr;
  std::uint32_t payload_len_ = 0;
  std::uint32_t total_len_ = 0;
  bool active_ = false;
  ReserveStatus error_ = ReserveStatus::Ok;
};

// A consumer batch: a prefix of committed/canceled records pulled under a payload
// byte quota. The batch owns no memory; it references the ring. Call release()
// (or let the destructor run) after the frames have been consumed so the bytes
// become reclaimable. At most one live Batch per ring on the consumer thread.
class Batch {
public:
  Batch() noexcept = default;
  ~Batch() { release(); }

  Batch(Batch&& other) noexcept { move_from(other); }
  Batch& operator=(Batch&& other) noexcept {
    if (this != &other) {
      release();
      move_from(other);
    }
    return *this;
  }

  Batch(const Batch&) = delete;
  Batch& operator=(const Batch&) = delete;

  bool empty() const noexcept { return frame_count_ == 0; }
  std::size_t frame_count() const noexcept { return frame_count_; }
  std::size_t payload_bytes() const noexcept { return payload_bytes_; }

  // Monotonic byte range [start_position, end_position) covered by the batch.
  std::uint64_t start_position() const noexcept { return start_; }
  std::uint64_t end_position() const noexcept { return end_; }

  // Raw contiguous physical segments. A batch that does not cross the tail has
  // one segment; a crossing batch has exactly two (tail part + wrapped part).
  // Segments include record headers and SKIP padding; FrameIterator hides them.
  std::size_t segment_count() const noexcept { return segment_count_; }
  const std::byte* segment_data(std::size_t index) const noexcept {
    return segment_ptr_[index];
  }
  std::size_t segment_size(std::size_t index) const noexcept {
    return segment_len_[index];
  }

  // Advance the reclaim frontier to end_position(). Idempotent. After release
  // all FrameView/segment pointers are invalid.
  void release() noexcept {
    if (released_) {
      return;
    }
    if (consumed_word_ != nullptr) {
      consumed_word_->store(end_, std::memory_order_release);
    }
    released_ = true;
  }

  class FrameIterator {
  public:
    FrameIterator() noexcept = default;
    FrameIterator(const std::byte* base, std::uint64_t mask,
                  std::uint64_t current, std::uint64_t end) noexcept
        : base_(base), mask_(mask), current_(current), end_(end) {
      advance_to_frame();
    }

    const FrameView& operator*() const noexcept { return view_; }
    const FrameView* operator->() const noexcept { return &view_; }

    FrameIterator& operator++() noexcept {
      current_ += step_;
      advance_to_frame();
      return *this;
    }

    bool operator==(const FrameIterator& other) const noexcept {
      return current_ == other.current_;
    }
    bool operator!=(const FrameIterator& other) const noexcept {
      return current_ != other.current_;
    }

  private:
    const RecordHeader* header_at(std::uint64_t monotonic) const noexcept {
      const std::uint64_t physical = monotonic & mask_;
      return reinterpret_cast<const RecordHeader*>(base_ + physical);
    }

    void advance_to_frame() noexcept {
      while (current_ < end_) {
        const RecordHeader* header = header_at(current_);
        step_ = header->total_len;
        const std::uint64_t physical = current_ & mask_;
        if (header->type == static_cast<std::uint32_t>(RecordType::Frame)) {
          view_ = FrameView(base_ + physical + sizeof(RecordHeader),
                            header->payload_len, current_);
          return;
        }
        current_ += header->total_len;  // SKIP / Canceled / alignment record
      }
      current_ = end_;
      step_ = 0;
      view_ = FrameView{};
    }

    const std::byte* base_ = nullptr;
    std::uint64_t mask_ = 0;
    std::uint64_t current_ = 0;
    std::uint64_t end_ = 0;
    std::uint32_t step_ = 0;
    FrameView view_;
  };

  FrameIterator begin() const noexcept {
    return FrameIterator(ring_base_, mask_, start_, end_);
  }
  FrameIterator end() const noexcept {
    return FrameIterator(ring_base_, mask_, end_, end_);
  }

private:
  friend class MpscRing;

  void move_from(Batch& other) noexcept {
    release();
    ring_base_ = other.ring_base_;
    consumed_word_ = other.consumed_word_;
    mask_ = other.mask_;
    start_ = other.start_;
    end_ = other.end_;
    frame_count_ = other.frame_count_;
    payload_bytes_ = other.payload_bytes_;
    segment_ptr_[0] = other.segment_ptr_[0];
    segment_ptr_[1] = other.segment_ptr_[1];
    segment_len_[0] = other.segment_len_[0];
    segment_len_[1] = other.segment_len_[1];
    segment_count_ = other.segment_count_;
    released_ = other.released_;
    other.consumed_word_ = nullptr;
    other.ring_base_ = nullptr;
    other.released_ = true;
  }

  const std::byte* ring_base_ = nullptr;
  std::atomic<std::uint64_t>* consumed_word_ = nullptr;
  std::uint64_t mask_ = 0;
  std::uint64_t start_ = 0;
  std::uint64_t end_ = 0;
  std::size_t frame_count_ = 0;
  std::size_t payload_bytes_ = 0;
  const std::byte* segment_ptr_[2] = {nullptr, nullptr};
  std::size_t segment_len_[2] = {0, 0};
  std::size_t segment_count_ = 0;
  bool released_ = true;
};

// Fixed-capacity variable-length MPSC ring. Construct with the desired byte
// capacity (rounded up to a power of two, at least kMinCapacity).
class MpscRing {
public:
  explicit MpscRing(std::size_t capacity_bytes = (1u << 20))
      : capacity_(next_power_of_two(capacity_bytes, kMinCapacity)),
        mask_(capacity_ - 1),
        slot_count_(capacity_ / kRecordAlign),
        storage_(::operator new(capacity_, std::align_val_t{kCacheLine})),
        buffer_(static_cast<std::byte*>(storage_)),
        publish_(new std::atomic<std::uint64_t>[slot_count_]) {
    for (std::size_t i = 0; i < slot_count_; ++i) {
      publish_[i].store(0, std::memory_order_relaxed);
    }
    cursor_.store(0, std::memory_order_relaxed);
    consumed_.store(0, std::memory_order_relaxed);
  }

  ~MpscRing() {
    ::operator delete(storage_, std::align_val_t{kCacheLine});
  }

  MpscRing(const MpscRing&) = delete;
  MpscRing& operator=(const MpscRing&) = delete;
  MpscRing(MpscRing&&) = delete;
  MpscRing& operator=(MpscRing&&) = delete;

  std::size_t capacity() const noexcept { return capacity_; }
  std::size_t min_capacity() const noexcept { return kMinCapacity; }
  // Largest payload that can ever be reserved in one frame.
  std::size_t max_payload_size() const noexcept {
    return capacity_ - sizeof(RecordHeader);
  }

  // Reserve a contiguous frame record. Returns an invalid Reservation with
  // error() == Full when insufficient contiguous/window space is currently
  // available (caller may spin and retry - no mutex or condition wait).
  // TooLarge means payload_len exceeds max_payload_size().
  Reservation reserve(std::size_t payload_len) {
    if (payload_len > max_payload_size()) {
      return Reservation::invalid(ReserveStatus::TooLarge);
    }

    const std::uint32_t payload_len32 = static_cast<std::uint32_t>(payload_len);
    const std::uint32_t frame_total = static_cast<std::uint32_t>(
        align_up(sizeof(RecordHeader) + payload_len, kRecordAlign));

    for (;;) {
      std::uint64_t cursor = cursor_.load(std::memory_order_acquire);
      const std::uint64_t consumed = consumed_.load(std::memory_order_acquire);
      const std::uint64_t used = (cursor >= consumed) ? (cursor - consumed) : 0;

      const std::uint64_t start_physical = cursor & mask_;
      std::uint32_t tail_pad = 0;
      if (start_physical + frame_total > capacity_) {
        // The frame would cross the ring tail. Claim the whole tail gap as a
        // SKIP record and place the frame at physical offset 0.
        tail_pad = static_cast<std::uint32_t>(capacity_ - start_physical);
      }

      const std::uint64_t allocation_total =
          static_cast<std::uint64_t>(tail_pad) + frame_total;
      if (used + allocation_total > capacity_) {
        return Reservation::invalid(ReserveStatus::Full);
      }

      const std::uint64_t next_cursor = cursor + allocation_total;
      if (cursor_.compare_exchange_weak(
              cursor, next_cursor,
              std::memory_order_acq_rel, std::memory_order_acquire)) {
        // `cursor` is the winning reservation's monotonic start.
        std::uint64_t frame_monotonic;
        std::uint32_t frame_physical;

        if (tail_pad != 0) {
          const std::uint32_t skip_physical =
              static_cast<std::uint32_t>(start_physical);
          RecordHeader* skip = new (buffer_ + skip_physical) RecordHeader;
          skip->total_len = tail_pad;
          skip->payload_len = 0;
          skip->type = static_cast<std::uint32_t>(RecordType::Skip);
          skip->flags = 0;

          publish_[skip_physical / kRecordAlign].store(
              cursor | kPublishCommitted, std::memory_order_release);

          frame_monotonic = cursor + tail_pad;  // maps to physical 0
          frame_physical = 0;
        } else {
          frame_monotonic = cursor;
          frame_physical = static_cast<std::uint32_t>(start_physical);
        }

        RecordHeader* header = new (buffer_ + frame_physical) RecordHeader;
        header->total_len = frame_total;
        header->payload_len = payload_len32;
        header->type = static_cast<std::uint32_t>(RecordType::Frame);
        header->flags = 0;

        Reservation reservation;
        reservation.publish_word_ =
            &publish_[frame_physical / kRecordAlign];
        reservation.header_ = header;
        reservation.identity_ = frame_monotonic;
        reservation.payload_ =
            buffer_ + frame_physical + sizeof(RecordHeader);
        reservation.payload_len_ = payload_len32;
        reservation.total_len_ = frame_total;
        reservation.active_ = true;
        reservation.error_ = ReserveStatus::Ok;
        return reservation;
      }
      // CAS lost: `cursor` now holds the latest cursor; retry the whole check.
    }
  }

  // Pull the leading prefix of terminal (committed/canceled) frames whose total
  // payload stays around max_payload_bytes. The first available head frame is
  // always returned even if it alone exceeds the quota (progress guarantee);
  // every later frame respects the budget. Returns an empty batch when the head
  // record is not yet published.
  Batch poll(std::size_t max_payload_bytes) {
    Batch batch;
    batch.ring_base_ = buffer_;
    batch.consumed_word_ = &consumed_;
    batch.mask_ = mask_;

    const std::uint64_t start = consumed_.load(std::memory_order_relaxed);
    batch.start_ = start;

    std::uint64_t position = start;
    std::size_t payload_used = 0;
    std::size_t frame_count = 0;

    for (;;) {
      const std::uint64_t physical = position & mask_;
      const std::size_t slot = static_cast<std::size_t>(physical / kRecordAlign);
      const std::uint64_t word = publish_[slot].load(std::memory_order_acquire);
      const std::uint64_t identity = word & kIdentityMask;
      const std::uint64_t state = word & kStateMask;

      // Only the exact record at this monotonic position is accepted. A tag
      // from the previous ring lap has a different identity and is ignored.
      if (identity != position || state == 0) {
        break;
      }

      const RecordHeader* header =
          reinterpret_cast<const RecordHeader*>(buffer_ + physical);
      const std::uint32_t total = header->total_len;
      const std::uint32_t payload_len = header->payload_len;
      const std::uint32_t type = header->type;

      // Defensive framing validation; a mismatch stops the walk before any
      // out-of-bounds access. The protocol above makes this unreachable.
      if (total < sizeof(RecordHeader) || (total & (kRecordAlign - 1)) != 0 ||
          physical + total > capacity_ ||
          payload_len > total - sizeof(RecordHeader)) {
        break;
      }

      if (type == static_cast<std::uint32_t>(RecordType::Skip)) {
        position += total;
        continue;
      }

      if (state == kPublishCanceled) {
        position += total;
        continue;
      }

      if (frame_count > 0 && payload_used + payload_len > max_payload_bytes) {
        break;
      }

      payload_used += payload_len;
      ++frame_count;
      position += total;
    }

    batch.end_ = position;
    batch.frame_count_ = frame_count;
    batch.payload_bytes_ = payload_used;
    batch.released_ = false;

    const std::uint64_t length = position - start;
    if (length != 0) {
      const std::uint64_t start_physical = start & mask_;
      if (start_physical + length <= capacity_) {
        batch.segment_ptr_[0] = buffer_ + start_physical;
        batch.segment_len_[0] = static_cast<std::size_t>(length);
        batch.segment_count_ = 1;
      } else {
        const std::size_t first_len =
            static_cast<std::size_t>(capacity_ - start_physical);
        const std::size_t second_len =
            static_cast<std::size_t>((start + length) & mask_);
        batch.segment_ptr_[0] = buffer_ + start_physical;
        batch.segment_len_[0] = first_len;
        batch.segment_ptr_[1] = buffer_;
        batch.segment_len_[1] = second_len;
        batch.segment_count_ = 2;
      }
    }

    return batch;
  }

  // Monotonic allocation cursor (bytes ever reserved, including gaps/alignment).
  std::uint64_t reserved_cursor() const noexcept {
    return cursor_.load(std::memory_order_acquire);
  }
  // Monotonic consumer release frontier.
  std::uint64_t consumed_cursor() const noexcept {
    return consumed_.load(std::memory_order_acquire);
  }
  // Bytes allocated but not yet released by the consumer.
  std::size_t outstanding_bytes() const noexcept {
    const std::uint64_t cursor = cursor_.load(std::memory_order_acquire);
    const std::uint64_t consumed = consumed_.load(std::memory_order_acquire);
    return cursor >= consumed ? static_cast<std::size_t>(cursor - consumed) : 0;
  }

  // High-throughput per-worker chunk-lease path used by Producer. The fine
  // grained reserve() above remains the canonical single-frame primitive.
  Reservation reserve_for_producer(class Producer& producer,
                                   std::size_t payload_len);
  void close_producer_lease(class Producer& producer);

private:
  std::size_t capacity_;
  std::uint64_t mask_;
  std::size_t slot_count_;
  void* storage_;
  std::byte* buffer_;
  std::unique_ptr<std::atomic<std::uint64_t>[]> publish_;

  alignas(kCacheLine) std::atomic<std::uint64_t> cursor_{0};
  alignas(kCacheLine) std::atomic<std::uint64_t> consumed_{0};
};

// Per-worker high-throughput session. Each producer thread owns one Producer;
// it claims multi-frame chunk leases from the shared cursor with a single CAS
// per chunk and packs variable-length frames inside the lease using the same
// contiguous/wrap/SKIP and tagged-commit protocol as MpscRing::reserve.
// The unused tail of every lease is emitted as a SKIP record on exhaustion or
// flush(), so every claimed byte is traversed exactly once (strict conservation).
class Producer {
public:
  explicit Producer(MpscRing& ring, std::size_t chunk_bytes = 4096) noexcept
      : ring_(ring),
        chunk_bytes_(choose_chunk(chunk_bytes, ring.capacity())) {}

  ~Producer() { flush(); }

  Producer(const Producer&) = delete;
  Producer& operator=(const Producer&) = delete;
  Producer(Producer&&) = delete;
  Producer& operator=(Producer&&) = delete;

  Reservation reserve(std::size_t payload_len) {
    return ring_.reserve_for_producer(*this, payload_len);
  }

  // Publish the trailing SKIP for any unused lease bytes. Idempotent.
  void flush() noexcept { ring_.close_producer_lease(*this); }

  std::size_t chunk_bytes() const noexcept { return chunk_bytes_; }

private:
  friend class MpscRing;

  static std::size_t choose_chunk(std::size_t requested,
                                  std::size_t capacity) noexcept {
    std::size_t chunk = align_up(requested, kRecordAlign);
    if (chunk < 64) {
      chunk = 64;
    }
    if (chunk > capacity) {
      chunk = capacity;  // capacity is a power of two and 16-byte aligned
    }
    return chunk;
  }

  MpscRing& ring_;
  std::size_t chunk_bytes_;
  std::uint64_t lease_begin_ = 0;
  std::uint64_t lease_end_ = 0;
  std::uint64_t position_ = 0;
  bool has_lease_ = false;
};

inline Reservation MpscRing::reserve_for_producer(Producer& producer,
                                                   std::size_t payload_len) {
  if (payload_len > max_payload_size()) {
    return Reservation::invalid(ReserveStatus::TooLarge);
  }
  const std::uint32_t payload_len32 = static_cast<std::uint32_t>(payload_len);
  const std::uint32_t frame_total = static_cast<std::uint32_t>(
      align_up(sizeof(RecordHeader) + payload_len, kRecordAlign));

  for (;;) {
    if (!producer.has_lease_) {
      const std::uint64_t chunk = producer.chunk_bytes_;
      for (;;) {
        std::uint64_t cursor = cursor_.load(std::memory_order_acquire);
        const std::uint64_t consumed = consumed_.load(std::memory_order_acquire);
        const std::uint64_t used =
            (cursor >= consumed) ? (cursor - consumed) : 0;
        if (used + chunk > capacity_) {
          return Reservation::invalid(ReserveStatus::Full);
        }
        const std::uint64_t next_cursor = cursor + chunk;
        if (cursor_.compare_exchange_weak(cursor, next_cursor,
                                          std::memory_order_acq_rel,
                                          std::memory_order_acquire)) {
          producer.lease_begin_ = cursor;
          producer.lease_end_ = next_cursor;
          producer.position_ = cursor;
          producer.has_lease_ = true;
          break;
        }
      }
    }

    const std::uint64_t position = producer.position_;
    const std::uint64_t lease_end = producer.lease_end_;
    const std::uint32_t physical =
        static_cast<std::uint32_t>(position & mask_);

    const bool crosses_tail =
        static_cast<std::uint64_t>(physical) + frame_total > capacity_;
    const std::uint32_t tail_gap =
        crosses_tail ? static_cast<std::uint32_t>(capacity_ - physical) : 0;

    if (!crosses_tail && position + frame_total <= lease_end) {
      RecordHeader* header = new (buffer_ + physical) RecordHeader;
      header->total_len = frame_total;
      header->payload_len = payload_len32;
      header->type = static_cast<std::uint32_t>(RecordType::Frame);
      header->flags = 0;

      producer.position_ = position + frame_total;

      Reservation reservation;
      reservation.publish_word_ = &publish_[physical / kRecordAlign];
      reservation.header_ = header;
      reservation.identity_ = position;
      reservation.payload_ = buffer_ + physical + sizeof(RecordHeader);
      reservation.payload_len_ = payload_len32;
      reservation.total_len_ = frame_total;
      reservation.active_ = true;
      reservation.error_ = ReserveStatus::Ok;
      return reservation;
    }

    if (crosses_tail && position + tail_gap + frame_total <= lease_end) {
      // Committed SKIP filling the ring tail gap; frame lands at physical 0.
      RecordHeader* skip = new (buffer_ + physical) RecordHeader;
      skip->total_len = tail_gap;
      skip->payload_len = 0;
      skip->type = static_cast<std::uint32_t>(RecordType::Skip);
      skip->flags = 0;
      publish_[physical / kRecordAlign].store(
          position | kPublishCommitted, std::memory_order_release);

      const std::uint64_t frame_monotonic = position + tail_gap;
      RecordHeader* header = new (buffer_) RecordHeader;
      header->total_len = frame_total;
      header->payload_len = payload_len32;
      header->type = static_cast<std::uint32_t>(RecordType::Frame);
      header->flags = 0;

      producer.position_ = frame_monotonic + frame_total;

      Reservation reservation;
      reservation.publish_word_ = &publish_[0];
      reservation.header_ = header;
      reservation.identity_ = frame_monotonic;
      reservation.payload_ = buffer_ + sizeof(RecordHeader);
      reservation.payload_len_ = payload_len32;
      reservation.total_len_ = frame_total;
      reservation.active_ = true;
      reservation.error_ = ReserveStatus::Ok;
      return reservation;
    }

    // Frame (+ optional wrap gap) does not fit the lease remainder: close the
    // lease with a SKIP over its unused tail and claim a fresh lease.
    close_producer_lease(producer);
  }
}

inline void MpscRing::close_producer_lease(Producer& producer) {
  if (!producer.has_lease_) {
    return;
  }
  const std::uint64_t position = producer.position_;
  const std::uint64_t lease_end = producer.lease_end_;
  if (position < lease_end) {
    const std::uint32_t tail_total =
        static_cast<std::uint32_t>(lease_end - position);
    const std::uint32_t physical =
        static_cast<std::uint32_t>(position & mask_);
    RecordHeader* skip = new (buffer_ + physical) RecordHeader;
    skip->total_len = tail_total;
    skip->payload_len = 0;
    skip->type = static_cast<std::uint32_t>(RecordType::Skip);
    skip->flags = 0;
    publish_[physical / kRecordAlign].store(
        position | kPublishCommitted, std::memory_order_release);
  }
  producer.position_ = lease_end;
  producer.has_lease_ = false;
}

}  // namespace gsb
