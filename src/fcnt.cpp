#include "lorawan11/fcnt.hpp"

#include <algorithm>
#include <cstdlib>
#include <limits>

namespace lorawan11 {

uint32_t recoverFcnt32(uint16_t truncatedFcnt, uint32_t lastFullFcnt) {
    uint32_t restored = (lastFullFcnt & 0xFFFF0000u) |
                        static_cast<uint32_t>(truncatedFcnt);
    if (restored < lastFullFcnt) {
        // The low counter wrapped past 0xFFFF: advance one full epoch.
        restored += 0x00010000u;
    }
    return restored;
}

ReplayWindow::ReplayWindow(std::size_t windowSize)
    : window_(windowSize == 0 ? 32 : (windowSize > 64 ? 64 : windowSize)) {}

void ReplayWindow::reset(uint32_t initialHigh) {
    bits_ = 0;
    high_ = initialHigh;
    initialized_ = false;
}

uint64_t ReplayWindow::mask() const {
    if (window_ >= 64) {
        return ~uint64_t{0};
    }
    return (uint64_t{1} << window_) - 1u;
}

uint32_t ReplayWindow::restoreTruncated(uint16_t truncated) const {
    // Candidate low-16 value in the epoch of the high-water mark.
    const int64_t high = static_cast<int64_t>(high_);
    const int64_t epochBase = static_cast<int64_t>(high_ & 0xFFFF0000u);
    const int64_t c0 = epochBase + static_cast<int64_t>(truncated);
    const int64_t epoch = 0x10000;

    // Consider the three adjacent 32-bit candidates sharing the transmitted
    // low 16 bits and choose the one closest to the high-water mark. A replay
    // window is at most 64 counters wide, so the nearest candidate is always
    // the epoch the frame belongs to (no half-epoch ambiguity).
    const int64_t candidates[3] = {c0 - epoch, c0, c0 + epoch};
    int64_t best = candidates[1];
    int64_t bestDistance = std::llabs(best - high);
    for (int i = 0; i < 3; ++i) {
        const int64_t distance = std::llabs(candidates[i] - high);
        if (distance < bestDistance) {
            bestDistance = distance;
            best = candidates[i];
        }
    }
    if (best < 0) {
        best = 0;
    }
    if (best > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())) {
        best = static_cast<int64_t>(std::numeric_limits<uint32_t>::max());
    }
    return static_cast<uint32_t>(best);
}

FCntDecision ReplayWindow::checkAndAccept(uint32_t fcnt32) {
    FCntDecision decision;
    decision.fcnt32 = fcnt32;

    if (!initialized_) {
        initialized_ = true;
        high_ = fcnt32;
        bits_ = uint64_t{1};  // age 0
        decision.verdict = FCntVerdict::AcceptedNewHigh;
        return decision;
    }

    if (fcnt32 > high_) {
        const uint32_t jump = fcnt32 - high_;
        if (jump >= 64) {
            bits_ = 0;  // everything older leaves the bitmap range
        } else {
            bits_ = (bits_ << jump) & mask();
        }
        high_ = fcnt32;
        bits_ |= uint64_t{1};
        decision.verdict = FCntVerdict::AcceptedNewHigh;
        return decision;
    }

    const uint32_t age = high_ - fcnt32;
    if (age >= window_) {
        decision.verdict = FCntVerdict::StaleOutsideWindow;
        return decision;
    }

    const uint64_t bit = uint64_t{1} << age;  // age < window_ <= 64
    if ((bits_ & bit) != 0) {
        decision.verdict = FCntVerdict::DuplicateReplay;
        return decision;
    }

    bits_ |= bit;
    decision.verdict = FCntVerdict::AcceptedOutOfOrder;
    return decision;
}

FCntDecision ReplayWindow::ingestTruncated(uint16_t truncated) {
    const uint32_t full = restoreTruncated(truncated);
    return checkAndAccept(full);
}

bool ReplayWindow::isMarked(uint32_t fcnt) const {
    if (!initialized_ || fcnt > high_) {
        return false;
    }
    const uint32_t age = high_ - fcnt;
    if (age >= window_) {
        return false;
    }
    return (bits_ & (uint64_t{1} << age)) != 0;
}

}  // namespace lorawan11
