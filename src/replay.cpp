#include "wmbus/replay.hpp"

namespace wmbus {

McrWindow::McrWindow(unsigned windowSize)
    : windowSize_(windowSize == 0 ? 32u : (windowSize > 63u ? 63u : windowSize)) {}

Err McrWindow::admit(std::uint32_t mcr) {
    if (wrapLocked_) {
        ++counters_.wrapRejects;
        return Err::McrWrapLocked;
    }

    if (!initialized_) {
        initialized_ = true;
        highest_ = mcr;
        seenMask_ = 1ULL; // bit 0: the bootstrap counter itself
        ++counters_.accepted;
        if (mcr == 0xFFFFFFFFu) {
            // The very first observed counter is already at the ceiling; the
            // device must re-pair before any wrapped reuse can be accepted.
            wrapLocked_ = true;
        }
        return Err::Ok;
    }

    if (mcr == highest_) {
        ++counters_.duplicates;
        return Err::McrDuplicate;
    }

    if (mcr > highest_) {
        const std::uint32_t delta = mcr - highest_;
        if (delta >= 64u) {
            seenMask_ = 1ULL;
        } else {
            seenMask_ = (seenMask_ << delta) | 1ULL;
        }
        highest_ = mcr;
        ++counters_.accepted;
        if (mcr == 0xFFFFFFFFu) {
            // Counter ceiling reached: lock against wrap reuse until re-key.
            wrapLocked_ = true;
        }
        return Err::Ok;
    }

    // mcr < highest_: either a delayed in-window frame, a replay or a rollback.
    const std::uint32_t distance = highest_ - mcr;
    if (distance > static_cast<std::uint32_t>(windowSize_)) {
        ++counters_.rollbacks;
        return Err::McrRollback;
    }

    const std::uint64_t bit = 1ULL << distance;
    if ((seenMask_ & bit) != 0) {
        ++counters_.duplicates;
        return Err::McrDuplicate;
    }

    seenMask_ |= bit;
    ++counters_.accepted;
    return Err::Ok;
}

void McrWindow::reset() {
    initialized_ = false;
    wrapLocked_ = false;
    highest_ = 0;
    seenMask_ = 0;
    // Counters are retained for audit visibility across re-key events.
}

} // namespace wmbus
