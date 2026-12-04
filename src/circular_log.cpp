#include "xlog/circular_log.hpp"

#include <algorithm>
#include <cstring>

namespace xlog {

CircularLog::CircularLog(std::size_t capacity)
    : storage_(capacity), capacity_(capacity) {}

bool CircularLog::fitsLocked(std::size_t bytes) const {
    const std::size_t free_bytes = capacity_ - used_;
    if (free_bytes < bytes) {
        return false;
    }
    const std::size_t contiguous = capacity_ - head_;
    if (bytes <= contiguous) {
        return true;
    }
    // Wrapping requires padding the remainder of the physical end first.
    const std::size_t padding = contiguous;
    return bytes + padding <= free_bytes;
}

bool CircularLog::canReserve(std::size_t bytes) {
    std::lock_guard<std::mutex> guard(mutex_);
    return bytes <= capacity_ && fitsLocked(bytes);
}

CircularLog::Reservation CircularLog::tryReserve(std::size_t bytes) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (bytes > capacity_) {
        return Reservation{false, 0, waiters_ > 0};
    }
    if (!fitsLocked(bytes)) {
        return Reservation{false, 0, waiters_ > 0};
    }

    std::size_t offset = head_;
    const std::size_t contiguous = capacity_ - head_;
    if (bytes > contiguous) {
        Lsn previous_lsn = kInvalidLsn;
        for (auto it = segments_.rbegin(); it != segments_.rend(); ++it) {
            if (!it->padding) {
                previous_lsn = it->lsn;
                break;
            }
        }
        segments_.push_back(
            Segment{head_, contiguous, previous_lsn, true});
        used_ += contiguous;
        offset = 0;
        head_ = bytes;
    } else {
        head_ += bytes;
        if (head_ == capacity_) {
            head_ = 0;
        }
    }
    used_ += bytes;
    segments_.push_back(Segment{offset, bytes, kInvalidLsn, false});
    return Reservation{true, offset, waiters_ > 0};
}

CircularLog::Reservation CircularLog::reserve(std::size_t bytes) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (bytes > capacity_) {
        return Reservation{false, 0, false};
    }
    ++waiters_;
    space_cv_.wait(lock, [this, bytes] {
        return stopping_ || fitsLocked(bytes);
    });
    --waiters_;
    if (stopping_ && !fitsLocked(bytes)) {
        return Reservation{false, 0, true};
    }

    std::size_t offset = head_;
    const std::size_t contiguous = capacity_ - head_;
    if (bytes > contiguous) {
        Lsn previous_lsn = kInvalidLsn;
        for (auto it = segments_.rbegin(); it != segments_.rend(); ++it) {
            if (!it->padding) {
                previous_lsn = it->lsn;
                break;
            }
        }
        segments_.push_back(Segment{head_, contiguous, previous_lsn, true});
        used_ += contiguous;
        offset = 0;
        head_ = bytes;
    } else {
        head_ += bytes;
        if (head_ == capacity_) {
            head_ = 0;
        }
    }
    used_ += bytes;
    segments_.push_back(Segment{offset, bytes, kInvalidLsn, false});
    return Reservation{true, offset, false};
}

void CircularLog::write(std::size_t offset,
                        const std::vector<std::uint8_t>& data) {
    std::lock_guard<std::mutex> guard(mutex_);
    const std::size_t first =
        std::min(data.size(), capacity_ - offset);
    if (first > 0) {
        std::memcpy(storage_.data() + offset, data.data(), first);
    }
    if (data.size() > first) {
        std::memcpy(storage_.data(), data.data() + first, data.size() - first);
    }
}

void CircularLog::tagLatest(Lsn lsn) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!segments_.empty()) {
        segments_.back().lsn = lsn;
    }
}

Lsn CircularLog::reclaim(Lsn target_lsn) {
    std::lock_guard<std::mutex> guard(mutex_);
    while (!segments_.empty()) {
        const Segment& front = segments_.front();
        if (!front.padding && front.lsn > target_lsn) {
            break;
        }
        used_ -= front.length;
        tail_ = (front.offset + front.length) % capacity_;
        segments_.pop_front();
    }
    if (segments_.empty()) {
        head_ = 0;
        tail_ = 0;
        used_ = 0;
        space_cv_.notify_all();
        return kInvalidLsn;
    }
    space_cv_.notify_all();
    return segments_.front().lsn;
}

Lsn CircularLog::neededReclaimLsn(std::size_t bytes) const {
    std::lock_guard<std::mutex> guard(mutex_);
    // Simulate reclaiming prefix by prefix. After reclaiming through a real
    // segment, the ring's write position is the start of the next surviving
    // segment (or 0 when nothing survives).
    std::size_t sim_used = used_;
    Lsn popped_real_lsn = kInvalidLsn;

    for (auto it = segments_.begin(); it != segments_.end(); ++it) {
        const Segment& segment = *it;
        sim_used -= segment.length;
        if (!segment.padding) {
            popped_real_lsn = segment.lsn;
        }

        auto next = std::next(it);
        const std::size_t write_pos =
            next == segments_.end() ? 0 : next->offset;
        const std::size_t free_bytes = capacity_ - sim_used;
        const std::size_t contiguous = capacity_ - write_pos;
        const bool fits =
            bytes <= contiguous ? free_bytes >= bytes
                                : free_bytes >= bytes + contiguous;
        if (fits && popped_real_lsn != kInvalidLsn) {
            return popped_real_lsn;
        }
    }
    return popped_real_lsn;
}

Lsn CircularLog::tailLsn() const {
    std::lock_guard<std::mutex> guard(mutex_);
    if (segments_.empty()) {
        return kInvalidLsn;
    }
    return segments_.front().lsn;
}

std::size_t CircularLog::usedBytes() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return used_;
}

bool CircularLog::empty() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return segments_.empty();
}

std::size_t CircularLog::waiterCount() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return waiters_;
}

void CircularLog::stop() {
    std::lock_guard<std::mutex> guard(mutex_);
    stopping_ = true;
    space_cv_.notify_all();
}

}  // namespace xlog
