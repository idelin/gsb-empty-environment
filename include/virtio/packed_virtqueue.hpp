#ifndef VIRTIO_PACKED_VIRTQUEUE_HPP
#define VIRTIO_PACKED_VIRTQUEUE_HPP

// A small, dependency-free implementation of the VirtIO 1.2 packed
// virtqueue protocol (VirtIO 1.2, section 2.8).
//
// The two endpoints intentionally keep very little state hidden from the
// caller.  In particular, BufferAddr values are treated as addresses in the
// shared address space.  When both ends run in one process this means that a
// payload address is simply reinterpret_cast<std::uint64_t>(pointer).

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) && \
    (__BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__)
#error "This packed virtqueue implementation requires a little-endian target"
#endif

#ifndef VIRTQ_DESC_F_NEXT
#define VIRTQ_DESC_F_NEXT 1
#endif
#ifndef VIRTQ_DESC_F_WRITE
#define VIRTQ_DESC_F_WRITE 2
#endif
#ifndef VIRTQ_DESC_F_INDIRECT
#define VIRTQ_DESC_F_INDIRECT 4
#endif
#ifndef VIRTQ_DESC_F_AVAIL
#define VIRTQ_DESC_F_AVAIL 7
#endif
#ifndef VIRTQ_DESC_F_USED
#define VIRTQ_DESC_F_USED 15
#endif
#ifndef VRING_PACKED_DESC_F_AVAIL
#define VRING_PACKED_DESC_F_AVAIL VIRTQ_DESC_F_AVAIL
#endif
#ifndef VRING_PACKED_DESC_F_USED
#define VRING_PACKED_DESC_F_USED VIRTQ_DESC_F_USED
#endif
#ifndef RING_EVENT_FLAGS_ENABLE
#define RING_EVENT_FLAGS_ENABLE 0
#endif
#ifndef RING_EVENT_FLAGS_DISABLE
#define RING_EVENT_FLAGS_DISABLE 1
#endif
#ifndef RING_EVENT_FLAGS_DESC
#define RING_EVENT_FLAGS_DESC 2
#endif
#ifndef VRING_PACKED_EVENT_FLAG_ENABLE
#define VRING_PACKED_EVENT_FLAG_ENABLE RING_EVENT_FLAGS_ENABLE
#endif
#ifndef VRING_PACKED_EVENT_FLAG_DISABLE
#define VRING_PACKED_EVENT_FLAG_DISABLE RING_EVENT_FLAGS_DISABLE
#endif
#ifndef VRING_PACKED_EVENT_FLAG_DESC
#define VRING_PACKED_EVENT_FLAG_DESC RING_EVENT_FLAGS_DESC
#endif
#ifndef VRING_PACKED_EVENT_F_WRAP_CTR
#define VRING_PACKED_EVENT_F_WRAP_CTR 15
#endif

namespace virtio {
namespace packed {

inline constexpr std::uint16_t kDescFNext = VIRTQ_DESC_F_NEXT;
inline constexpr std::uint16_t kDescFWrite = VIRTQ_DESC_F_WRITE;
inline constexpr std::uint16_t kDescFIndirect = VIRTQ_DESC_F_INDIRECT;
inline constexpr std::uint16_t kDescFAvailShift = VIRTQ_DESC_F_AVAIL;
inline constexpr std::uint16_t kDescFUsedShift = VIRTQ_DESC_F_USED;
inline constexpr std::uint16_t kDescFAvailBit =
    static_cast<std::uint16_t>(std::uint16_t{1} << kDescFAvailShift);
inline constexpr std::uint16_t kDescFUsedBit =
    static_cast<std::uint16_t>(std::uint16_t{1} << kDescFUsedShift);

inline constexpr std::uint16_t kRingEventEnable = RING_EVENT_FLAGS_ENABLE;
inline constexpr std::uint16_t kRingEventDisable = RING_EVENT_FLAGS_DISABLE;
inline constexpr std::uint16_t kRingEventDesc = RING_EVENT_FLAGS_DESC;
inline constexpr std::uint16_t kEventWrapBit = std::uint16_t{0x8000u};
inline constexpr std::uint16_t kEventOffsetMask = std::uint16_t{0x7fffu};
inline constexpr std::uint16_t kMaxQueueSize = std::uint16_t{32768};

struct alignas(16) VirtqDesc {
    std::uint64_t addr;
    std::uint32_t len;
    std::uint16_t id;
    std::uint16_t flags;
};

static_assert(sizeof(VirtqDesc) == 16, "virtq_desc must be 16 bytes");
static_assert(alignof(VirtqDesc) == 16, "virtq_desc must be 16-byte aligned");
static_assert(offsetof(VirtqDesc, addr) == 0, "bad virtq_desc.addr offset");
static_assert(offsetof(VirtqDesc, len) == 8, "bad virtq_desc.len offset");
static_assert(offsetof(VirtqDesc, id) == 12, "bad virtq_desc.id offset");
static_assert(offsetof(VirtqDesc, flags) == 14, "bad virtq_desc.flags offset");

struct alignas(4) VirtqEventSuppress {
    // Bits 14:0 are the descriptor offset.  Bit 15 is the wrap counter.
    std::uint16_t desc_event_off;
    // Bits 1:0 are one of RING_EVENT_FLAGS_{ENABLE,DISABLE,DESC}.
    std::uint16_t desc_event_flags;

    constexpr std::uint16_t offset() const noexcept {
        return static_cast<std::uint16_t>(desc_event_off & kEventOffsetMask);
    }

    constexpr bool wrap() const noexcept {
        return (desc_event_off & kEventWrapBit) != 0;
    }

    constexpr std::uint16_t action() const noexcept {
        return static_cast<std::uint16_t>(desc_event_flags & std::uint16_t{3});
    }

    void set_enable() noexcept {
        desc_event_off = 0;
        desc_event_flags = kRingEventEnable;
    }

