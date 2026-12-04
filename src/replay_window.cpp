#include "ldacs/replay_window.hpp"

namespace ldacs {

SlidingWindow::SlidingWindow(uint64_t widthBits)
    : widthBits_(widthBits == 0 ? 64 : widthBits) {}

void SlidingWindow::reset() {
    highest_ = 0;
    bitmap_ = 0;
    accepted_ = 0;
    initialized_ = false;
}

ReplayDecision SlidingWindow::check(uint64_t sequence) {
    if (!initialized_) {
        highest_ = sequence;
        bitmap_ = 1ULL; // bit 0 marks `highest_` as seen
        initialized_ = true;
        ++accepted_;
        return ReplayDecision::Fresh;
    }

    if (sequence > highest_) {
        uint64_t shift = sequence - highest_;
        if (shift >= widthBits_) {
            bitmap_ = 0;
        } else {
            bitmap_ <<= shift;
        }
        bitmap_ |= 1ULL;
        highest_ = sequence;
        ++accepted_;
        return ReplayDecision::Fresh;
    }

    uint64_t distance = highest_ - sequence;
    if (distance >= widthBits_) {
        return ReplayDecision::TooOld;
    }

    uint64_t bit = 1ULL << distance;
    if ((bitmap_ & bit) != 0) {
        return ReplayDecision::Duplicate;
    }
    bitmap_ |= bit;
    ++accepted_;
    return ReplayDecision::Fresh;
}

AntiReplayTracker::AntiReplayTracker(uint64_t windowBits) : windowBits_(windowBits) {}

ReplayDecision AntiReplayTracker::checkAndRecord(uint32_t icao, uint16_t gsId,
                                                uint8_t channelId,
                                                Direction direction,
                                                ChannelClass channelClass,
                                                uint64_t sequence) {
    ContextKey key{icao, gsId, channelId,
                   static_cast<uint8_t>(direction),
                   static_cast<uint8_t>(channelClass)};
    auto it = windows_.find(key);
    if (it == windows_.end()) {
        it = windows_.emplace(key, SlidingWindow(windowBits_)).first;
    }
    return it->second.check(sequence);
}

void AntiReplayTracker::reset() {
    windows_.clear();
}

} // namespace ldacs
