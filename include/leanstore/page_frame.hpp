#pragma once

#include "leanstore/types.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <list>
#include <mutex>
#include <utility>

namespace leanstore {

enum class PageState : std::uint8_t { HOT = 0, COOL = 1, EVICTED = 2 };

inline const char* pageStateName(PageState state) noexcept {
  switch (state) {
    case PageState::HOT:
      return "HOT";
    case PageState::COOL:
      return "COOL";
    case PageState::EVICTED:
      return "EVICTED";
  }
  return "UNKNOWN";
}

// Per-page exclusive version lock. The mutex protects in-page mutation; the
// monotonic version is published when a dirty handle is released.
class PageVersionLock {
  std::mutex mutex_;
  std::atomic<std::uint64_t> version_{0};

public:
  std::mutex& mutex() noexcept { return mutex_; }

  std::uint64_t version() const noexcept {
    return version_.load(std::memory_order_acquire);
  }

  void bumpVersion() noexcept {
    version_.fetch_add(1, std::memory_order_acq_rel);
  }
};

class PageFrame;
using CoolingQueue = std::list<PageFrame*>;

struct PageFrame {
  alignas(64) std::array<std::byte, kPageSize> data{};

  PageId pid = kInvalidPageId;
  std::atomic<PageState> state{PageState::EVICTED};
  std::atomic<int> pin_count{0};
  std::atomic<std::uint32_t> swizzled_children{0};
  std::atomic<bool> in_cooling{false};

  bool dirty = false;
  PageVersionLock version_lock;

  // Reverse reference to the atomic slot in the parent node (or pool root).
  SwizzleSlot* parent_slot = nullptr;
  PageFrame* parent_frame = nullptr;
  CoolingQueue::iterator cooling_iterator{};

  std::uint64_t access_count = 0;

  PageFrame() = default;
  ~PageFrame() = default;
  PageFrame(const PageFrame&) = delete;
  PageFrame& operator=(const PageFrame&) = delete;
  PageFrame(PageFrame&&) = delete;
  PageFrame& operator=(PageFrame&&) = delete;

  bool isHot() const noexcept {
    return state.load(std::memory_order_acquire) == PageState::HOT;
  }

  bool isCool() const noexcept {
    return state.load(std::memory_order_acquire) == PageState::COOL;
  }

  bool isEvicted() const noexcept {
    return state.load(std::memory_order_acquire) == PageState::EVICTED;
  }
};

// RAII access to a frame. The page mutex is held for the handle lifetime and
// the frame pin count is owned by this handle.
class PageHandle {
  PageFrame* frame_;
  std::unique_lock<std::mutex> lock_;

public:
  PageHandle(PageFrame& frame, std::unique_lock<std::mutex> lock) noexcept
      : frame_(&frame), lock_(std::move(lock)) {}

  ~PageHandle() { reset(); }

  PageHandle(PageHandle&& other) noexcept
      : frame_(other.frame_), lock_(std::move(other.lock_)) {
    other.frame_ = nullptr;
  }

  PageHandle& operator=(PageHandle&& other) noexcept {
    if (this != &other) {
      reset();
      frame_ = other.frame_;
      lock_ = std::move(other.lock_);
      other.frame_ = nullptr;
    }
    return *this;
  }

  PageHandle(const PageHandle&) = delete;
  PageHandle& operator=(const PageHandle&) = delete;

  void reset() noexcept {
    if (frame_ != nullptr) {
      if (frame_->dirty) {
        frame_->version_lock.bumpVersion();
      }
      frame_->pin_count.fetch_sub(1, std::memory_order_acq_rel);
      frame_ = nullptr;
    }
    if (lock_.owns_lock()) {
      lock_.unlock();
    }
  }

  PageFrame* get() const noexcept { return frame_; }
  PageFrame& frame() const noexcept { return *frame_; }
  PageFrame& operator*() const noexcept { return *frame_; }
  PageFrame* operator->() const noexcept { return frame_; }
  bool locked() const noexcept { return lock_.owns_lock(); }

  void markDirty() noexcept {
    if (frame_ != nullptr) {
      frame_->dirty = true;
    }
  }

  bool dirty() const noexcept { return frame_ != nullptr && frame_->dirty; }
  std::uint64_t version() const noexcept {
    return frame_ == nullptr ? 0 : frame_->version_lock.version();
  }
};

}  // namespace leanstore