    void set_disable() noexcept {
        desc_event_off = 0;
        desc_event_flags = kRingEventDisable;
    }

    void set_desc(std::uint16_t descriptor_index, bool wrap_counter) noexcept {
        const std::uint16_t off = static_cast<std::uint16_t>(
            descriptor_index & kEventOffsetMask);
        desc_event_off = static_cast<std::uint16_t>(
            off | (wrap_counter ? kEventWrapBit : std::uint16_t{0}));
        desc_event_flags = kRingEventDesc;
    }
};

static_assert(sizeof(VirtqEventSuppress) == 4,
              "virtq_event_suppress must be 4 bytes");
static_assert(alignof(VirtqEventSuppress) == 4,
              "virtq_event_suppress must be 4-byte aligned");
static_assert(offsetof(VirtqEventSuppress, desc_event_off) == 0,
              "bad virtq_event_suppress offset");
static_assert(offsetof(VirtqEventSuppress, desc_event_flags) == 2,
              "bad virtq_event_suppress flags offset");

using virtq_desc = VirtqDesc;
using virtq_event_suppress = VirtqEventSuppress;

struct RingPosition {
    std::uint16_t index = 0;
    bool wrap = true;

    friend constexpr bool operator==(const RingPosition& lhs,
                                     const RingPosition& rhs) noexcept {
        return lhs.index == rhs.index && lhs.wrap == rhs.wrap;
    }

    friend constexpr bool operator!=(const RingPosition& lhs,
                                     const RingPosition& rhs) noexcept {
        return !(lhs == rhs);
    }
};

namespace detail {

inline std::uint16_t load_acquire_u16(const std::uint16_t* value) noexcept {
#if defined(__GNUC__) || defined(__clang__)
    return __atomic_load_n(value, __ATOMIC_ACQUIRE);
#else
    const std::uint16_t result = *value;
    std::atomic_thread_fence(std::memory_order_acquire);
    return result;
#endif
}

inline void store_release_u16(std::uint16_t* value,
                              std::uint16_t new_value) noexcept {
#if defined(__GNUC__) || defined(__clang__)
    __atomic_store_n(value, new_value, __ATOMIC_RELEASE);
#else
    std::atomic_thread_fence(std::memory_order_release);
    *value = new_value;
#endif
}

inline void store_relaxed_u16(std::uint16_t* value,
                              std::uint16_t new_value) noexcept {
#if defined(__GNUC__) || defined(__clang__)
    __atomic_store_n(value, new_value, __ATOMIC_RELAXED);
#else
    *value = new_value;
#endif
}

inline void write_event(VirtqEventSuppress& event, std::uint16_t offset_wrap,
                        std::uint16_t flags) noexcept {
    // Publish the target before publishing the action that consumes it.
    store_relaxed_u16(&event.desc_event_off, offset_wrap);
    store_release_u16(&event.desc_event_flags, flags);
}

inline std::uint16_t read_event_flags(
    const VirtqEventSuppress& event) noexcept {
    return load_acquire_u16(&event.desc_event_flags);
}

inline RingPosition advance_position(RingPosition position,
                                     std::uint16_t queue_size,
                                     std::uint32_t count = 1) noexcept {
    for (std::uint32_t i = 0; i < count; ++i) {
        if (position.index + 1u == queue_size) {
            position.index = 0;
            position.wrap = !position.wrap;
        } else {
            ++position.index;
        }
    }
    return position;
}

// Number of forward descriptor steps from "from" to "to", assuming that the
// destination is no more than one ring lap away.  A negative result means
// that the destination lies behind "from" in the current lap.
inline std::int64_t forward_distance(RingPosition from, RingPosition to,
                                     std::uint16_t queue_size) noexcept {
    if (to.wrap == from.wrap) {
        if (to.index >= from.index) {
            return static_cast<std::int64_t>(to.index) -
                   static_cast<std::int64_t>(from.index);
        }
        return -static_cast<std::int64_t>(from.index) +
               static_cast<std::int64_t>(to.index);
    }
    return static_cast<std::int64_t>(queue_size) -
           static_cast<std::int64_t>(from.index) +
           static_cast<std::int64_t>(to.index);
}

}  // namespace detail

inline bool event_should_fire(const VirtqEventSuppress& event,
                              std::uint16_t queue_size, RingPosition old_position,
                              RingPosition new_position,
                              std::uint32_t advanced_slots = 0) noexcept {
    const std::uint16_t action = static_cast<std::uint16_t>(
        detail::read_event_flags(event) & std::uint16_t{3});

    if (action == kRingEventEnable) {
        return true;
    }
    if (action == kRingEventDisable || action == 3) {
        return false;
    }
    if (queue_size == 0) {
        return false;
    }

    const std::uint16_t event_offset =
        static_cast<std::uint16_t>(
            detail::load_acquire_u16(&event.desc_event_off) &
            kEventOffsetMask);
    if (event_offset >= queue_size) {
        return false;
    }
    const bool event_wrap =
        (detail::load_acquire_u16(&event.desc_event_off) & kEventWrapBit) != 0;

    // The descriptor at event_offset is a "last descriptor" target.  The
    // event fires once the cursor has moved past it; the half-open interval
    // [old, old + advanced_slots) also handles a wrap of the ring correctly.
    const std::int64_t target = detail::forward_distance(
        old_position, RingPosition{event_offset, event_wrap}, queue_size);
    std::int64_t travelled = 0;
    if (advanced_slots != 0) {
        travelled = static_cast<std::int64_t>(advanced_slots);
    } else {
        travelled = detail::forward_distance(old_position, new_position,
                                             queue_size);
    }
    return target >= 0 && target < travelled;
}

inline bool event_position_matches(const VirtqEventSuppress& event,
                                   RingPosition position) noexcept {
    if (event.action() != kRingEventDesc) {
        return false;
    }
    return event.offset() == position.index && event.wrap() == position.wrap;
}

inline bool descriptor_is_available(std::uint16_t flags,
                                    bool wrap_counter) noexcept {
    const bool avail = (flags & kDescFAvailBit) != 0;
    const bool used = (flags & kDescFUsedBit) != 0;
    return avail == wrap_counter && used != wrap_counter;
}

inline bool descriptor_is_used(std::uint16_t flags,
                               bool wrap_counter) noexcept {
    const bool avail = (flags & kDescFAvailBit) != 0;
    const bool used = (flags & kDescFUsedBit) != 0;
    return avail == wrap_counter && used == wrap_counter;
}

inline std::uint16_t make_available_flags(std::uint16_t flags,
                                          bool wrap_counter) noexcept {
    std::uint16_t result = static_cast<std::uint16_t>(
        flags & static_cast<std::uint16_t>(~(kDescFAvailBit | kDescFUsedBit)));
    if (wrap_counter) {
        result = static_cast<std::uint16_t>(result | kDescFAvailBit);
    } else {
        result = static_cast<std::uint16_t>(result | kDescFUsedBit);
    }
    return result;
}

inline std::uint16_t make_used_flags(std::uint16_t flags,
                                     bool wrap_counter) noexcept {
    std::uint16_t result = static_cast<std::uint16_t>(
        flags & static_cast<std::uint16_t>(~(kDescFAvailBit | kDescFUsedBit)));
    if (wrap_counter) {
        result = static_cast<std::uint16_t>(result | kDescFAvailBit |
                                             kDescFUsedBit);
    }
    return result;
}

struct SgBuffer {
    // Address in the shared address space.  Payload bytes are never copied by
    // submit/complete; they stay in these buffers.
    std::uint64_t addr = 0;
    std::uint32_t len = 0;
    bool writable = false;
};

struct DriverConfig {
    bool indirect_enabled = true;
    // A request with strictly more than this many scatter-gather entries is
    // placed in an indirect table even if its linear chain would fit.
    std::size_t indirect_threshold = 8;
};

enum class SubmitStatus {
    Ok,
    InvalidArgument,
    DuplicateId,
    NoSpace
};

struct SubmitResult {
    SubmitStatus status = SubmitStatus::InvalidArgument;
    std::uint16_t head_index = 0;
    bool head_wrap = true;
    std::uint16_t ring_slots = 0;
    bool indirect = false;
    bool kick = false;

