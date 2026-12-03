#ifndef VHOST_BLK_INFLIGHT_HPP
#define VHOST_BLK_INFLIGHT_HPP

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

#include "vhost_blk/common.hpp"

namespace vhost_blk {

// Vhost-user message ids for the inflight shared-memory protocol.
constexpr std::uint32_t kVhostUserGetInflightFd = 31U;
constexpr std::uint32_t kVhostUserSetInflightFd = 32U;

// Split-virtqueue inflight metadata, matching the vhost-user shared-memory
// layout. Each queue region starts with QueueRegionHeader followed by
// queue_size DescStateSplit records.
struct QueueRegionHeader {
    std::uint64_t features;
    std::uint16_t version;
    std::uint16_t desc_num;
    std::uint16_t last_inflight_io;
    std::uint16_t used_idx;
};

struct DescStateSplit {
    std::uint8_t inflight;
    std::uint8_t padding[5];
    std::uint16_t next;
    std::uint64_t counter;
};

static_assert(sizeof(QueueRegionHeader) == 16U,
              "QueueRegionHeader must match vhost-user split layout");
static_assert(offsetof(QueueRegionHeader, features) == 0U,
              "inflight features offset");
static_assert(offsetof(QueueRegionHeader, version) == 8U,
              "inflight version offset");
static_assert(offsetof(QueueRegionHeader, desc_num) == 10U,
              "inflight desc_num offset");
static_assert(offsetof(QueueRegionHeader, last_inflight_io) == 12U,
              "inflight last_inflight_io offset");
static_assert(offsetof(QueueRegionHeader, used_idx) == 14U,
              "inflight used_idx offset");
static_assert(sizeof(DescStateSplit) == 16U,
              "DescStateSplit must match vhost-user split layout");
static_assert(offsetof(DescStateSplit, inflight) == 0U, "inflight offset");
static_assert(offsetof(DescStateSplit, next) == 6U, "next offset");
static_assert(offsetof(DescStateSplit, counter) == 8U, "counter offset");

struct InflightDescription {
    std::uint64_t mmap_size;
    std::uint64_t mmap_offset;
    std::uint16_t num_queues;
    std::uint16_t queue_size;
};

struct InflightSlot {
    std::uint16_t queue = 0U;
    std::uint16_t descriptor = 0U;
    std::uint64_t counter = 0U;
    std::uint16_t next = 0U;
};

class InflightBuffer {
 public:
    InflightBuffer(std::uint16_t queue_count, std::uint16_t queue_size)
        : queue_count_(queue_count),
          queue_size_(queue_size),
          region_size_(checked_region_size(queue_size)),
          size_(checked_total_size(queue_count, region_size_)),
          owned_words_(word_count(size_)),
          owned_memory_(new std::uint64_t[owned_words_]()),
          memory_(reinterpret_cast<std::uint8_t*>(owned_memory_.get())),
          initialize_(true) {
        initialize_memory();
    }

    InflightBuffer(void* shared_memory,
                   std::size_t shared_memory_size,
                   std::uint16_t queue_count,
                   std::uint16_t queue_size,
                   bool initialize)
        : queue_count_(queue_count),
          queue_size_(queue_size),
          region_size_(checked_region_size(queue_size)),
          size_(checked_total_size(queue_count, region_size_)),
          owned_words_(0U),
          memory_(static_cast<std::uint8_t*>(shared_memory)),
          initialize_(initialize) {
        if (shared_memory == nullptr ||
            shared_memory_size < size_ ||
            (reinterpret_cast<std::uintptr_t>(shared_memory) % alignof(std::uint64_t)) !=
                0U) {
            throw std::invalid_argument("invalid inflight shared memory");
        }
        if (initialize_) {
            initialize_memory();
        } else {
            sanitize_existing_memory();
        }
        restore_next_counter();
    }

    InflightBuffer(const InflightBuffer&) = delete;
    InflightBuffer& operator=(const InflightBuffer&) = delete;

    static bool valid_queue_size(std::uint16_t queue_size) {
        if (queue_size == 0U || queue_size > 32768U) {
            return false;
        }
        return (queue_size & static_cast<std::uint16_t>(queue_size - 1U)) == 0U;
    }

    static std::size_t required_size(std::uint16_t queue_count,
                                     std::uint16_t queue_size) {
        return checked_total_size(queue_count, checked_region_size(queue_size));
    }

