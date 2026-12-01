#include "mpgre/replay.hpp"

namespace mpgre {

ReplayWindow::ReplayWindow(std::uint32_t windowSize) {
    if (windowSize == 0U) {
        window_ = 64U;
    } else if (windowSize > 64U) {
        window_ = 64U;
    } else {
        window_ = windowSize;
    }
}

void ReplayWindow::reset() {
    bitmap_ = 0;
    high_ = 0;
    initialized_ = false;
}

bool ReplayWindow::initialized() const noexcept {
    return initialized_;
}

std::uint32_t ReplayWindow::highSequence() const noexcept {
    return high_;
}

std::uint32_t ReplayWindow::windowSize() const noexcept {
    return window_;
}

ReplayDecision ReplayWindow::accept(std::uint32_t sequence) {
    if (!initialized_) {
        initialized_ = true;
        high_ = sequence;
        bitmap_ = 1ULL; // bit 0 marks the high-water sequence itself
        return ReplayDecision::Accepted;
    }

    // Wrapping forward distance from the high-water mark to the candidate.
    const std::uint32_t forward = sequence - high_;

    if (forward == 0U) {
        return ReplayDecision::Duplicate;
    }

    const std::uint64_t mask = (window_ >= 64U)
                                   ? ~std::uint64_t(0)
                                   : ((std::uint64_t(1) << window_) - 1ULL);

    if (forward < window_) {
        // Candidate is ahead by less than the window: shift old offsets and
        // record the new high-water mark at bit 0.
        bitmap_ = (bitmap_ << forward) & mask;
        bitmap_ |= 1ULL;
        high_ = sequence;
        return ReplayDecision::Accepted;
    }

    if (forward < 0x80000000U) {
        // Far ahead (or a large jump): the old window is no longer relevant.
        high_ = sequence;
        bitmap_ = 1ULL;
        return ReplayDecision::Accepted;
    }

    // Candidate lies behind the high-water mark on the unwrapped timeline.
    const std::uint32_t backward = high_ - sequence;
    if (backward >= window_) {
        return ReplayDecision::OutsideWindow;
    }

    const std::uint64_t bit = std::uint64_t(1) << backward;
    if ((bitmap_ & bit) != 0U) {
        return ReplayDecision::Duplicate;
    }
    bitmap_ |= bit;
    return ReplayDecision::Accepted;
}

ReplayTracker::ReplayTracker(std::uint32_t windowSize)
    : windowSize_(windowSize == 0U ? 64U : (windowSize > 64U ? 64U : windowSize)) {}

ReplayDecision ReplayTracker::checkAndCommit(const FlowKey& flow,
                                             std::uint32_t sequence) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto iterator = windows_.find(flow);
    if (iterator == windows_.end()) {
        iterator = windows_.emplace(flow, ReplayWindow(windowSize_)).first;
    }
    return iterator->second.accept(sequence);
}

void ReplayTracker::reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    windows_.clear();
}

} // namespace mpgre