    explicit operator bool() const noexcept {
        return status == SubmitStatus::Ok;
    }
};

struct Completion {
    std::uint16_t id = 0;
    std::uint32_t written_len = 0;
    std::uint16_t head_index = 0;
    std::uint16_t ring_slots = 0;
    bool indirect = false;
    std::vector<SgBuffer> buffers;
};

struct PackedRingView {
    std::uint16_t queue_size = 0;
    VirtqDesc* descriptors = nullptr;
    // Driver Event Suppression: written by the driver, read by the device to
    // control interrupts sent to the driver.
    VirtqEventSuppress* driver_event = nullptr;
    // Device Event Suppression: written by the device, read by the driver to
    // control kicks sent to the device.
    VirtqEventSuppress* device_event = nullptr;
};

class PackedRing {
public:
    explicit PackedRing(std::uint16_t queue_size)
        : queue_size_(validated_size(queue_size)),
          descriptors_(static_cast<std::size_t>(queue_size_)),
          driver_event_{},
          device_event_{} {
        reset();
    }

    PackedRing(const PackedRing&) = delete;
    PackedRing& operator=(const PackedRing&) = delete;

    std::uint16_t size() const noexcept {
        return queue_size_;
    }

    VirtqDesc* descriptors() noexcept {
        return descriptors_.data();
    }

    const VirtqDesc* descriptors() const noexcept {
        return descriptors_.data();
    }

    // Driver Event Suppression, stored in the driver area.  The driver writes
    // this structure to control interrupts sent by the device.
    VirtqEventSuppress& driver_event() noexcept {
        return driver_event_;
    }

    const VirtqEventSuppress& driver_event() const noexcept {
        return driver_event_;
    }

    // Device Event Suppression, stored in the device area.  The device writes
    // this structure to control kicks sent by the driver.
    VirtqEventSuppress& device_event() noexcept {
        return device_event_;
    }

    const VirtqEventSuppress& device_event() const noexcept {
        return device_event_;
    }

    PackedRingView view() noexcept {
        return PackedRingView{queue_size_, descriptors_.data(), &driver_event_,
                              &device_event_};
    }

    void reset() {
        std::fill(descriptors_.begin(), descriptors_.end(), VirtqDesc{});
        detail::write_event(driver_event_, 0, kRingEventEnable);
        detail::write_event(device_event_, 0, kRingEventEnable);
    }

private:
    static std::uint16_t validated_size(std::uint16_t queue_size) {
        if (queue_size == 0 || queue_size > kMaxQueueSize) {
            throw std::invalid_argument(
                "packed virtqueue size must be in [1, 32768]");
        }
        return queue_size;
    }

    std::uint16_t queue_size_;
    std::vector<VirtqDesc> descriptors_;
    VirtqEventSuppress driver_event_;
    VirtqEventSuppress device_event_;
};

namespace detail {

inline PackedRingView validate_view(const PackedRingView& view) {
    if (view.queue_size == 0 || view.queue_size > kMaxQueueSize ||
        view.descriptors == nullptr || view.driver_event == nullptr ||
        view.device_event == nullptr) {
        throw std::invalid_argument("invalid packed virtqueue view");
    }
    return view;
}

struct SlotState {
    bool occupied = false;
    std::uint16_t request_id = 0;
};

struct DriverRequest {
    std::uint16_t id = 0;
    std::uint16_t head_index = 0;
    bool head_wrap = true;
    std::uint16_t ring_slots = 0;
    bool indirect = false;
    std::uint32_t indirect_len = 0;
    std::uint64_t indirect_addr = 0;
    std::vector<SgBuffer> buffers;
    std::vector<VirtqDesc> indirect_table;
};

inline bool checked_add(std::size_t& value, std::size_t increment) noexcept {
    if (increment > std::numeric_limits<std::size_t>::max() - value) {
        return false;
    }
    value += increment;
    return true;
}

}  // namespace detail

class PackedDriver {
public:
    explicit PackedDriver(const PackedRingView& view,
                          DriverConfig config = {})
        : view_(detail::validate_view(view)),
          config_(config),
          slots_(static_cast<std::size_t>(view.queue_size)) {
        reset();
    }