    InflightDescription description() const {
        InflightDescription result{};
        result.mmap_size = static_cast<std::uint64_t>(size_);
        result.mmap_offset = 0U;
        result.num_queues = queue_count_;
        result.queue_size = queue_size_;
        return result;
    }

    std::uint16_t queue_count() const {
        return queue_count_;
    }

    std::uint16_t queue_size() const {
        return queue_size_;
    }

    std::size_t size() const {
        return size_;
    }

    void* data() {
        return memory_;
    }

    const void* data() const {
        return memory_;
    }

    std::uint64_t begin(std::uint16_t queue, std::uint16_t descriptor) {
        check_indices(queue, descriptor);
        const std::uint64_t counter =
            next_counter_.fetch_add(1U, std::memory_order_acq_rel);
        DescStateSplit* slot = desc_slot(queue, descriptor);
        atomic_store(slot->counter, counter, std::memory_order_release);
        atomic_store(slot->inflight, static_cast<std::uint8_t>(1U),
                     std::memory_order_release);
        return counter;
    }

    bool is_inflight(std::uint16_t queue, std::uint16_t descriptor) const {
        check_indices(queue, descriptor);
        const DescStateSplit* slot = desc_slot_const(queue, descriptor);
        return atomic_load(slot->inflight, std::memory_order_acquire) != 0U;
    }

    std::uint64_t counter(std::uint16_t queue, std::uint16_t descriptor) const {
        check_indices(queue, descriptor);
        const DescStateSplit* slot = desc_slot_const(queue, descriptor);
        return atomic_load(slot->counter, std::memory_order_acquire);
    }

    // Queue a completed descriptor as the newest entry of the used batch.
    // It does not clear inflight: the caller writes the used ring element,
    // publishes the used index, clears inflight, and finally records used_idx.
    void mark_used(std::uint16_t queue, std::uint16_t descriptor) {
        check_indices(queue, descriptor);
        DescStateSplit* slot = desc_slot(queue, descriptor);
        QueueRegionHeader* header = region_header(queue);

        const std::uint16_t previous =
            atomic_load(header->last_inflight_io, std::memory_order_acquire);
        atomic_store(slot->next, previous, std::memory_order_release);
        atomic_store(header->last_inflight_io, descriptor,
                     std::memory_order_release);
    }

    void clear(std::uint16_t queue, std::uint16_t descriptor) {
        check_indices(queue, descriptor);
        DescStateSplit* slot = desc_slot(queue, descriptor);
        atomic_store(slot->inflight, static_cast<std::uint8_t>(0U),
                     std::memory_order_release);
    }

    // This must only be called after all descriptors in the corresponding
    // used-ring range have been cleared. Recovery relies on the difference
    // between this persisted index and the shared used ring's live index.
    void set_used_idx_after_clear(std::uint16_t queue, std::uint16_t used_idx) {
        if (queue >= queue_count_) {
            throw std::out_of_range("inflight queue index");
        }
        QueueRegionHeader* header = region_header(queue);
        atomic_store(header->used_idx, used_idx, std::memory_order_release);
    }

    std::uint16_t used_idx(std::uint16_t queue) const {
        if (queue >= queue_count_) {
            throw std::out_of_range("inflight queue index");
        }
        const QueueRegionHeader* header = region_header_const(queue);
        return atomic_load(header->used_idx, std::memory_order_acquire);
    }

    std::uint16_t last_inflight_io(std::uint16_t queue) const {
        if (queue >= queue_count_) {
            throw std::out_of_range("inflight queue index");
        }
        const QueueRegionHeader* header = region_header_const(queue);
        return atomic_load(header->last_inflight_io,
                           std::memory_order_acquire);
    }

    InflightSlot slot(std::uint16_t queue, std::uint16_t descriptor) const {
        check_indices(queue, descriptor);
        const DescStateSplit* desc = desc_slot_const(queue, descriptor);
        InflightSlot result;
        result.queue = queue;
        result.descriptor = descriptor;
        result.counter = atomic_load(desc->counter, std::memory_order_acquire);
        result.next = atomic_load(desc->next, std::memory_order_acquire);
        return result;
    }

    std::vector<InflightSlot> scan_queue(std::uint16_t queue) const {
        if (queue >= queue_count_) {
            throw std::out_of_range("inflight queue index");
        }
        std::vector<InflightSlot> result;
        for (std::uint16_t descriptor = 0U; descriptor < queue_size_;
             ++descriptor) {
            if (is_inflight(queue, descriptor)) {
                result.push_back(slot(queue, descriptor));
            }
        }
        return result;
    }

