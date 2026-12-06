#include "ripv2_auth/peer_state.hpp"

#include <cstdlib>
#include <limits>

namespace ripauth {

Ipv4Address Ipv4Address::parse(const std::string& text, bool* valid) {
    Ipv4Address result;
    size_t position = 0;
    for (int octet_index = 0; octet_index < 4; ++octet_index) {
        if (position >= text.size() || text[position] < '0' || text[position] > '9') {
            if (valid != nullptr) *valid = false;
            return Ipv4Address{};
        }

        uint32_t value = 0;
        unsigned int digits = 0;
        while (position < text.size() && text[position] >= '0' && text[position] <= '9') {
            value = value * 10U + static_cast<uint32_t>(text[position] - '0');
            ++digits;
            ++position;
            if (digits > 3 || value > 255U) {
                if (valid != nullptr) *valid = false;
                return Ipv4Address{};
            }
        }
        result.octets[static_cast<size_t>(octet_index)] = static_cast<uint8_t>(value);

        if (octet_index < 3) {
            if (position >= text.size() || text[position] != '.') {
                if (valid != nullptr) *valid = false;
                return Ipv4Address{};
            }
            ++position;
        }
    }

    if (position != text.size()) {
        if (valid != nullptr) *valid = false;
        return Ipv4Address{};
    }
    if (valid != nullptr) *valid = true;
    return result;
}

std::string Ipv4Address::to_string() const {
    return std::to_string(octets[0]) + '.' + std::to_string(octets[1]) + '.' +
           std::to_string(octets[2]) + '.' + std::to_string(octets[3]);
}

ReplayDecision ReplayStateMachine::check_and_update(const NeighborKey& neighbor,
                                                     uint32_t sequence,
                                                     int64_t now_seconds,
                                                     const ReplayPolicy& policy) {
    auto iterator = states_.find(neighbor);
    if (iterator == states_.end() || !iterator->second.initialized) {
        NeighborState state;
        state.initialized = true;
        state.last_sequence = sequence;
        state.last_seen_seconds = now_seconds;
        states_.emplace(neighbor, state);
        return ReplayDecision::Accepted;
    }

    NeighborState& state = iterator->second;
    const int64_t elapsed = now_seconds >= state.last_seen_seconds
                                 ? now_seconds - state.last_seen_seconds
                                 : 0;
    const bool timed_out = policy.silence_timeout_seconds >= 0 &&
                           elapsed > policy.silence_timeout_seconds;

    if (policy.reset_after_timeout && timed_out) {
        state.last_sequence = sequence;
        state.last_seen_seconds = now_seconds;
        return ReplayDecision::Accepted;
    }

    if (sequence == state.last_sequence) {
        return ReplayDecision::Duplicate;
    }

    if (sequence < state.last_sequence) {
        const bool wraps_from_max =
            state.last_sequence == std::numeric_limits<uint32_t>::max() && sequence == 0;
        const bool silent_restart_zero =
            timed_out && policy.accept_zero_after_timeout && sequence == 0;
        if (!wraps_from_max && !silent_restart_zero) {
            return ReplayDecision::Rollback;
        }
    }

    state.last_sequence = sequence;
    state.last_seen_seconds = now_seconds;
    return ReplayDecision::Accepted;
}

void ReplayStateMachine::reset(const NeighborKey& neighbor) {
    states_.erase(neighbor);
}

void ReplayStateMachine::reset_interface(const std::string& interface_name) {
    for (auto iterator = states_.begin(); iterator != states_.end();) {
        if (iterator->first.interface_name == interface_name) {
            iterator = states_.erase(iterator);
        } else {
            ++iterator;
        }
    }
}

size_t ReplayStateMachine::neighbor_count() const {
    return states_.size();
}

bool ReplayStateMachine::last_sequence(const NeighborKey& neighbor, uint32_t& sequence) const {
    const auto iterator = states_.find(neighbor);
    if (iterator == states_.end() || !iterator->second.initialized) {
        return false;
    }
    sequence = iterator->second.last_sequence;
    return true;
}

bool ReplayStateMachine::last_seen(const NeighborKey& neighbor, int64_t& timestamp) const {
    const auto iterator = states_.find(neighbor);
    if (iterator == states_.end() || !iterator->second.initialized) {
        return false;
    }
    timestamp = iterator->second.last_seen_seconds;
    return true;
}

}  // namespace ripauth