    explicit PackedDriver(PackedRing& ring, DriverConfig config = {})
        : PackedDriver(ring.view(), config) {}

    PackedDriver(const PackedDriver&) = delete;
    PackedDriver& operator=(const PackedDriver&) = delete;

    void reset() noexcept {
        std::fill(descriptors(),
                  descriptors() + static_cast<std::size_t>(view_.queue_size),
                  VirtqDesc{});
        detail::write_event(driver_event(), 0, kRingEventEnable);
        std::fill(slots_.begin(), slots_.end(), detail::SlotState{});
        pending_.clear();
        pending_order_.clear();
        next_avail_index_ = 0;
        driver_wrap_counter_ = true;
        in_flight_slots_ = 0;
    }

    void set_indirect_enabled(bool enabled) noexcept {
        config_.indirect_enabled = enabled;
    }

    void set_indirect_threshold(std::size_t threshold) noexcept {
        config_.indirect_threshold = threshold;
    }

    bool indirect_enabled() const noexcept {
        return config_.indirect_enabled;
    }

    std::size_t indirect_threshold() const noexcept {
        return config_.indirect_threshold;
    }

    RingPosition next_available_position() const noexcept {
        return RingPosition{next_avail_index_, driver_wrap_counter_};
    }

    std::uint16_t next_avail_index() const noexcept {
        return next_avail_index_;
    }

    bool driver_wrap_counter() const noexcept {
        return driver_wrap_counter_;
    }

    std::size_t available_slots() const noexcept {
        return static_cast<std::size_t>(view_.queue_size) - in_flight_slots_;
    }

    std::size_t in_flight_count() const noexcept {
        return pending_.size();
    }

    std::size_t in_flight_slots() const noexcept {
        return in_flight_slots_;
    }

    std::uint16_t queue_size() const noexcept {
        return view_.queue_size;
    }

    VirtqDesc* descriptors() noexcept {
        return view_.descriptors;
    }

    const VirtqDesc* descriptors() const noexcept {
        return view_.descriptors;
    }

    VirtqEventSuppress& device_event() noexcept {
        return *view_.device_event;
    }

    const VirtqEventSuppress& device_event() const noexcept {
        return *view_.device_event;
    }

    VirtqEventSuppress& driver_event() noexcept {
        return *view_.driver_event;
    }

    const VirtqEventSuppress& driver_event() const noexcept {
        return *view_.driver_event;
    }

    // Driver Event Suppression is written by the driver.
    void enable_interrupts() noexcept {
        detail::write_event(driver_event(), 0, kRingEventEnable);
    }

    void disable_interrupts() noexcept {
        detail::write_event(driver_event(), 0, kRingEventDisable);
    }

    void set_interrupt_event(std::uint16_t descriptor_index,
                             bool wrap_counter) noexcept {
        detail::write_event(
            driver_event(),
            static_cast<std::uint16_t>(
                (descriptor_index & kEventOffsetMask) |
                (wrap_counter ? kEventWrapBit : std::uint16_t{0})),
            kRingEventDesc);
    }

    bool should_kick(RingPosition old_position,
                     RingPosition new_position) const noexcept {
        return event_should_fire(device_event(), view_.queue_size, old_position,
                                 new_position);
    }

    bool should_kick(RingPosition old_position, RingPosition new_position,
                     std::uint32_t advanced_slots) const noexcept {
        return event_should_fire(device_event(), view_.queue_size, old_position,
                                 new_position, advanced_slots);
    }

