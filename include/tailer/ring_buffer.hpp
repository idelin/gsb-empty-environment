#pragma once

#include <cstddef>
#include <utility>
#include <vector>

namespace tailer {

/// Fixed-capacity FIFO circular ring buffer (memory tier).
/// Push fails (returns false) when full instead of dropping data: the caller
/// applies backpressure, which is required for a zero-loss tailer.
template <typename T>
class RingBuffer {
public:
    explicit RingBuffer(std::size_t capacity)
        : capacity_(capacity == 0U ? 1U : capacity), slots_(capacity_) {}

    bool push(const T& value) {
        if (size_ == capacity_) return false;
        slots_[writePos_] = value;
        advanceWrite();
        return true;
    }

    bool push(T&& value) {
        if (size_ == capacity_) return false;
        slots_[writePos_] = std::move(value);
        advanceWrite();
        return true;
    }

    bool pop(T& out) {
        if (empty()) return false;
        out = std::move(slots_[readPos_]);
        slots_[readPos_] = T{};
        readPos_ = (readPos_ + 1U) % capacity_;
        --size_;
        return true;
    }

    const T& front() const { return slots_[readPos_]; }
    T& front() { return slots_[readPos_]; }

    /// Access from the oldest element (index 0) to newest.
    const T& at(std::size_t index) const {
        return slots_[(readPos_ + index) % capacity_];
    }

    std::size_t size() const { return size_; }
    std::size_t capacity() const { return capacity_; }
    bool empty() const { return size_ == 0U; }
    bool full() const { return size_ == capacity_; }

    void clear() {
        for (auto& slot : slots_) slot = T{};
        readPos_ = 0;
        writePos_ = 0;
        size_ = 0;
    }

private:
    void advanceWrite() {
        writePos_ = (writePos_ + 1U) % capacity_;
        ++size_;
    }

    std::size_t capacity_;
    std::vector<T> slots_;
    std::size_t readPos_ = 0;
    std::size_t writePos_ = 0;
    std::size_t size_ = 0;
};

}  // namespace tailer
