#pragma once

#include "ipsec_replay/replay_window.hpp"

#include <cstdint>
#include <shared_mutex>

namespace ipsec_replay {

// Result of the RFC 4303 Appendix A low-32-to-64-bit ESN subspace estimate.
// All 32-bit arithmetic in lower_low/high follows modulo 2^32 exactly as in
// the RFC pseudocode.
struct EsnInference {
    uint64_t sequence = 0;
    uint32_t low = 0;
    uint32_t current_high = 0;
    uint32_t current_low = 0;
    uint32_t lower_low = 0; // Bl = Tl - W + 1, modulo 2^32
    uint32_t high = 0;
    int high_shift = 0; // -1 for SeqH-1, 0 for SeqH, +1 for SeqH+1
    bool case_b = false;
};

EsnInference InferEsn(uint32_t low,
                     uint32_t current_high,
                     uint32_t current_low,
                     uint32_t window_bits) noexcept;

enum class EsnStatus : uint8_t {
    Accept,
    Replay,
    TooOld,
    InvalidSequence,
    InvalidWindow
};

struct EsnCheckResult {
    EsnStatus status = EsnStatus::InvalidWindow;
    EsnInference inference;
    CheckResult replay;

    bool accepted() const noexcept {
        return status == EsnStatus::Accept;
    }
};

// Combines RFC 4303 Appendix A inference with the RFC 6479 ring window.
// CheckLow is read-only and returns the candidate 64-bit ESN for ICV work.
// Commit must be called only after the ESP integrity check succeeds.
class EsnReplayWindow {
public:
    explicit EsnReplayWindow(uint32_t window_bits = 1024U);

    uint32_t window_bits() const noexcept;
    uint64_t highest() const;

    EsnCheckResult CheckLow(uint32_t low_sequence) const;

    CommitResult Commit(uint64_t full_sequence);
    CommitResult Commit(const EsnCheckResult& check);

    void reset(uint64_t highest_sequence = 0);
    std::vector<uint64_t> bitmap_snapshot() const;

private:
    ReplayWindow window_;
    mutable std::shared_mutex esn_mutex_;
};

} // namespace ipsec_replay