    SubmitResult submit(std::uint16_t id, const SgBuffer* buffers,
                        std::size_t count) {
        SubmitResult result;
        if (buffers == nullptr || count == 0) {
            result.status = SubmitStatus::InvalidArgument;
            return result;
        }
        if (pending_.find(id) != pending_.end()) {
            result.status = SubmitStatus::DuplicateId;
            return result;
        }

        const bool linear_fits = can_allocate(count);
        bool use_indirect = false;
        if (config_.indirect_enabled) {
            if (!linear_fits || count > config_.indirect_threshold) {
                use_indirect = can_allocate(1);
            }
        }
        if (!linear_fits && !use_indirect) {
            result.status = SubmitStatus::NoSpace;
            return result;
        }

        const std::uint16_t field_slots =
            use_indirect ? std::uint16_t{1}
                         : static_cast<std::uint16_t>(count);

        detail::DriverRequest request;
        request.id = id;
        request.head_index = next_avail_index_;
        request.head_wrap = driver_wrap_counter_;
        request.ring_slots = field_slots;
        request.indirect = use_indirect;
        request.buffers.assign(buffers, buffers + count);

        if (use_indirect) {
            const std::size_t bytes = count * sizeof(VirtqDesc);
            if (count > std::numeric_limits<std::uint32_t>::max() /
                            sizeof(VirtqDesc) ||
                bytes / sizeof(VirtqDesc) != count) {
                result.status = SubmitStatus::InvalidArgument;
                return result;
            }
            request.indirect_table.resize(count);
            for (std::size_t i = 0; i < count; ++i) {
                const std::uint16_t flags = static_cast<std::uint16_t>(
                    (i + 1u < count ? kDescFNext : std::uint16_t{0}) |
                    (buffers[i].writable ? kDescFWrite : std::uint16_t{0}));
                request.indirect_table[i] =
                    VirtqDesc{buffers[i].addr, buffers[i].len, id, flags};
            }
            request.indirect_len = static_cast<std::uint32_t>(bytes);
            request.indirect_addr = reinterpret_cast<std::uint64_t>(
                request.indirect_table.data());
        }

        const RingPosition old_position = next_available_position();
        const RingPosition head_position = old_position;
        std::uint16_t exposed_head_flags = 0;

        if (use_indirect) {
            VirtqDesc& head = descriptors()[head_position.index];
            head.addr = request.indirect_addr;
            head.len = request.indirect_len;
            head.id = id;
            exposed_head_flags = make_available_flags(
                static_cast<std::uint16_t>(kDescFIndirect), head_position.wrap);
        } else {
            for (std::size_t i = 1; i < count; ++i) {
                RingPosition position = detail::advance_position(
                    head_position, view_.queue_size,
                    static_cast<std::uint32_t>(i));
                VirtqDesc& desc = descriptors()[position.index];
                desc.addr = buffers[i].addr;
                desc.len = buffers[i].len;
                desc.id = id;
                const std::uint16_t base_flags = static_cast<std::uint16_t>(
                    (i + 1u < count ? kDescFNext : std::uint16_t{0}) |
                    (buffers[i].writable ? kDescFWrite : std::uint16_t{0}));
                detail::store_release_u16(
                    &desc.flags,
                    make_available_flags(base_flags, position.wrap));
            }

            VirtqDesc& head = descriptors()[head_position.index];
            head.addr = buffers[0].addr;
            head.len = buffers[0].len;
            head.id = id;
            const std::uint16_t head_flags = static_cast<std::uint16_t>(
                (count > 1 ? kDescFNext : std::uint16_t{0}) |
                (buffers[0].writable ? kDescFWrite : std::uint16_t{0}));
            exposed_head_flags =
                make_available_flags(head_flags, head_position.wrap);
        }

        mark_allocated(request);
        const RingPosition after = detail::advance_position(
            head_position, view_.queue_size,
            static_cast<std::uint32_t>(field_slots));
        next_avail_index_ = after.index;
        driver_wrap_counter_ = after.wrap;
        pending_order_.push_back(id);
        pending_.emplace(id, std::move(request));

        // This is the single publish point for the whole request.  The head
        // descriptor is deliberately written after all chained descriptors and
        // after the indirect table has been made visible.
        std::atomic_thread_fence(std::memory_order_release);
        detail::store_release_u16(
            &descriptors()[head_position.index].flags, exposed_head_flags);

        result.status = SubmitStatus::Ok;
        result.head_index = head_position.index;
        result.head_wrap = head_position.wrap;
        result.ring_slots = field_slots;
        result.indirect = use_indirect;
        result.kick = should_kick(old_position, next_available_position(),
                                  field_slots);
        return result;
    }

    SubmitResult submit(std::uint16_t id,
                        const std::vector<SgBuffer>& buffers) {
        return submit(id, buffers.data(), buffers.size());
    }

    SubmitResult submit(std::uint16_t id,
                        std::initializer_list<SgBuffer> buffers) {
        return submit(id, buffers.begin(), buffers.size());
    }

    std::optional<Completion> poll_used() {
        for (auto order_it = pending_order_.begin();
             order_it != pending_order_.end();) {
            auto request_it = pending_.find(*order_it);
            if (request_it == pending_.end()) {
                order_it = pending_order_.erase(order_it);
                continue;
            }
            std::optional<Completion> completion =
                completion_if_used(request_it->second);
            if (!completion.has_value()) {
                ++order_it;
                continue;
            }
            pending_order_.erase(order_it);
            return completion;
        }
        return std::nullopt;
    }

    std::vector<Completion> poll_used_all() {
        std::vector<Completion> completions;
        for (auto order_it = pending_order_.begin();
             order_it != pending_order_.end();) {
            auto request_it = pending_.find(*order_it);
            if (request_it == pending_.end()) {
                order_it = pending_order_.erase(order_it);
                continue;
            }
            std::optional<Completion> completion =
                completion_if_used(request_it->second);
            if (!completion.has_value()) {
                ++order_it;
                continue;
            }
            completions.push_back(std::move(*completion));
            order_it = pending_order_.erase(order_it);
        }
        return completions;
    }

private:
    bool can_allocate(std::size_t count) const noexcept {
        if (count == 0 || count > static_cast<std::size_t>(view_.queue_size)) {
            return false;
        }
        RingPosition position{next_avail_index_, driver_wrap_counter_};
        for (std::size_t i = 0; i < count; ++i) {
            if (slots_[position.index].occupied) {
                return false;
            }
            position = detail::advance_position(position, view_.queue_size);
        }
        return true;
    }

    void mark_allocated(const detail::DriverRequest& request) {
        RingPosition position{request.head_index, request.head_wrap};
        for (std::uint16_t i = 0; i < request.ring_slots; ++i) {
            detail::SlotState& slot = slots_[position.index];
            slot.occupied = true;
            slot.request_id = request.id;
            ++in_flight_slots_;
            position = detail::advance_position(position, view_.queue_size);
        }
    }

    std::optional<Completion> completion_if_used(
        const detail::DriverRequest& request) {
        const VirtqDesc& head = descriptors()[request.head_index];
        const std::uint16_t flags =
            detail::load_acquire_u16(&head.flags);
        if (!descriptor_is_used(flags, request.head_wrap)) {
            return std::nullopt;
        }

        // The device writes the request id back into the used head.  Use that
        // id to locate the exact request, then verify the head as a safeguard
        // against a stale or malformed descriptor.
        const std::uint16_t used_id =
            detail::load_acquire_u16(&head.id);
        if (used_id != request.id) {
            return std::nullopt;
        }
        auto request_it = pending_.find(used_id);
        if (request_it == pending_.end() ||
            request_it->second.head_index != request.head_index) {
            return std::nullopt;
        }

        Completion completion;
        completion.id = request_it->second.id;
        completion.written_len = head.len;
        completion.head_index = request_it->second.head_index;
        completion.ring_slots = request_it->second.ring_slots;
        completion.indirect = request_it->second.indirect;
        completion.buffers = request_it->second.buffers;

        RingPosition position{request_it->second.head_index,
                              request_it->second.head_wrap};
        for (std::uint16_t i = 0; i < request_it->second.ring_slots; ++i) {
            detail::SlotState& slot = slots_[position.index];
            slot = detail::SlotState{};
            --in_flight_slots_;
            position = detail::advance_position(position, view_.queue_size);
        }
        pending_.erase(request_it);
        return completion;
    }

