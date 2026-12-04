#pragma once

#include <atomic>
#include <cstdint>
#include <limits>
#include <vector>

namespace disruptor {

inline constexpr std::int64_t kInitialCursorValue = -1;
inline constexpr std::size_t kCacheLineSize = 64;

// Cache-line aligned atomic sequence counter. The whole object occupies its
// own cache line so that producers/consumers updating distinct Sequence
// instances never invalidate each other's lines (false sharing avoidance).
class alignas(kCacheLineSize) Sequence {
public:
  explicit Sequence(std::int64_t initialValue = kInitialCursorValue) noexcept
      : value_(initialValue) {}

  Sequence(const Sequence&) = delete;
  Sequence& operator=(const Sequence&) = delete;

  std::int64_t Get() const noexcept {
    return value_.load(std::memory_order_acquire);
  }

  void Set(std::int64_t value) noexcept {
    value_.store(value, std::memory_order_release);
  }

  bool CompareAndSet(std::int64_t expected, std::int64_t desired) noexcept {
    return value_.compare_exchange_strong(expected, desired,
                                          std::memory_order_acq_rel,
                                          std::memory_order_acquire);
  }

  std::int64_t IncrementAndGet() noexcept {
    return value_.fetch_add(1, std::memory_order_acq_rel) + 1;
  }

  std::int64_t AddAndGet(std::int64_t delta) noexcept {
    return value_.fetch_add(delta, std::memory_order_acq_rel) + delta;
  }

private:
  std::atomic<std::int64_t> value_;
  [[maybe_unused]] char padding_[kCacheLineSize -
                                 sizeof(std::atomic<std::int64_t>)]{};
};

static_assert(sizeof(Sequence) == kCacheLineSize,
              "Sequence must occupy exactly one cache line");

inline std::int64_t MinSequenceOf(
    const std::vector<Sequence*>& sequences,
    std::int64_t minimum = std::numeric_limits<std::int64_t>::max()) noexcept {
  for (const Sequence* sequence : sequences) {
    const std::int64_t value = sequence->Get();
    if (value < minimum) {
      minimum = value;
    }
  }
  return minimum;
}

} // namespace disruptor
