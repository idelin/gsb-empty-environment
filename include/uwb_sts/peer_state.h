#pragma once

#include "uwb_sts/drbg.h"

#include <cstdint>
#include <limits>
#include <string>
#include <unordered_set>

namespace uwb_sts {

// Result of the per-peer 32-bit V_lower counter policy.
enum class CounterStatus {
    Ok,
    DuplicateReplay,     // counter was already accepted for this peer
    NotMonotonic,        // counter <= last accepted (rollback / wrap reuse)
    LockExceeded,        // counter above the provisioned 32-bit ceiling
    BlockSpanOverflow,   // counter + frame blocks would cross 2^32
};

const char* counterStatusName(CounterStatus status);

// Security state for one peer identifier (digital key / anchor).
// Owns the session AES-128 key, the 96-bit V_upper session prefix and the
// strict-monotonic / upper-lock V_lower bookkeeping plus replay fingerprints.
class PeerState {
public:
    PeerState(std::string peer_id,
              Aes128Key session_key,
              VUpper v_upper,
              std::uint32_t counter_ceiling = std::numeric_limits<std::uint32_t>::max());

    const std::string& peerId() const noexcept;
    const Aes128Key& sessionKey() const noexcept;
    const VUpper& vUpper() const noexcept;
    std::uint32_t counterCeiling() const noexcept;
    std::uint32_t lastAcceptedCounter() const noexcept;
    std::size_t seenCounterCount() const noexcept;

    // Evaluate a presented counter without mutating state. block_count is the
    // number of 128-bit STS blocks the frame derives.
    CounterStatus checkCounter(std::uint32_t v_lower, std::size_t block_count) const;

    // Record a fully verified frame counter.
    void commitCounter(std::uint32_t v_lower);

    bool fingerprintSeen(std::uint64_t fingerprint) const;
    void rememberFingerprint(std::uint64_t fingerprint);

private:
    std::string peer_id_;
    Aes128Key session_key_;
    VUpper v_upper_;
    std::uint32_t counter_ceiling_;
    std::uint32_t last_counter_ = 0;
    std::unordered_set<std::uint32_t> seen_counters_;
    std::unordered_set<std::uint64_t> seen_fingerprints_;
};

} // namespace uwb_sts