    PackedRingView view_;
    DriverConfig config_;
    std::vector<detail::SlotState> slots_;
    std::map<std::uint16_t, detail::DriverRequest> pending_;
    std::vector<std::uint16_t> pending_order_;
    std::uint16_t next_avail_index_ = 0;
    bool driver_wrap_counter_ = true;
    std::size_t in_flight_slots_ = 0;
};

enum class DevicePopStatus {
    Ok,
    Empty,
    ProtocolError,
    DuplicateId
};

struct DeviceRequest {
    std::uint16_t id = 0;
    std::uint16_t head_index = 0;
    bool head_wrap = true;
    std::uint16_t ring_slots = 0;
    bool indirect = false;
    std::uint64_t indirect_addr = 0;
    std::uint32_t indirect_len = 0;
    std::vector<SgBuffer> buffers;
    std::size_t readable_bytes = 0;
    std::size_t writable_bytes = 0;

    // Offset is relative to the concatenation of device-readable segments.
    std::size_t read(std::size_t offset, void* destination,
                     std::size_t length) const {
        if (destination == nullptr || length == 0) {
            return 0;
        }
        std::size_t copied = 0;
        std::size_t segment_base = 0;
        for (const SgBuffer& buffer : buffers) {
            if (!buffer.writable) {
                const std::size_t segment_length =
                    static_cast<std::size_t>(buffer.len);
                const std::size_t cursor = offset + copied;
                if (cursor < segment_base + segment_length) {
                    const std::size_t within =
                        cursor > segment_base ? cursor - segment_base : 0;
                    const std::size_t available = segment_length - within;
                    const std::size_t take = std::min(available, length - copied);
                    const auto* source = reinterpret_cast<const std::uint8_t*>(
                        buffer.addr);
                    std::memcpy(static_cast<std::uint8_t*>(destination) +
                                    copied,
                                source + within, take);
                    copied += take;
                    if (copied == length) {
                        return copied;
                    }
                }
                segment_base += segment_length;
            }
        }
        return copied;
    }

    // Offset is relative to the concatenation of device-writable segments.
    std::size_t write(std::size_t offset, const void* source,
                      std::size_t length) {
        if (source == nullptr || length == 0) {
            return 0;
        }
        std::size_t copied = 0;
        std::size_t segment_base = 0;
        for (const SgBuffer& buffer : buffers) {
            if (buffer.writable) {
                const std::size_t segment_length =
                    static_cast<std::size_t>(buffer.len);
                const std::size_t cursor = offset + copied;
                if (cursor < segment_base + segment_length) {
                    const std::size_t within =
                        cursor > segment_base ? cursor - segment_base : 0;
                    const std::size_t available = segment_length - within;
                    const std::size_t take = std::min(available, length - copied);
                    auto* destination = reinterpret_cast<std::uint8_t*>(
                        buffer.addr);
                    std::memcpy(destination + within,
                                static_cast<const std::uint8_t*>(source) +
                                    copied,
                                take);
                    copied += take;
                    if (copied == length) {
                        return copied;
                    }
                }
                segment_base += segment_length;
            }
        }
        return copied;
    }
};

struct DevicePopResult {
    DevicePopStatus status = DevicePopStatus::Empty;
    std::optional<DeviceRequest> request;

    explicit operator bool() const noexcept {
        return status == DevicePopStatus::Ok && request.has_value();
    }
};

enum class CompleteStatus {
    Ok,
    UnknownRequest,
    InvalidArgument
};

struct CompleteResult {
    CompleteStatus status = CompleteStatus::UnknownRequest;
    std::uint16_t id = 0;
    std::uint16_t head_index = 0;
    std::uint16_t ring_slots = 0;
    bool interrupt = false;
    RingPosition old_used_position{};
    RingPosition new_used_position{};

    explicit operator bool() const noexcept {
        return status == CompleteStatus::Ok;
    }
};

namespace detail {

struct DeviceInFlight {
    DeviceRequest request;
};

}  // namespace detail

class PackedDevice {
public:
    explicit PackedDevice(const PackedRingView& view)
        : view_(detail::validate_view(view)) {
        reset();
    }

    explicit PackedDevice(PackedRing& ring) : PackedDevice(ring.view()) {}

    PackedDevice(const PackedDevice&) = delete;
    PackedDevice& operator=(const PackedDevice&) = delete;

    void reset() noexcept {
        device_wrap_counter_ = true;
        next_avail_index_ = 0;
        used_wrap_counter_ = true;
        next_used_index_ = 0;
        in_flight_.clear();
        total_completed_slots_ = 0;
        last_pop_status_ = DevicePopStatus::Empty;
    }

    std::uint16_t queue_size() const noexcept {
        return view_.queue_size;
    }

    RingPosition next_available_position() const noexcept {
        return RingPosition{next_avail_index_, device_wrap_counter_};
    }

    RingPosition next_used_position() const noexcept {
        return RingPosition{next_used_index_, used_wrap_counter_};
    }

    std::uint16_t next_avail_index() const noexcept {
        return next_avail_index_;
    }

    bool device_wrap_counter() const noexcept {
        return device_wrap_counter_;
    }

    std::uint16_t next_used_index() const noexcept {
        return next_used_index_;
    }

