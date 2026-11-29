#ifndef BW_MAPPING_TABLE_HPP
#define BW_MAPPING_TABLE_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>

namespace bw {

using Pid = std::uint64_t;
inline constexpr Pid kInvalidPid = std::numeric_limits<Pid>::max();

// A fixed-capacity lock-free logical-PID -> physical-node table.
//
// Slots are individually atomic.  Publishing a replacement node is a CAS on
// one slot; no global lock is involved.
template <class NodeT>
class MappingTable {
public:
    explicit MappingTable(std::size_t capacity)
        : capacity_(capacity),
          slots_(std::make_unique<std::atomic<NodeT*>[]>(capacity_)) {
        for (std::size_t index = 0; index < capacity_; ++index) {
            slots_[index].store(nullptr, std::memory_order_relaxed);
        }
    }

    MappingTable(const MappingTable&) = delete;
    MappingTable& operator=(const MappingTable&) = delete;

    [[nodiscard]] NodeT* load(Pid pid) const noexcept {
        if (pid >= capacity_) {
            return nullptr;
        }
        return slots_[pid].load(std::memory_order_acquire);
    }

    [[nodiscard]] bool compare_exchange(Pid pid, NodeT* expected,
                                        NodeT* desired) noexcept {
        if (pid >= capacity_) {
            return false;
        }
        return slots_[pid].compare_exchange_strong(
            expected, desired, std::memory_order_acq_rel,
            std::memory_order_acquire);
    }

    [[nodiscard]] bool install(Pid pid, NodeT* node) noexcept {
        return compare_exchange(pid, nullptr, node);
    }

    [[nodiscard]] bool clear(Pid pid, NodeT* expected) noexcept {
        return compare_exchange(pid, expected, nullptr);
    }

    [[nodiscard]] Pid allocate_pid() noexcept {
        const Pid pid = next_pid_.fetch_add(1, std::memory_order_relaxed);
        return pid < capacity_ ? pid : kInvalidPid;
    }

    [[nodiscard]] std::size_t capacity() const noexcept {
        return capacity_;
    }

    [[nodiscard]] std::size_t occupied() const noexcept {
        std::size_t count = 0;
        for (std::size_t index = 0; index < capacity_; ++index) {
            if (slots_[index].load(std::memory_order_acquire) != nullptr) {
                ++count;
            }
        }
        return count;
    }

    template <class Function>
    void for_each(Function&& function) const {
        for (std::size_t index = 0; index < capacity_; ++index) {
            NodeT* node = slots_[index].load(std::memory_order_acquire);
            if (node != nullptr) {
                function(static_cast<Pid>(index), node);
            }
        }
    }

private:
    std::size_t capacity_;
    std::unique_ptr<std::atomic<NodeT*>[]> slots_;
    std::atomic<Pid> next_pid_{0};
};

}  // namespace bw

#endif  // BW_MAPPING_TABLE_HPP
