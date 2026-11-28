#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <stdexcept>

namespace vagg {

/// Thrown whenever an allocation would exceed the configured hard byte limit.
class MemoryLimitExceeded : public std::runtime_error {
 public:
  explicit MemoryLimitExceeded(size_t requested, size_t limit, size_t used);

  size_t requested() const noexcept { return requested_; }
  size_t limit() const noexcept { return limit_; }
  size_t used() const noexcept { return used_; }
  size_t requestedBytes() const noexcept { return requested_; }
  size_t limitBytes() const noexcept { return limit_; }
  size_t usedBytes() const noexcept { return used_; }

 private:
  size_t requested_;
  size_t limit_;
  size_t used_;
};

/// A single-threaded, byte-accounted arena used by the aggregation engine.
///
/// The pool never lets the logical number of live bytes exceed `limit()`.
/// Every allocation is checked before the underlying allocation is attempted,
/// so a failed allocation leaves both the pool and its accounting untouched.
class MemoryPool {
 public:
  explicit MemoryPool(size_t hard_limit_bytes);

  MemoryPool(const MemoryPool&) = delete;
  MemoryPool& operator=(const MemoryPool&) = delete;
  MemoryPool(MemoryPool&&) = delete;
  MemoryPool& operator=(MemoryPool&&) = delete;
  ~MemoryPool() = default;

  /// Allocates `bytes` with the requested alignment.
  /// @throws MemoryLimitExceeded if the hard limit would be exceeded.
  void* allocate(size_t bytes, size_t alignment = alignof(std::max_align_t));

  void deallocate(void* ptr, size_t bytes, size_t alignment = alignof(std::max_align_t)) noexcept;

  bool canAllocate(size_t bytes) const noexcept {
    return bytes <= limit_ && used_ <= limit_ - bytes;
  }

  size_t used() const noexcept { return used_; }
  size_t peak() const noexcept { return peak_; }
  size_t limit() const noexcept { return limit_; }
  size_t remaining() const noexcept { return limit_ - used_; }

  size_t currentUsage() const noexcept { return used_; }
  size_t peakUsage() const noexcept { return peak_; }
  size_t hardLimit() const noexcept { return limit_; }
  size_t available() const noexcept { return remaining(); }

  /// Resets the high-water mark; useful when an external harness measures
  /// several independent phases.
  void resetPeak() noexcept { peak_ = used_; }

 private:
  size_t limit_;
  size_t used_ = 0;
  size_t peak_ = 0;
};

/// STL allocator adapter backed by a MemoryPool.
template <typename T>
class PoolAllocator {
 public:
  using value_type = T;
  using pointer = T*;
  using const_pointer = const T*;
  using size_type = std::size_t;
  using difference_type = std::ptrdiff_t;
  using propagate_on_container_move_assignment = std::true_type;
  using is_always_equal = std::false_type;

  explicit PoolAllocator(MemoryPool* pool) noexcept : pool_(pool) {}

  template <typename U>
  PoolAllocator(const PoolAllocator<U>& other) noexcept : pool_(other.pool()) {}

  T* allocate(std::size_t n) {
    if (n == 0) {
      return nullptr;
    }
    if (n > (std::numeric_limits<std::size_t>::max)() / sizeof(T)) {
      throw std::bad_array_new_length();
    }
    return static_cast<T*>(pool_->allocate(n * sizeof(T), alignof(T)));
  }

  void deallocate(T* ptr, std::size_t n) noexcept {
    pool_->deallocate(ptr, n * sizeof(T), alignof(T));
  }

  MemoryPool* pool() const noexcept { return pool_; }

  template <typename U>
  bool operator==(const PoolAllocator<U>& other) const noexcept {
    return pool_ == other.pool();
  }

  template <typename U>
  bool operator!=(const PoolAllocator<U>& other) const noexcept {
    return !(*this == other);
  }

 private:
  MemoryPool* pool_;
};

}  // namespace vagg