    bool used_wrap_counter() const noexcept {
        return used_wrap_counter_;
    }

    std::uint64_t total_completed_slots() const noexcept {
        return total_completed_slots_;
    }

    std::size_t in_flight_count() const noexcept {
        return in_flight_.size();
    }

    DevicePopStatus last_pop_status() const noexcept {
        return last_pop_status_;
    }

    VirtqDesc* descriptors() noexcept {
        return view_.descriptors;
    }

    const VirtqDesc* descriptors() const noexcept {
        return view_.descriptors;
    }

    VirtqEventSuppress& driver_event() noexcept {
        return *view_.driver_event;
    }

    const VirtqEventSuppress& driver_event() const noexcept {
        return *view_.driver_event;
    }

    VirtqEventSuppress& device_event() noexcept {
        return *view_.device_event;
    }

    const VirtqEventSuppress& device_event() const noexcept {
        return *view_.device_event;
    }

    // Device Event Suppression is written by the device.
    void enable_notifications() noexcept {
        detail::write_event(device_event(), 0, kRingEventEnable);
    }

    void disable_notifications() noexcept {
        detail::write_event(device_event(), 0, kRingEventDisable);
    }

    void set_notification_event(std::uint16_t descriptor_index,
                                bool wrap_counter) noexcept {
        detail::write_event(
            device_event(),
            static_cast<std::uint16_t>(
                (descriptor_index & kEventOffsetMask) |
                (wrap_counter ? kEventWrapBit : std::uint16_t{0})),
            kRingEventDesc);
    }

    bool should_interrupt(RingPosition old_position,
                          RingPosition new_position) const noexcept {
        return event_should_fire(driver_event(), view_.queue_size, old_position,
                                 new_position);
    }

    bool should_interrupt(RingPosition old_position, RingPosition new_position,
                          std::uint32_t advanced_slots) const noexcept {
        return event_should_fire(driver_event(), view_.queue_size, old_position,
                                 new_position, advanced_slots);
    }

    DevicePopResult pop_available() {
        DevicePopResult result;
        const RingPosition head_position = next_available_position();
        const VirtqDesc head =
            read_descriptor(head_position.index);
        if (!descriptor_is_available(head.flags, head_position.wrap)) {
            last_pop_status_ = DevicePopStatus::Empty;
            result.status = DevicePopStatus::Empty;
            return result;
        }

        DeviceRequest request;
        request.id = head.id;
        request.head_index = head_position.index;
        request.head_wrap = head_position.wrap;

        bool parsed = false;
        if ((head.flags & kDescFIndirect) != 0) {
            if ((head.flags & kDescFNext) != 0) {
                last_pop_status_ = DevicePopStatus::ProtocolError;
                result.status = DevicePopStatus::ProtocolError;
                return result;
            }
            parsed = parse_indirect(head, request);
            if (parsed) {
                request.ring_slots = 1;
            }
        } else {
            parsed = parse_linear(head_position, request);
        }
        if (!parsed) {
            last_pop_status_ = DevicePopStatus::ProtocolError;
            result.status = DevicePopStatus::ProtocolError;
            return result;
        }

        if (in_flight_.find(request.id) != in_flight_.end()) {
            last_pop_status_ = DevicePopStatus::DuplicateId;
            result.status = DevicePopStatus::DuplicateId;
            return result;
        }

        const RingPosition after = detail::advance_position(
            head_position, view_.queue_size,
            static_cast<std::uint32_t>(request.ring_slots));
        next_avail_index_ = after.index;
        device_wrap_counter_ = after.wrap;

        detail::DeviceInFlight stored;
        stored.request = request;
        in_flight_.emplace(request.id, std::move(stored));
        last_pop_status_ = DevicePopStatus::Ok;
        result.status = DevicePopStatus::Ok;
        result.request = std::move(request);
        return result;
    }

    std::optional<DeviceRequest> pop() {
        DevicePopResult result = pop_available();
        return std::move(result.request);
    }

    CompleteResult complete(std::uint16_t id, std::uint32_t written_len) {
        auto request_it = in_flight_.find(id);
        if (request_it == in_flight_.end()) {
            CompleteResult result;
            result.status = CompleteStatus::UnknownRequest;
            result.id = id;
            return result;
        }
        return complete_record(request_it, written_len);
    }

    CompleteResult complete_at(std::uint16_t head_index,
                               std::uint32_t written_len) {
        for (auto request_it = in_flight_.begin();
             request_it != in_flight_.end(); ++request_it) {
            if (request_it->second.request.head_index == head_index) {
                return complete_record(request_it, written_len);
            }
        }
        CompleteResult result;
        result.status = CompleteStatus::UnknownRequest;
        result.head_index = head_index;
        return result;
    }

private:
    VirtqDesc read_descriptor(std::uint16_t index) const noexcept {
        const VirtqDesc& source = descriptors()[index];
        const std::uint16_t flags =
            detail::load_acquire_u16(&source.flags);
        return VirtqDesc{source.addr, source.len, source.id, flags};
    }

    bool parse_linear(RingPosition head_position, DeviceRequest& request) {
        RingPosition position = head_position;
        std::uint16_t slots = 0;
        for (;;) {
            if (slots == view_.queue_size) {
                return false;
            }
            const VirtqDesc desc = read_descriptor(position.index);
            if (!descriptor_is_available(desc.flags, position.wrap)) {
                return false;
            }
            if ((desc.flags & kDescFIndirect) != 0) {
                return false;
            }
            if (!append_buffer(desc, request)) {
                return false;
            }
            ++slots;
            if ((desc.flags & kDescFNext) == 0) {
                break;
            }
            position = detail::advance_position(position, view_.queue_size);
        }
        request.ring_slots = slots;
        return true;
    }

