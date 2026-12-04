#include "isa100/replay_window.hpp"

namespace isa100 {

ReplayWindow::Decision ReplayWindow::check(std::uint64_t sequence) const {
    if (!initialized_) {
        return Decision::Accept;
    }
    if (sequence > base_) {
        return Decision::Accept;
    }
    const std::uint64_t distance = base_ - sequence;
    if (distance >= width_) {
        return Decision::TooOld;
    }
    if ((bitmap_ & (std::uint64_t{1} << distance)) != 0) {
        return Decision::Duplicate;
    }
    return Decision::Accept;
}

void ReplayWindow::commit(std::uint64_t sequence) {
    if (!initialized_) {
        base_ = sequence;
        bitmap_ = 1;
        initialized_ = true;
        return;
    }

    if (sequence > base_) {
        const std::uint64_t shift = sequence - base_;
        if (shift >= width_) {
            bitmap_ = 0;
        } else {
            bitmap_ = (bitmap_ << shift) & mask();
        }
        base_ = sequence;
        bitmap_ |= 1; // bit 0 marks the new high-water mark
        return;
    }

    const std::uint64_t distance = base_ - sequence;
    if (distance < width_) {
        bitmap_ |= (std::uint64_t{1} << distance);
    }
}

bool ReplayWindow::accept(std::uint64_t sequence) {
    if (check(sequence) != Decision::Accept) {
        return false;
    }
    commit(sequence);
    return true;
}

void ReplayWindow::reset(std::uint64_t base_sequence) {
    base_ = base_sequence;
    bitmap_ = 1;
    initialized_ = true;
}

bool NonceCache::seen(const Nonce& nonce) const {
    return seen_.find(nonce) != seen_.end();
}

bool NonceCache::insert(const Nonce& nonce) {
    if (seen_.find(nonce) != seen_.end()) {
        return false;
    }
    seen_.insert(nonce);
    order_.push_back(nonce);
    while (order_.size() > capacity_) {
        seen_.erase(order_.front());
        order_.pop_front();
    }
    return true;
}

void NonceCache::clear() {
    seen_.clear();
    order_.clear();
}

} // namespace isa100
