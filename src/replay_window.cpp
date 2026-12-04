#include "ipsec_replay/replay_window.hpp"

#include <algorithm>
#include <mutex>
#include <stdexcept>

namespace ipsec_replay {

ReplayBitmap::ReplayBitmap(uint32_t window_bits)
    : window_bits_(window_bits), block_count_(0) {
    if (window_bits < kMinWindowBits || window_bits > kMaxWindowBits) {
        throw std::invalid_argument("window_bits must be in [64, 65536]");
    }

    const uint32_t covered_words = (window_bits_ + 63U) / 64U;
    block_count_ = covered_words + 1U;
    bitmap_.assign(static_cast<size_t>(block_count_), UINT64_C(0));
}

void ReplayBitmap::reset(uint64_t highest_sequence) noexcept {
    highest_ = highest_sequence;
    std::fill(bitmap_.begin(), bitmap_.end(), UINT64_C(0));
}

CheckResult ReplayBitmap::check(uint64_t sequence) const noexcept {
    CheckResult result;
    result.sequence = sequence;
    result.highest = highest_;
    result.window_bits = window_bits_;

    // RFC 6479: a sequence above the authenticated right edge is always a
    // candidate.  Its ring word may contain stale data until Commit clears
    // the blocks entered by the new head.
    if (sequence > highest_) {
        result.status = ReplayStatus::Accept;
        return result;
    }

    const uint64_t distance = highest_ - sequence;
    if (distance >= static_cast<uint64_t>(window_bits_)) {
        result.status = ReplayStatus::TooOld;
        return result;
    }

    const uint64_t mask = bit_mask(sequence);
    const size_t index = word_index(sequence);
    result.status = (bitmap_[index] & mask) != 0
                        ? ReplayStatus::Replay
                        : ReplayStatus::Accept;
    return result;
}

CommitResult ReplayBitmap::commit(uint64_t sequence) noexcept {
    CommitResult result;
    result.sequence = sequence;

    if (sequence > highest_) {
        const uint64_t advance = sequence - highest_;
        if (advance >= static_cast<uint64_t>(window_bits_)) {
            std::fill(bitmap_.begin(), bitmap_.end(), UINT64_C(0));
        } else {
            clear_entered_blocks(highest_ >> 6, sequence >> 6);
        }

        highest_ = sequence;
        bitmap_[word_index(sequence)] |= bit_mask(sequence);

        result.status = ReplayStatus::Accept;
        result.committed = true;
        result.advanced = true;
        return result;
    }

    const uint64_t distance = highest_ - sequence;
    if (distance >= static_cast<uint64_t>(window_bits_)) {
        result.status = ReplayStatus::TooOld;
        return result;
    }

    const size_t index = word_index(sequence);
    const uint64_t mask = bit_mask(sequence);
    if ((bitmap_[index] & mask) != 0) {
        result.status = ReplayStatus::Replay;
        return result;
    }

    bitmap_[index] |= mask;
    result.status = ReplayStatus::Accept;
    result.committed = true;
    result.advanced = false;
    return result;
}

void ReplayBitmap::clear_entered_blocks(uint64_t old_block,
                                        uint64_t new_block) {
    if (new_block <= old_block) {
        return;
    }

    if (new_block - old_block >= static_cast<uint64_t>(block_count_)) {
        std::fill(bitmap_.begin(), bitmap_.end(), UINT64_C(0));
        return;
    }

    for (uint64_t block = old_block + 1; block <= new_block; ++block) {
        const size_t index = static_cast<size_t>(block % block_count_);
        bitmap_[index] = UINT64_C(0);
    }
}

ReplayWindow::ReplayWindow(uint32_t window_bits) : core_(window_bits) {}

uint32_t ReplayWindow::window_bits() const noexcept {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return core_.window_bits();
}

uint64_t ReplayWindow::highest() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return core_.highest();
}

CheckResult ReplayWindow::Check(uint64_t sequence) const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return core_.check(sequence);
}

CommitResult ReplayWindow::Commit(uint64_t sequence) {
    std::unique_lock<std::shared_mutex> lock(mutex_);
    return core_.commit(sequence);
}

CommitResult ReplayWindow::Commit(const CheckResult& check) {
    if (!check.accepted()) {
        CommitResult rejected;
        rejected.status = check.status;
        rejected.sequence = check.sequence;
        return rejected;
    }
    return Commit(check.sequence);
}

void ReplayWindow::reset(uint64_t highest_sequence) {
    std::unique_lock<std::shared_mutex> lock(mutex_);
    core_.reset(highest_sequence);
}

std::vector<uint64_t> ReplayWindow::bitmap_snapshot() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return core_.words();
}

} // namespace ipsec_replay
