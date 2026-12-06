#ifndef B6700_ARBITER_STACK_HPP
#define B6700_ARBITER_STACK_HPP

#include "types.hpp"

#include <array>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace b6700 {

// The 32 lexical display registers D0..D31. Each loaded slot holds the word
// address of the MSCW (frame base) of the most recent activation at that
// lexical level. Slots are saved/restored across recursive re-entry so the
// display file tracks the static nesting environment.
class DisplayFile {
public:
  void set(uint8_t level, uint32_t mscwAddress) {
    if (level >= kDisplayCount) return;
    addresses_[level] = mscwAddress;
    valid_[level] = true;
  }

  void clear(uint8_t level) {
    if (level >= kDisplayCount) return;
    valid_[level] = false;
    addresses_[level] = 0;
  }

  bool valid(uint8_t level) const noexcept {
    return level < kDisplayCount && valid_[level];
  }

  uint32_t at(uint8_t level) const noexcept {
    return valid(level) ? addresses_[level] : 0;
  }

  struct Snapshot {
    std::array<uint32_t, kDisplayCount> addresses{};
    std::array<bool, kDisplayCount> valid{};
    bool operator==(const Snapshot& other) const noexcept {
      return addresses == other.addresses && valid == other.valid;
    }
  };

  Snapshot snapshot() const {
    Snapshot result;
    result.addresses = addresses_;
    result.valid = valid_;
    return result;
  }

  void restore(const Snapshot& snapshot) {
    addresses_ = snapshot.addresses;
    valid_ = snapshot.valid;
  }

  uint64_t fingerprint() const noexcept {
    uint64_t hash = 0xd1b54a32d192ed03ULL;
    for (unsigned i = 0; i < kDisplayCount; ++i) {
      hash ^= addresses_[i] + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
      hash ^= valid_[i] ? 0x9e3779b97f4a7c15ULL : 0;
    }
    return hash;
  }

private:
  std::array<uint32_t, kDisplayCount> addresses_{};
  std::array<bool, kDisplayCount> valid_{};
};

// One mark-stack frame marker record. The MSCW word itself lives in memory at
// mscwAddress with tag 3 / subtype MSCW; this registry record is the trusted
// kernel-side view used to validate chain walks and containment.
struct FrameMarker {
  uint32_t mscwAddress = 0;
  uint8_t level = 0;
  uint32_t link = kNoLink;       // predecessor (caller) MSCW address
  uint32_t extent = 0;           // frame size in words (MSCW + body)
  uint32_t savedDisplay = 0;     // previous D[level] value
  bool savedDisplayValid = false;
  bool active = false;
  bool persistent = false;        // e.g. D[1] global/dictionary environment

  bool operator==(const FrameMarker& other) const noexcept {
    return mscwAddress == other.mscwAddress && level == other.level
           && link == other.link && extent == other.extent
           && savedDisplay == other.savedDisplay
           && savedDisplayValid == other.savedDisplayValid
           && active == other.active && persistent == other.persistent;
  }
};

// Model of the B6700 mark stack: a contiguous region growing toward higher
// word addresses, with an MSCW at the base of every activation frame and a
// dynamic history chain through the MSCW link fields. Frame release contracts
// the stack top back to the marker, exactly as hardware stack cut-back does.
class MarkStack {
public:
  MarkStack(uint32_t base, uint32_t words)
      : base_(base), capacity_(words), top_(base), head_(kNoLink) {}

  uint32_t base() const noexcept { return base_; }
  uint32_t capacity() const noexcept { return capacity_; }
  uint32_t top() const noexcept { return top_; }
  uint32_t head() const noexcept { return head_; }
  void setHead(uint32_t head) noexcept { head_ = head; }

  bool inRegion(uint32_t address) const noexcept {
    return address >= base_ && address < static_cast<uint64_t>(base_) + capacity_;
  }

  bool hasRoom(uint32_t words) const noexcept {
    return static_cast<uint64_t>(top_) - base_ + words <= capacity_;
  }

