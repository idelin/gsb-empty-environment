#include "someipsec/session_tracker.hpp"

#include <limits>

namespace someipsec {
namespace {

std::uint16_t nextRpcSessionId(std::uint16_t current) noexcept {
    if (current == std::numeric_limits<std::uint16_t>::max()) {
        return 1U;
    }
    return static_cast<std::uint16_t>(current + 1U);
}

}  // namespace

Result<void> SessionTracker::checkRpcSession(std::uint16_t serviceId,
                                             std::uint32_t clientId,
                                             std::uint16_t sessionId) {
    const SessionKey key{serviceId, clientId};
    RpcSessionState& state = rpcStates_[key];

    if (!state.seen) {
        if (sessionId == 0U) {
            // Session ID 0x0000 is reserved and never valid.
            return SecError::BadSession;
        }
        state.seen = true;
        state.lastSessionId = sessionId;
        return SecError::Ok;
    }

    if (sessionId == state.lastSessionId) {
        return SecError::Replay;
    }
    if (sessionId != nextRpcSessionId(state.lastSessionId)) {
        return SecError::BadSession;
    }

    state.lastSessionId = sessionId;
    return SecError::Ok;
}

Result<void> SessionTracker::checkSdSession(std::uint32_t clientId,
                                            bool reboot,
                                            std::uint32_t freshnessCounter) {
    SdSessionState& state = sdStates_[clientId];

    if (!state.seen) {
        // The first authenticated SD message must declare a fresh boot.
        if (!reboot) {
            return SecError::RebootSequence;
        }
        state.seen = true;
        state.lastReboot = true;
        state.freshnessHighWaterMark = freshnessCounter;
        return SecError::Ok;
    }

    if (state.lastReboot && reboot) {
        // After the first post-reboot message the flag must clear; repeated
        // Reboot=1 without a 1 -> 0 transition is an illegal sequence.
        return SecError::RebootSequence;
    }

    if (freshnessCounter <= state.freshnessHighWaterMark) {
        // Catches duplicate packets, counters moving backwards and old
        // counters replayed after an ECU reboot.
        return SecError::Replay;
    }

    if (!state.lastReboot && reboot) {
        // A legitimate reboot edge: clear the RPC sequence while keeping the
        // monotonic SD high-water mark for cross-reboot replay protection.
        for (auto& entry : rpcStates_) {
            if (entry.first.clientId == clientId) {
                entry.second.seen = false;
                entry.second.lastSessionId = 0U;
            }
        }
    }

    state.lastReboot = reboot;
    state.freshnessHighWaterMark = freshnessCounter;
    return SecError::Ok;
}

bool SessionTracker::hasRpcState(std::uint16_t serviceId,
                                 std::uint32_t clientId) const {
    auto iterator = rpcStates_.find(SessionKey{serviceId, clientId});
    return iterator != rpcStates_.end() && iterator->second.seen;
}

bool SessionTracker::hasSdState(std::uint32_t clientId) const {
    auto iterator = sdStates_.find(clientId);
    return iterator != sdStates_.end() && iterator->second.seen;
}

}  // namespace someipsec
