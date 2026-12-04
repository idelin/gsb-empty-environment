#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace leanstore {

using PageId = std::uint64_t;

inline constexpr PageId kInvalidPageId = ~PageId{0};
inline constexpr std::size_t kPageSize = 4096;
inline constexpr std::uint64_t kPidTagBit = std::uint64_t{1} << 63;
inline constexpr std::uint64_t kAddressMask = ~kPidTagBit;

class PageFrame;

// A 64-bit parent slot.
//
// Bit 63 == 0: the payload is the raw address of a resident PageFrame.
// Bit 63 == 1: the lower 63 bits are a logical simulated-disk PageId.
class TaggedPointer {
  std::uint64_t bits_;

public:
  explicit constexpr TaggedPointer(std::uint64_t bits = 0) noexcept : bits_(bits) {}

  static TaggedPointer fromPid(PageId pid) noexcept {
    return TaggedPointer{kPidTagBit | (pid & kAddressMask)};
  }

  static TaggedPointer fromFrame(const PageFrame* frame) noexcept {
    return TaggedPointer{static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(frame))};
  }

  constexpr std::uint64_t bits() const noexcept { return bits_; }
  constexpr bool isPid() const noexcept { return (bits_ & kPidTagBit) != 0; }
  constexpr bool isSwizzled() const noexcept { return !isPid(); }
  constexpr PageId pid() const noexcept { return bits_ & kAddressMask; }

  PageFrame* frame() const noexcept {
    return reinterpret_cast<PageFrame*>(static_cast<std::uintptr_t>(bits_));
  }

  const PageFrame* constFrame() const noexcept {
    return reinterpret_cast<const PageFrame*>(static_cast<std::uintptr_t>(bits_));
  }
};

// Atomic storage for one tagged parent-child slot.
class SwizzleSlot {
  std::atomic<std::uint64_t> bits_;

public:
  SwizzleSlot() noexcept
      : bits_(TaggedPointer::fromPid(kInvalidPageId).bits()) {}

  explicit SwizzleSlot(PageId pid) noexcept
      : bits_(TaggedPointer::fromPid(pid).bits()) {}

  SwizzleSlot(const SwizzleSlot&) = delete;
  SwizzleSlot& operator=(const SwizzleSlot&) = delete;

  std::uint64_t load(
      std::memory_order order = std::memory_order_acquire) const noexcept {
    return bits_.load(order);
  }

  void store(std::uint64_t bits,
             std::memory_order order = std::memory_order_release) noexcept {
    bits_.store(bits, order);
  }

  TaggedPointer tagged() const noexcept { return TaggedPointer{load()}; }

  void storePid(PageId pid) noexcept {
    store(TaggedPointer::fromPid(pid).bits());
  }

  bool compareExchange(std::uint64_t& expected, std::uint64_t desired,
                       std::memory_order success = std::memory_order_acq_rel,
                       std::memory_order failure = std::memory_order_acquire) noexcept {
    return bits_.compare_exchange_strong(expected, desired, success, failure);
  }

  bool swizzlePidToFrame(PageId pid, const PageFrame& frame) noexcept {
    std::uint64_t expected = TaggedPointer::fromPid(pid).bits();
    const std::uint64_t desired = TaggedPointer::fromFrame(&frame).bits();
    return compareExchange(expected, desired);
  }

  bool unswizzleFrameToPid(const PageFrame& frame, PageId pid) noexcept {
    std::uint64_t expected = TaggedPointer::fromFrame(&frame).bits();
    const std::uint64_t desired = TaggedPointer::fromPid(pid).bits();
    return compareExchange(expected, desired);
  }
};

}  // namespace leanstore