    std::vector<InflightSlot> scan_all() const {
        std::vector<InflightSlot> result;
        for (std::uint16_t queue = 0U; queue < queue_count_; ++queue) {
            auto queue_slots = scan_queue(queue);
            result.insert(result.end(), queue_slots.begin(), queue_slots.end());
        }
        std::sort(result.begin(), result.end(),
                  [](const InflightSlot& lhs, const InflightSlot& rhs) {
                      if (lhs.counter != rhs.counter) {
                          return lhs.counter < rhs.counter;
                      }
                      if (lhs.queue != rhs.queue) {
                          return lhs.queue < rhs.queue;
                      }
                      return lhs.descriptor < rhs.descriptor;
                  });
        return result;
    }

    void clear_all() {
        for (std::uint16_t queue = 0U; queue < queue_count_; ++queue) {
            for (std::uint16_t descriptor = 0U; descriptor < queue_size_;
                 ++descriptor) {
                clear(queue, descriptor);
            }
            QueueRegionHeader* header = region_header(queue);
            atomic_store(header->last_inflight_io, static_cast<std::uint16_t>(0U),
                         std::memory_order_release);
            atomic_store(header->used_idx, static_cast<std::uint16_t>(0U),
                         std::memory_order_release);
        }
    }

 private:
    static std::size_t checked_region_size(std::uint16_t queue_size) {
        if (!valid_queue_size(queue_size)) {
            throw std::invalid_argument("queue size must be a power of two <= 32768");
        }
        return sizeof(QueueRegionHeader) +
               static_cast<std::size_t>(queue_size) * sizeof(DescStateSplit);
    }

    static std::size_t checked_total_size(std::uint16_t queue_count,
                                          std::size_t region_size) {
        if (queue_count == 0U) {
            throw std::invalid_argument("queue count must be non-zero");
        }
        const std::size_t count = static_cast<std::size_t>(queue_count);
        if (region_size > std::numeric_limits<std::size_t>::max() / count) {
            throw std::length_error("inflight buffer size overflow");
        }
        return region_size * count;
    }

    static std::size_t word_count(std::size_t bytes) {
        return (bytes + sizeof(std::uint64_t) - 1U) / sizeof(std::uint64_t);
    }

    std::uint8_t* region_ptr(std::uint16_t queue) {
        return memory_ + static_cast<std::size_t>(queue) * region_size_;
    }

    const std::uint8_t* region_ptr(std::uint16_t queue) const {
        return memory_ + static_cast<std::size_t>(queue) * region_size_;
    }

    QueueRegionHeader* region_header(std::uint16_t queue) {
        return reinterpret_cast<QueueRegionHeader*>(region_ptr(queue));
    }

    const QueueRegionHeader* region_header_const(std::uint16_t queue) const {
        return reinterpret_cast<const QueueRegionHeader*>(region_ptr(queue));
    }

    DescStateSplit* desc_slot(std::uint16_t queue, std::uint16_t descriptor) {
        return reinterpret_cast<DescStateSplit*>(
            region_ptr(queue) + sizeof(QueueRegionHeader) +
            static_cast<std::size_t>(descriptor) * sizeof(DescStateSplit));
    }

    const DescStateSplit* desc_slot_const(std::uint16_t queue,
                                          std::uint16_t descriptor) const {
        return reinterpret_cast<const DescStateSplit*>(
            region_ptr(queue) + sizeof(QueueRegionHeader) +
            static_cast<std::size_t>(descriptor) * sizeof(DescStateSplit));
    }

    void check_indices(std::uint16_t queue, std::uint16_t descriptor) const {
        if (queue >= queue_count_ || descriptor >= queue_size_) {
            throw std::out_of_range("inflight descriptor index");
        }
    }

    void initialize_memory() {
        std::memset(memory_, 0, size_);
        for (std::uint16_t queue = 0U; queue < queue_count_; ++queue) {
            QueueRegionHeader* header = region_header(queue);
            atomic_store(header->features, static_cast<std::uint64_t>(0U),
                         std::memory_order_relaxed);
            atomic_store(header->version, static_cast<std::uint16_t>(1U),
                         std::memory_order_relaxed);
            atomic_store(header->desc_num, queue_size_,
                         std::memory_order_relaxed);
            atomic_store(header->last_inflight_io, static_cast<std::uint16_t>(0U),
                         std::memory_order_relaxed);
            atomic_store(header->used_idx, static_cast<std::uint16_t>(0U),
                         std::memory_order_relaxed);
        }
        next_counter_.store(0U, std::memory_order_relaxed);
    }

