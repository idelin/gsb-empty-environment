#include "link16/replay_window.hpp"

#include <algorithm>
#include <cstdint>

namespace link16 {

namespace {
constexpr uint32_t kBitsPerWord = 64;
constexpr uint32_t kInvalidIndex = UINT32_MAX;
} // namespace

SlidingReplayWindow::SlidingReplayWindow(uint32_t capacitySlots)
    : capacity_(capacitySlots == 0 ? 1u : capacitySlots),
      wordCount_((capacity_ + kBitsPerWord - 1) / kBitsPerWord),
      bits_(wordCount_, 0),
      initialized_(false),
      highWater_(0),
      floor_(0),
      committedSlots_(0) {}

void SlidingReplayWindow::reset() {
    std::fill(bits_.begin(), bits_.end(), 0);
    initialized_ = false;
    highWater_ = 0;
    floor_ = 0;
    committedSlots_ = 0;
}

bool SlidingReplayWindow::hasHighWater() const {
    return initialized_;
}

uint64_t SlidingReplayWindow::highWater() const {
    return highWater_;
}

uint32_t SlidingReplayWindow::capacity() const {
    return capacity_;
}

uint64_t SlidingReplayWindow::committedSlots() const {
    return committedSlots_;
}

uint32_t SlidingReplayWindow::indexFor(uint64_t linearSlot) const {
    if (!initialized_ || linearSlot < floor_) {
        return kInvalidIndex;
    }
    const uint64_t index = linearSlot - floor_;
    if (index >= capacity_) {
        return kInvalidIndex;
    }
    return static_cast<uint32_t>(index);
}

bool SlidingReplayWindow::bitAt(uint32_t index) const {
    return (bits_[index / kBitsPerWord] >> (index % kBitsPerWord)) & 1ULL;
}

void SlidingReplayWindow::setBit(uint32_t index) {
    bits_[index / kBitsPerWord] |= 1ULL << (index % kBitsPerWord);
}

void SlidingReplayWindow::maskTrailingBits() {
    const uint32_t usedInLastWord = capacity_ % kBitsPerWord;
    if (usedInLastWord != 0) {
        bits_.back() &= (1ULL << usedInLastWord) - 1ULL;
    }
}

void SlidingReplayWindow::shiftBitsDown(uint32_t distance) {
    if (distance == 0) {
        return;
    }
    if (distance >= capacity_) {
        std::fill(bits_.begin(), bits_.end(), 0);
        return;
    }

    const uint32_t wordShift = distance / kBitsPerWord;
    const uint32_t bitShift = distance % kBitsPerWord;
    std::vector<uint64_t> shifted(wordCount_, 0);

    for (uint32_t word = 0; word < wordCount_; ++word) {
        uint64_t value = 0;
        const uint32_t sourceWord = word + wordShift;
        if (sourceWord < wordCount_) {
            value |= bits_[sourceWord] >> bitShift;
            if (bitShift != 0 && sourceWord + 1 < wordCount_) {
                value |= bits_[sourceWord + 1] << (kBitsPerWord - bitShift);
            }
        }
        shifted[word] = value;
    }
    bits_.swap(shifted);
    maskTrailingBits();
}

SlidingReplayWindow::Probe SlidingReplayWindow::probe(uint64_t linearSlot) const {
    if (!initialized_ || linearSlot > highWater_) {
        return Probe::Accept;
    }
    if (highWater_ - linearSlot >= capacity_) {
        return Probe::TooOld;
    }
    const uint32_t index = indexFor(linearSlot);
    if (index == kInvalidIndex) {
        return Probe::TooOld;
    }
    return bitAt(index) ? Probe::Duplicate : Probe::Accept;
}

void SlidingReplayWindow::commit(uint64_t linearSlot) {
    if (!initialized_) {
        initialized_ = true;
        highWater_ = linearSlot;
        floor_ = linearSlot >= capacity_ - 1 ? linearSlot - (capacity_ - 1) : 0;
        std::fill(bits_.begin(), bits_.end(), 0);
        setBit(static_cast<uint32_t>(linearSlot - floor_));
        ++committedSlots_;
        return;
    }

    if (linearSlot > highWater_) {
        const uint64_t newFloor =
            linearSlot >= capacity_ - 1 ? linearSlot - (capacity_ - 1) : 0;
        const uint64_t floorShift = newFloor >= floor_ ? newFloor - floor_ : 0;
        shiftBitsDown(static_cast<uint32_t>(floorShift));
        floor_ = newFloor;
        highWater_ = linearSlot;
        setBit(static_cast<uint32_t>(linearSlot - floor_));
        ++committedSlots_;
        return;
    }

    const uint32_t index = indexFor(linearSlot);
    if (index != kInvalidIndex && !bitAt(index)) {
        setBit(index);
        ++committedSlots_;
    }
}

bool SlidingReplayWindow::contains(uint64_t linearSlot) const {
    const uint32_t index = indexFor(linearSlot);
    return index != kInvalidIndex && bitAt(index);
}

} // namespace link16
