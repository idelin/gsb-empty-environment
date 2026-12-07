#include "uwb_sts/peer_state.h"

#include <utility>

namespace uwb_sts {

const char* counterStatusName(CounterStatus status) {
    switch (status) {
        case CounterStatus::Ok: return "Ok";
        case CounterStatus::DuplicateReplay: return "DuplicateReplay";
        case CounterStatus::NotMonotonic: return "NotMonotonic";
        case CounterStatus::LockExceeded: return "LockExceeded";
        case CounterStatus::BlockSpanOverflow: return "BlockSpanOverflow";
    }
    return "Unknown";
}

PeerState::PeerState(std::string peer_id,
                     Aes128Key session_key,
                     VUpper v_upper,
                     std::uint32_t counter_ceiling)
    : peer_id_(std::move(peer_id)),
      session_key_(session_key),
      v_upper_(v_upper),
      counter_ceiling_(counter_ceiling) {}

const std::string& PeerState::peerId() const noexcept { return peer_id_; }
const Aes128Key& PeerState::sessionKey() const noexcept { return session_key_; }
const VUpper& PeerState::vUpper() const noexcept { return v_upper_; }
std::uint32_t PeerState::counterCeiling() const noexcept { return counter_ceiling_; }
std::uint32_t PeerState::lastAcceptedCounter() const noexcept { return last_counter_; }
std::size_t PeerState::seenCounterCount() const noexcept { return seen_counters_.size(); }

CounterStatus PeerState::checkCounter(std::uint32_t v_lower, std::size_t block_count) const {
    if (seen_counters_.find(v_lower) != seen_counters_.end()) {
        return CounterStatus::DuplicateReplay;
    }
    if (v_lower <= last_counter_) {
        return CounterStatus::NotMonotonic;
    }
    if (block_count > 0) {
        const std::uint64_t span_end =
            static_cast<std::uint64_t>(v_lower) + static_cast<std::uint64_t>(block_count) - 1u;
        if (span_end > std::numeric_limits<std::uint32_t>::max()) {
            return CounterStatus::BlockSpanOverflow;
        }
    }
    if (v_lower > counter_ceiling_) {
        return CounterStatus::LockExceeded;
    }
    return CounterStatus::Ok;
}

void PeerState::commitCounter(std::uint32_t v_lower) {
    seen_counters_.insert(v_lower);
    if (v_lower > last_counter_) {
        last_counter_ = v_lower;
    }
}

bool PeerState::fingerprintSeen(std::uint64_t fingerprint) const {
    return seen_fingerprints_.find(fingerprint) != seen_fingerprints_.end();
}

void PeerState::rememberFingerprint(std::uint64_t fingerprint) {
    seen_fingerprints_.insert(fingerprint);
}

} // namespace uwb_sts