    void sanitize_existing_memory() {
        for (std::uint16_t queue = 0U; queue < queue_count_; ++queue) {
            QueueRegionHeader* header = region_header(queue);
            const std::uint16_t version =
                atomic_load(header->version, std::memory_order_acquire);
            if (version != 1U) {
                throw std::invalid_argument("uninitialized inflight region");
            }
            atomic_store(header->desc_num, queue_size_,
                         std::memory_order_release);
            atomic_store(header->features, static_cast<std::uint64_t>(0U),
                         std::memory_order_release);
        }
    }

    void restore_next_counter() {
        std::uint64_t maximum = 0U;
        bool found = false;
        for (std::uint16_t queue = 0U; queue < queue_count_; ++queue) {
            for (std::uint16_t descriptor = 0U; descriptor < queue_size_;
                 ++descriptor) {
                const std::uint64_t value = counter(queue, descriptor);
                if (is_inflight(queue, descriptor)) {
                    found = true;
                }
                if (value > maximum) {
                    maximum = value;
                    found = true;
                }
            }
        }
        next_counter_.store(found ? maximum + 1U : 0U,
                            std::memory_order_release);
    }

    template <typename T>
    static T atomic_load(const T& value, std::memory_order order) {
        return reinterpret_cast<const std::atomic<T>*>(&value)->load(order);
    }

    template <typename T>
    static void atomic_store(T& value, T desired, std::memory_order order) {
        reinterpret_cast<std::atomic<T>*>(&value)->store(desired, order);
    }

    std::uint16_t queue_count_;
    std::uint16_t queue_size_;
    std::size_t region_size_;
    std::size_t size_;
    std::size_t owned_words_;
    std::unique_ptr<std::uint64_t[]> owned_memory_;
    std::uint8_t* memory_;
    bool initialize_;
    std::atomic<std::uint64_t> next_counter_{0U};
};

struct UsedElement {
    std::uint16_t id = 0U;
    std::uint32_t len = 0U;
};

class UsedRingAccess {
 public:
    virtual ~UsedRingAccess() = default;
    virtual std::uint16_t queue_size() const = 0;
    virtual std::uint16_t used_idx(std::uint16_t queue) const = 0;
    virtual UsedElement element(std::uint16_t queue,
                                std::uint16_t slot) const = 0;
    virtual void write_element(std::uint16_t queue,
                               std::uint16_t slot,
                               UsedElement element) = 0;
    virtual void publish_used_idx(std::uint16_t queue,
                                  std::uint16_t used_idx) = 0;
};

class MemoryUsedRing final : public UsedRingAccess {
 public:
    MemoryUsedRing(std::uint16_t queue_count, std::uint16_t queue_size)
        : queue_count_(queue_count),
          queue_size_(queue_size),
          elements_(queue_count),
          indices_(queue_count, 0U),
          mutexes_(queue_count) {
        if (!InflightBuffer::valid_queue_size(queue_size)) {
            throw std::invalid_argument("invalid used ring queue size");
        }
        for (auto& queue_elements : elements_) {
            queue_elements.resize(queue_size);
        }
    }

    std::uint16_t queue_size() const override {
        return queue_size_;
    }

    std::uint16_t used_idx(std::uint16_t queue) const override {
        check_queue(queue);
        std::lock_guard<std::mutex> lock(mutexes_[queue]);
        return indices_[queue];
    }

    UsedElement element(std::uint16_t queue,
                        std::uint16_t slot) const override {
        check_queue(queue);
        check_slot(slot);
        std::lock_guard<std::mutex> lock(mutexes_[queue]);
        return elements_[queue][slot];
    }

    void write_element(std::uint16_t queue,
                       std::uint16_t slot,
                       UsedElement element) override {
        check_queue(queue);
        check_slot(slot);
        std::lock_guard<std::mutex> lock(mutexes_[queue]);
        elements_[queue][slot] = element;
    }

    void publish_used_idx(std::uint16_t queue,
                          std::uint16_t used_idx) override {
        check_queue(queue);
        std::lock_guard<std::mutex> lock(mutexes_[queue]);
        indices_[queue] = used_idx;
    }

