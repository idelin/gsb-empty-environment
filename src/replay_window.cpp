#include "mioty/replay_window.hpp"

namespace mioty {

void ReplayWindow::reset() {
    initialized_ = false;
    maxCounter_ = 0;
    bitmap_ = 0;
}

ReplayWindow::Decision ReplayWindow::peek(std::uint32_t counter) const {
    if (counter == COUNTER_EXHAUSTED) return Decision::Exhausted;
    if (!initialized_) return Decision::Accept;

    if (counter > maxCounter_) {
        return Decision::Accept;
    }

    const std::uint32_t offset = maxCounter_ - counter;
    if (offset >= WINDOW_SIZE) return Decision::TooOld;
    if ((bitmap_ & (std::uint64_t{1} << offset)) != 0) return Decision::Replay;
    return Decision::Accept;
}

void ReplayWindow::commit(std::uint32_t counter) {
    if (!initialized_) {
        initialized_ = true;
        maxCounter_ = counter;
        bitmap_ = std::uint64_t{1};
        return;
    }

    if (counter > maxCounter_) {
        const std::uint32_t delta = counter - maxCounter_;
        if (delta >= WINDOW_SIZE) {
            bitmap_ = 0;
        } else {
            bitmap_ = bitmap_ << delta;
        }
        maxCounter_ = counter;
        bitmap_ |= std::uint64_t{1};
    } else {
        const std::uint32_t offset = maxCounter_ - counter;
        if (offset < WINDOW_SIZE) {
            bitmap_ |= (std::uint64_t{1} << offset);
        }
    }
}

bool ReplayWindow::contains(std::uint32_t counter) const {
    if (!initialized_) return false;
    if (counter > maxCounter_) return false;
    const std::uint32_t offset = maxCounter_ - counter;
    if (offset >= WINDOW_SIZE) return false;
    return (bitmap_ & (std::uint64_t{1} << offset)) != 0;
}

Error CounterAllocator::allocate(std::uint32_t& counter) {
    if (next_ == COUNTER_EXHAUSTED) return Error::CounterExhausted;
    counter = next_;
    ++next_;
    return Error::Ok;
}

} // namespace mioty