  // Allocates a frame of `extent` words at the current top and registers its
  // MSCW. The caller (TagArbiter) writes the actual MSCW tagged word.
  uint32_t allocate(uint8_t level, uint32_t link, uint32_t extent,
                    uint32_t savedDisplay, bool savedDisplayValid,
                    bool persistent) {
    const uint32_t mscwAddress = top_;
    top_ += extent;
    FrameMarker marker;
    marker.mscwAddress = mscwAddress;
    marker.level = level;
    marker.link = link;
    marker.extent = extent;
    marker.savedDisplay = savedDisplay;
    marker.savedDisplayValid = savedDisplayValid;
    marker.active = true;
    marker.persistent = persistent;
    const std::size_t index = markers_.size();
    markers_.push_back(marker);
    byAddress_[mscwAddress] = index;
    head_ = mscwAddress;
    return mscwAddress;
  }

  const std::vector<FrameMarker>& markers() const noexcept { return markers_; }

  const FrameMarker* markerAt(uint32_t mscwAddress) const {
    const auto found = byAddress_.find(mscwAddress);
    if (found == byAddress_.end()) return nullptr;
    return &markers_[found->second];
  }

  // Returns the active frame whose [mscwAddress, mscwAddress+extent) interval
  // contains `address`. Inactive (extracted) frames never match, which closes
  // the dangling-frame / stale-SIRW escape path.
  const FrameMarker* activeFrameContaining(uint32_t address) const {
    for (const FrameMarker& marker : markers_) {
      if (!marker.active) continue;
      if (address >= marker.mscwAddress
          && address < static_cast<uint64_t>(marker.mscwAddress) + marker.extent) {
        return &marker;
      }
    }
    return nullptr;
  }

  // Walks the dynamic MSCW history chain from the current head. A marker is
  // visible iff it is reachable on this chain (persistent roots are the tail).
  bool isOnChain(uint32_t mscwAddress) const {
    uint32_t current = head_;
    std::size_t guard = 0;
    while (current != kNoLink) {
      if (current == mscwAddress) return true;
      const FrameMarker* marker = markerAt(current);
      if (marker == nullptr || !marker->active) return false;
      current = marker->link;
      if (++guard > markers_.size() + 1) return false; // cycle guard
    }
    return false;
  }

  // Marks the head frame extracted and contracts the stack top to its MSCW.
  void releaseHead() {
    const FrameMarker* marker = markerAt(head_);
    if (marker == nullptr) return;
    const uint32_t mscwAddress = marker->mscwAddress;
    markers_[byAddress_.at(mscwAddress)].active = false;
    top_ = mscwAddress;
  }

  struct Snapshot {
    uint32_t top = 0;
    uint32_t head = kNoLink;
    std::vector<FrameMarker> markers;
    bool operator==(const Snapshot& other) const noexcept {
      return top == other.top && head == other.head && markers == other.markers;
    }
  };

  Snapshot snapshot() const { return Snapshot{top_, head_, markers_}; }

  void restore(const Snapshot& snapshot) {
    top_ = snapshot.top;
    head_ = snapshot.head;
    markers_ = snapshot.markers;
    byAddress_.clear();
    for (std::size_t i = 0; i < markers_.size(); ++i) {
      byAddress_[markers_[i].mscwAddress] = i;
    }
  }

  uint64_t fingerprint() const noexcept {
    uint64_t hash = 0xc2b2ae3d27d4eb4fULL;
    hash ^= top_ + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
    hash ^= head_ + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
    for (const FrameMarker& marker : markers_) {
      hash ^= marker.mscwAddress * 0x9e3779b97f4a7c15ULL
              + static_cast<uint64_t>(marker.level) * 0xbf58476d1ce4e5b9ULL
              + marker.link * 0x94d049bb133111ebULL
              + (marker.active ? 0x1ULL : 0x2ULL) + (hash << 6) + (hash >> 2);
    }
    return hash;
  }

private:
  uint32_t base_;
  uint32_t capacity_;
  uint32_t top_;
  uint32_t head_;
  std::vector<FrameMarker> markers_;
  std::unordered_map<uint32_t, std::size_t> byAddress_;
};

} // namespace b6700
#endif
