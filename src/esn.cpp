#include "ipsec_replay/esn.hpp"

#include <limits>
#include <mutex>

namespace ipsec_replay {

namespace {

ReplayStatus to_replay_status(EsnStatus status) noexcept {
    switch (status) {
    case EsnStatus::Accept:
        return ReplayStatus::Accept;
    case EsnStatus::Replay:
        return ReplayStatus::Replay;
    case EsnStatus::TooOld:
        return ReplayStatus::TooOld;
    case EsnStatus::InvalidSequence:
        return ReplayStatus::InvalidSequence;
    case EsnStatus::InvalidWindow:
        return ReplayStatus::InvalidWindow;
    }
    return ReplayStatus::InvalidWindow;
}

EsnStatus to_esn_status(ReplayStatus status) noexcept {
    switch (status) {
    case ReplayStatus::Accept:
        return EsnStatus::Accept;
    case ReplayStatus::Replay:
        return EsnStatus::Replay;
    case ReplayStatus::TooOld:
        return EsnStatus::TooOld;
    case ReplayStatus::InvalidSequence:
        return EsnStatus::InvalidSequence;
    case ReplayStatus::InvalidWindow:
        return EsnStatus::InvalidWindow;
    }
    return EsnStatus::InvalidWindow;
}

} // namespace

EsnInference InferEsn(uint32_t low,
                     uint32_t current_high,
                     uint32_t current_low,
                     uint32_t window_bits) noexcept {
    EsnInference inference;
    inference.low = low;
    inference.current_high = current_high;
    inference.current_low = current_low;

    const uint32_t window_minus_one = window_bits - 1U;
    inference.lower_low = static_cast<uint32_t>(
        static_cast<uint64_t>(current_low) -
        static_cast<uint64_t>(window_minus_one));
    inference.case_b = current_low < window_minus_one;

    if (!inference.case_b) {
        if (low >= inference.lower_low) {
            inference.high = current_high;
            inference.high_shift = 0;
        } else {
            inference.high = static_cast<uint32_t>(current_high + 1U);
            inference.high_shift = 1;
        }
    } else {
        if (low >= inference.lower_low) {
            inference.high = static_cast<uint32_t>(current_high - 1U);
            inference.high_shift = -1;
        } else {
            inference.high = current_high;
            inference.high_shift = 0;
        }
    }

    inference.sequence =
        (static_cast<uint64_t>(inference.high) << 32) |
        static_cast<uint64_t>(low);
    return inference;
}

EsnReplayWindow::EsnReplayWindow(uint32_t window_bits)
    : window_(window_bits) {}

uint32_t EsnReplayWindow::window_bits() const noexcept {
    return window_.window_bits();
}

uint64_t EsnReplayWindow::highest() const {
    std::shared_lock<std::shared_mutex> lock(esn_mutex_);
    return window_.highest();
}

EsnCheckResult EsnReplayWindow::CheckLow(uint32_t low_sequence) const {
    std::shared_lock<std::shared_mutex> lock(esn_mutex_);

    const uint64_t current_highest = window_.highest();
    const uint32_t current_high =
        static_cast<uint32_t>(current_highest >> 32);
    const uint32_t current_low =
        static_cast<uint32_t>(current_highest & UINT64_C(0xFFFFFFFF));
    const uint32_t bits = window_.window_bits();

    EsnCheckResult result;
    result.inference =
        InferEsn(low_sequence, current_high, current_low, bits);
    result.replay.sequence = result.inference.sequence;
    result.replay.highest = current_highest;
    result.replay.window_bits = bits;

    if (result.inference.sequence == 0 ||
        result.inference.sequence == std::numeric_limits<uint64_t>::max()) {
        result.status = EsnStatus::InvalidSequence;
        result.replay.status = ReplayStatus::InvalidSequence;
        return result;
    }

    result.replay = window_.Check(result.inference.sequence);
    result.status = to_esn_status(result.replay.status);
    return result;
}

CommitResult EsnReplayWindow::Commit(uint64_t full_sequence) {
    std::unique_lock<std::shared_mutex> lock(esn_mutex_);

    if (full_sequence == 0 ||
        full_sequence == std::numeric_limits<uint64_t>::max()) {
        return CommitResult{ReplayStatus::InvalidSequence, full_sequence,
                            false, false};
    }
    return window_.Commit(full_sequence);
}

CommitResult EsnReplayWindow::Commit(const EsnCheckResult& check) {
    if (!check.accepted()) {
        CommitResult rejected;
        rejected.status = to_replay_status(check.status);
        rejected.sequence = check.inference.sequence;
        return rejected;
    }
    return Commit(check.inference.sequence);
}

void EsnReplayWindow::reset(uint64_t highest_sequence) {
    std::unique_lock<std::shared_mutex> lock(esn_mutex_);
    window_.reset(highest_sequence);
}

std::vector<uint64_t> EsnReplayWindow::bitmap_snapshot() const {
    std::shared_lock<std::shared_mutex> lock(esn_mutex_);
    return window_.bitmap_snapshot();
}

} // namespace ipsec_replay
