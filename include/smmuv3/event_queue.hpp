#ifndef SMMUV3_EVENT_QUEUE_HPP
#define SMMUV3_EVENT_QUEUE_HPP

#include "smmuv3/memory.hpp"
#include "smmuv3/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>

namespace smmuv3 {

inline void encode_event(const Event& event, std::uint8_t raw[kEventBytes]) noexcept {
    for (std::size_t i = 0; i < kEventBytes; ++i) {
        raw[i] = 0U;
    }
    std::uint64_t word0 = static_cast<std::uint64_t>(event.type);
    word0 |= static_cast<std::uint64_t>(event.reason) << 8U;
    word0 |= static_cast<std::uint64_t>(event.stream_id) << 16U;
    word0 |= static_cast<std::uint64_t>(event.ssid) << 32U;
    if (event.ssid_valid) {
        word0 |= static_cast<std::uint64_t>(1) << 48U;
    }
    std::uint64_t word2 = static_cast<std::uint64_t>(event.vmid);
    word2 |= static_cast<std::uint64_t>(event.cls) << 16U;
    if (event.s2) {
        word2 |= static_cast<std::uint64_t>(1) << 18U;
    }
    if (event.ipa_valid) {
        word2 |= static_cast<std::uint64_t>(1) << 19U;
    }
    detail::store_le64(raw, word0);
    detail::store_le64(raw + 8U, event.addr);
    detail::store_le64(raw + 16U, word2);
    detail::store_le64(raw + 24U, event.va);
}

[[nodiscard]] inline Event decode_event(const std::uint8_t raw[kEventBytes]) noexcept {
    const std::uint64_t word0 = detail::load_le64(raw);
    const std::uint64_t word1 = detail::load_le64(raw + 8U);
    const std::uint64_t word2 = detail::load_le64(raw + 16U);
    const std::uint64_t word3 = detail::load_le64(raw + 24U);
    Event event{};
    event.type = static_cast<EventType>(word0 & 0xFFU);
    event.reason = static_cast<EventReason>((word0 >> 8U) & 0xFFU);
    event.stream_id = static_cast<std::uint16_t>((word0 >> 16U) & 0xFFFFU);
    event.ssid = static_cast<std::uint16_t>((word0 >> 32U) & 0xFFFFU);
    event.ssid_valid = ((word0 >> 48U) & 1U) != 0U;
    event.addr = word1;
    event.vmid = static_cast<std::uint16_t>(word2 & 0xFFFFU);
    event.cls = static_cast<FaultClass>((word2 >> 16U) & 0x3U);
    event.s2 = ((word2 >> 18U) & 1U) != 0U;
    event.ipa_valid = ((word2 >> 19U) & 1U) != 0U;
    event.va = word3;
    return event;
}

class EventQueue {
public:
    EventQueue() = default;

    EventQueue(Memory& memory, std::uint64_t base, std::uint32_t entries)
        : memory_(&memory), base_(base), entries_(entries),
          using_memory_(entries != 0U && is_power_of_two(entries) &&
                        (base & 31U) == 0U) {}

    [[nodiscard]] bool push(const Event& event) {
        if (!using_memory_) {
            internal_.push_back(event);
            return true;
        }
        if (count_ == entries_) {
            overflowed_ = true;
            return false;
        }
        std::array<std::uint8_t, kEventBytes> raw{};
        encode_event(event, raw.data());
        const std::uint64_t address =
            base_ + static_cast<std::uint64_t>(write_index_) * kEventBytes;
        if (!memory_->write(address, raw.data(), raw.size())) {
            overflowed_ = true;
            return false;
        }
        write_index_ = (write_index_ + 1U) & (entries_ - 1U);
        if (write_index_ == 0U) {
            write_wrap_ = !write_wrap_;
        }
        ++count_;
        return true;
    }

    [[nodiscard]] bool pop(Event& event) {
        if (!using_memory_) {
            if (internal_.empty()) {
                return false;
            }
            event = internal_.front();
            internal_.pop_front();
            return true;
        }
        if (count_ == 0U) {
            return false;
        }
        std::array<std::uint8_t, kEventBytes> raw{};
        const std::uint64_t address =
            base_ + static_cast<std::uint64_t>(read_index_) * kEventBytes;
        if (!memory_->read(address, raw.data(), raw.size())) {
            return false;
        }
        event = decode_event(raw.data());
        read_index_ = (read_index_ + 1U) & (entries_ - 1U);
        if (read_index_ == 0U) {
            read_wrap_ = !read_wrap_;
        }
        --count_;
        return true;
    }

    [[nodiscard]] bool empty() const noexcept {
        return using_memory_ ? count_ == 0U : internal_.empty();
    }

    [[nodiscard]] std::size_t size() const noexcept {
        return using_memory_ ? static_cast<std::size_t>(count_) : internal_.size();
    }

    [[nodiscard]] bool overflowed() const noexcept { return overflowed_; }

    void clear() noexcept {
        internal_.clear();
        write_index_ = 0U;
        read_index_ = 0U;
        write_wrap_ = false;
        read_wrap_ = false;
        count_ = 0U;
        overflowed_ = false;
    }

    [[nodiscard]] bool uses_memory() const noexcept { return using_memory_; }

    [[nodiscard]] std::uint32_t write_index() const noexcept { return write_index_; }
    [[nodiscard]] std::uint32_t read_index() const noexcept { return read_index_; }
    [[nodiscard]] bool write_wrap() const noexcept { return write_wrap_; }
    [[nodiscard]] bool read_wrap() const noexcept { return read_wrap_; }

private:
    [[nodiscard]] static bool is_power_of_two(std::uint32_t value) noexcept {
        return value != 0U && (value & (value - 1U)) == 0U;
    }

    Memory* memory_{nullptr};
    std::uint64_t base_{0};
    std::uint32_t entries_{0};
    bool using_memory_{false};
    std::uint32_t write_index_{0};
    std::uint32_t read_index_{0};
    bool write_wrap_{false};
    bool read_wrap_{false};
    std::uint32_t count_{0};
    bool overflowed_{false};
    std::deque<Event> internal_{};
};

} // namespace smmuv3

#endif // SMMUV3_EVENT_QUEUE_HPP