 private:
    void check_queue(std::uint16_t queue) const {
        if (queue >= queue_count_) {
            throw std::out_of_range("used ring queue index");
        }
    }

    void check_slot(std::uint16_t slot) const {
        if (slot >= queue_size_) {
            throw std::out_of_range("used ring slot");
        }
    }

    std::uint16_t queue_count_;
    std::uint16_t queue_size_;
    std::vector<std::vector<UsedElement>> elements_;
    std::vector<std::uint16_t> indices_;
    mutable std::vector<std::mutex> mutexes_;
};

struct ReplayResult {
    Status status = Status::Ok;
    std::uint32_t used_len = 0U;
};

struct RecoveryStats {
    Status status = Status::Ok;
    std::uint64_t scanned = 0U;
    std::uint64_t committed_without_replay = 0U;
    std::uint64_t replayed = 0U;
    std::uint64_t cleared = 0U;
    std::uint64_t published = 0U;
};

class InflightRecovery {
 public:
    using ReplayFunction = std::function<ReplayResult(
        std::uint16_t queue, std::uint16_t descriptor, std::uint64_t counter)>;

    static RecoveryStats recover(InflightBuffer& inflight,
                                 UsedRingAccess& used_ring,
                                 const ReplayFunction& replay) {
        if (used_ring.queue_size() != inflight.queue_size()) {
            RecoveryStats invalid;
            invalid.status = Status::Invalid;
            return invalid;
        }

        RecoveryStats stats;

        // First reconcile committed used-ring entries. A difference means a
        // crash happened after the used index was published but before the
        // corresponding inflight entries were cleared. Such requests have
        // already completed from the guest's point of view and must not be
        // replayed or reported again.
        for (std::uint16_t queue = 0U; queue < inflight.queue_count();
             ++queue) {
            const std::uint16_t ring_idx = used_ring.used_idx(queue);
            const std::uint16_t persisted_idx = inflight.used_idx(queue);
            const std::uint16_t difference =
                static_cast<std::uint16_t>(ring_idx - persisted_idx);
            if (difference > inflight.queue_size()) {
                stats.status = Status::IoError;
                return stats;
            }
            std::uint16_t cursor = persisted_idx;
            for (std::uint16_t count = 0U; count < difference; ++count) {
                const std::uint16_t slot = static_cast<std::uint16_t>(
                    cursor % inflight.queue_size());
                const UsedElement element = used_ring.element(queue, slot);
                if (element.id < inflight.queue_size()) {
                    if (inflight.is_inflight(queue, element.id)) {
                        inflight.clear(queue, element.id);
                        ++stats.cleared;
                    }
                    ++stats.committed_without_replay;
                }
                cursor = static_cast<std::uint16_t>(cursor + 1U);
            }
            inflight.set_used_idx_after_clear(queue, ring_idx);
        }

        // Replay every still-inflight request in its original global counter
        // order. Writes are idempotent, and the guest-visible used-ring index
        // advances exactly once per request.
        const auto pending = inflight.scan_all();
        stats.scanned = static_cast<std::uint64_t>(pending.size());
        for (const InflightSlot& item : pending) {
            if (!inflight.is_inflight(item.queue, item.descriptor)) {
                continue;
            }
            ReplayResult result;
            try {
                result = replay(item.queue, item.descriptor, item.counter);
            } catch (...) {
                stats.status = Status::IoError;
                return stats;
            }
            if (result.status != Status::Ok) {
                stats.status = result.status;
                return stats;
            }

            std::uint16_t ring_idx = used_ring.used_idx(item.queue);
            const std::uint16_t slot = static_cast<std::uint16_t>(
                ring_idx % inflight.queue_size());
            inflight.mark_used(item.queue, item.descriptor);
            used_ring.write_element(
                item.queue, slot,
                UsedElement{item.descriptor, result.used_len});
            const std::uint16_t next_idx =
                static_cast<std::uint16_t>(ring_idx + 1U);
            used_ring.publish_used_idx(item.queue, next_idx);

            inflight.clear(item.queue, item.descriptor);
            inflight.set_used_idx_after_clear(item.queue, next_idx);
            ++stats.replayed;
            ++stats.published;
        }

        return stats;
    }
};

}  // namespace vhost_blk

#endif  // VHOST_BLK_INFLIGHT_HPP
