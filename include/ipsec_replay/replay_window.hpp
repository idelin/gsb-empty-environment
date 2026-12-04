#pragma once

#include <cstdint>
#include <shared_mutex>
#include <vector>

namespace ipsec_replay {

constexpr uint32_t kMinWindowBits = 64U;
constexpr uint32_t kMaxWindowBits = 65536U;

enum class ReplayStatus : uint8_t {
    Accept,
    Replay,
    TooOld,
    InvalidWindow,
    InvalidSequence
};

struct CheckResult {
    ReplayStatus status = ReplayStatus::InvalidWindow;
    uint64_t sequence = 0;
    uint64_t highest = 0;
    uint32_t window_bits = 0;

    bool accepted() const noexcept {
        return status == ReplayStatus::Accept;
    }
};

struct CommitResult {
    ReplayStatus status = ReplayStatus::InvalidWindow;
    uint64_t sequence = 0;
    bool committed = false;
    bool advanced = false;

    bool accepted() const noexcept {
        return committed;
    }
};

// Lock-free RFC 6479-style circular 64-bit-word bitmap.
//
// The logical window contains at most window_bits sequence numbers.  The ring
// has ceil(window_bits / 64) + 1 words so that a block cleared while the head
// enters it can never contain a still-valid packet.
class ReplayBitmap {
public:
    explicit ReplayBitmap(uint32_t window_bits);

    uint32_t window_bits() const noexcept {
        return window_bits_;
    }

    size_t word_count() const noexcept {
        return bitmap_.size();
    }

    uint64_t highest() const noexcept {
        return highest_;
    }

    const std::vector<uint64_t>& words() const noexcept {
        return bitmap_;
    }

    void reset(uint64_t highest_sequence = 0) noexcept;

    // Read-only check.  It never changes the head or bitmap.
    CheckResult check(uint64_t sequence) const noexcept;

    // Sets the bit and advances the right edge when sequence is new.
    CommitResult commit(uint64_t sequence) noexcept;

private:
    uint32_t window_bits_;
    uint32_t block_count_;
    uint64_t highest_ = 0;
    std::vector<uint64_t> bitmap_;

    size_t word_index(uint64_t sequence) const noexcept {
        return static_cast<size_t>((sequence >> 6) % block_count_);
    }

    static uint64_t bit_mask(uint64_t sequence) noexcept {
        return UINT64_C(1) << (sequence & UINT64_C(63));
    }

    void clear_entered_blocks(uint64_t old_block, uint64_t new_block);
};

// Thread-safe facade for data-plane workers.  Check takes a shared lock and
// Commit takes an exclusive lock; the two-phase protocol remains explicit.
class ReplayWindow {
public:
    explicit ReplayWindow(uint32_t window_bits = 1024U);

    uint32_t window_bits() const noexcept;
    uint64_t highest() const;

    CheckResult Check(uint64_t sequence) const;
    CommitResult Commit(uint64_t sequence);
    CommitResult Commit(const CheckResult& check);

    void reset(uint64_t highest_sequence = 0);
    std::vector<uint64_t> bitmap_snapshot() const;

private:
    mutable std::shared_mutex mutex_;
    ReplayBitmap core_;
};

} // namespace ipsec_replay
