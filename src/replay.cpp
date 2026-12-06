#include "bacnet/clause24/replay.hpp"

#include <limits>

namespace bacnet::clause24 {

ReplayWindow::ReplayWindow(unsigned windowBits)
    : windowBits_(windowBits == 0 ? 1u : (windowBits > 64u ? 64u : windowBits)) {}

void ReplayWindow::reset() {
    top_ = 0;
    bitmap_ = 0;
    exhausted_ = false;
}

Error ReplayWindow::check(std::uint32_t id) {
    if (id == 0) {
        return Error::MessageIdZero;
    }

    if (top_ == 0) {
        top_ = id;
        bitmap_ = 1ULL; // bit 0 corresponds to `top`
        if (id == std::numeric_limits<std::uint32_t>::max()) {
            exhausted_ = true;
        }
        return Error::Ok;
    }

    if (id > top_) {
        const std::uint32_t jump = id - top_;
        if (jump >= windowBits_) {
            bitmap_ = 0; // jump wider than the window: all old state is stale
        } else {
            bitmap_ <<= jump;
        }
        top_ = id;
        bitmap_ |= 1ULL;
        if (id == std::numeric_limits<std::uint32_t>::max()) {
            exhausted_ = true;
        }
        return Error::Ok;
    }

    if (id == top_) {
        return Error::MessageIdDuplicate; // bit 0 of `top` is always set
    }

    const std::uint32_t delta = top_ - id;
    if (delta >= windowBits_) {
        if (exhausted_) {
            // top is 0xFFFFFFFF and this id is far below the window: this is
            // the silent wrap-around that must never be accepted.
            return Error::MessageIdWrapBlocked;
        }
        return Error::MessageIdTooOld;
    }

    const std::uint64_t bit = 1ULL << delta;
    if ((bitmap_ & bit) != 0) {
        return Error::MessageIdDuplicate;
    }
    bitmap_ |= bit;
    return Error::Ok;
}

Error ReplayCache::check(const ReplayKey& key, std::uint32_t messageId) {
    return windows_[key].check(messageId);
}

ReplayWindow* ReplayCache::window(const ReplayKey& key) {
    auto it = windows_.find(key);
    if (it == windows_.end()) return nullptr;
    return &it->second;
}

Result<std::uint32_t> MessageIdAllocator::allocate(const ReplayKey& key) {
    auto it = next_.find(key);
    std::uint32_t current = (it == next_.end()) ? 1u : it->second;
    if (current == 0) {
        return Error::MessageIdExhausted;
    }
    const std::uint32_t allocated = current;
    next_[key] = (current == std::numeric_limits<std::uint32_t>::max()) ? 0u : current + 1u;
    return Result<std::uint32_t>(allocated);
}

void MessageIdAllocator::seed(const ReplayKey& key, std::uint32_t nextMessageId) {
    next_[key] = nextMessageId;
}

void MessageIdAllocator::reset(const ReplayKey& key) {
    next_.erase(key);
}

std::uint32_t MessageIdAllocator::nextValue(const ReplayKey& key) const {
    auto it = next_.find(key);
    return (it == next_.end()) ? 1u : it->second;
}

} // namespace bacnet::clause24