    bool parse_indirect(const VirtqDesc& head, DeviceRequest& request) {
        if (head.len == 0 || (head.len % sizeof(VirtqDesc)) != 0) {
            return false;
        }
        const std::size_t count =
            static_cast<std::size_t>(head.len / sizeof(VirtqDesc));
        const auto* table = reinterpret_cast<const VirtqDesc*>(head.addr);
        if (table == nullptr) {
            return false;
        }

        request.indirect = true;
        request.indirect_addr = head.addr;
        request.indirect_len = head.len;

        for (std::size_t i = 0; i < count; ++i) {
            const VirtqDesc& desc = table[i];
            if ((desc.flags & kDescFIndirect) != 0) {
                return false;
            }
            const bool has_next = (desc.flags & kDescFNext) != 0;
            if (i + 1u == count) {
                if (has_next) {
                    return false;
                }
            } else if (!has_next) {
                return false;
            }
            if (!append_buffer(desc, request)) {
                return false;
            }
        }
        return true;
    }

    bool append_buffer(const VirtqDesc& desc, DeviceRequest& request) const {
        const std::size_t length = static_cast<std::size_t>(desc.len);
        SgBuffer buffer{desc.addr, desc.len,
                        (desc.flags & kDescFWrite) != 0};
        request.buffers.push_back(buffer);
        if (buffer.writable) {
            if (!detail::checked_add(request.writable_bytes, length)) {
                return false;
            }
        } else if (!detail::checked_add(request.readable_bytes, length)) {
            return false;
        }
        return true;
    }

    CompleteResult complete_record(
        std::map<std::uint16_t, detail::DeviceInFlight>::iterator request_it,
        std::uint32_t written_len) {
        CompleteResult result;
        const std::uint16_t id = request_it->first;
        detail::DeviceInFlight& in_flight = request_it->second;
        DeviceRequest& request = in_flight.request;

        if (written_len > request.writable_bytes) {
            result.status = CompleteStatus::InvalidArgument;
            result.id = id;
            result.head_index = request.head_index;
            result.ring_slots = request.ring_slots;
            return result;
        }

        const RingPosition old_used = next_used_position();
        VirtqDesc& head = descriptors()[request.head_index];
        head.id = id;
        head.len = written_len;
        std::atomic_thread_fence(std::memory_order_release);
        detail::store_release_u16(
            &head.flags, make_used_flags(head.flags, request.head_wrap));

        const RingPosition new_used = detail::advance_position(
            old_used, view_.queue_size,
            static_cast<std::uint32_t>(request.ring_slots));
        next_used_index_ = new_used.index;
        used_wrap_counter_ = new_used.wrap;
        total_completed_slots_ += request.ring_slots;

        result.status = CompleteStatus::Ok;
        result.id = id;
        result.head_index = request.head_index;
        result.ring_slots = request.ring_slots;
        result.old_used_position = old_used;
        result.new_used_position = new_used;
        const RingPosition completed_head{
            request.head_index, request.head_wrap};
        const RingPosition completed_end = detail::advance_position(
            completed_head, view_.queue_size,
            static_cast<std::uint32_t>(request.ring_slots));
        result.interrupt = should_interrupt(
            completed_head, completed_end, request.ring_slots);

        in_flight_.erase(request_it);
        return result;
    }

    PackedRingView view_;
    std::uint16_t next_avail_index_ = 0;
    bool device_wrap_counter_ = true;
    std::uint16_t next_used_index_ = 0;
    bool used_wrap_counter_ = true;
    std::uint64_t total_completed_slots_ = 0;
    std::map<std::uint16_t, detail::DeviceInFlight> in_flight_;
    DevicePopStatus last_pop_status_ = DevicePopStatus::Empty;
};

class PackedVirtqueue {
public:
    explicit PackedVirtqueue(std::uint16_t queue_size,
                             DriverConfig config = {})
        : ring_(queue_size), driver_(ring_, config), device_(ring_) {}

    PackedVirtqueue(const PackedVirtqueue&) = delete;
    PackedVirtqueue& operator=(const PackedVirtqueue&) = delete;

    PackedRing& ring() noexcept {
        return ring_;
    }

    const PackedRing& ring() const noexcept {
        return ring_;
    }

    PackedDriver& driver() noexcept {
        return driver_;
    }

    const PackedDriver& driver() const noexcept {
        return driver_;
    }

    PackedDevice& device() noexcept {
        return device_;
    }

    const PackedDevice& device() const noexcept {
        return device_;
    }

    std::uint16_t size() const noexcept {
        return ring_.size();
    }

    SubmitResult submit(std::uint16_t id, const SgBuffer* buffers,
                        std::size_t count) {
        return driver_.submit(id, buffers, count);
    }

    SubmitResult submit(std::uint16_t id,
                        const std::vector<SgBuffer>& buffers) {
        return driver_.submit(id, buffers);
    }

    SubmitResult submit(std::uint16_t id,
                        std::initializer_list<SgBuffer> buffers) {
        return driver_.submit(id, buffers);
    }

    std::optional<DeviceRequest> pop() {
        return device_.pop();
    }

    CompleteResult complete(std::uint16_t id, std::uint32_t written_len) {
        return device_.complete(id, written_len);
    }

    CompleteResult complete_at(std::uint16_t head_index,
                               std::uint32_t written_len) {
        return device_.complete_at(head_index, written_len);
    }

    std::optional<Completion> poll_used() {
        return driver_.poll_used();
    }

    std::vector<Completion> poll_used_all() {
        return driver_.poll_used_all();
    }

    void reset() {
        ring_.reset();
        driver_.reset();
        device_.reset();
    }

private:
    PackedRing ring_;
    PackedDriver driver_;
    PackedDevice device_;
};

}  // namespace packed

// A short namespace alias keeps call sites readable without forcing a
// particular project namespace on users.
namespace virtq = packed;

using PackedDriverQueue = packed::PackedDriver;
using PackedDeviceQueue = packed::PackedDevice;

}  // namespace virtio

#endif  // VIRTIO_PACKED_VIRTQUEUE_HPP
