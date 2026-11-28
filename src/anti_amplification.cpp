#include "quic_gateway/anti_amplification.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>

namespace quic_gateway {

bool PeerKey::operator==(const PeerKey& other) const noexcept {
    return endpoint == other.endpoint && dcid == other.dcid;
}

bool PeerKeyLess::operator()(const PeerKey& lhs,
                             const PeerKey& rhs) const noexcept {
    const std::uint8_t lhs_family =
        static_cast<std::uint8_t>(lhs.endpoint.family);
    const std::uint8_t rhs_family =
        static_cast<std::uint8_t>(rhs.endpoint.family);
    if (lhs_family != rhs_family) {
        return lhs_family < rhs_family;
    }

    const std::size_t address_size = lhs.endpoint.address_size();
    for (std::size_t i = 0; i < address_size; ++i) {
        if (lhs.endpoint.address[i] != rhs.endpoint.address[i]) {
            return lhs.endpoint.address[i] < rhs.endpoint.address[i];
        }
    }
    if (lhs.endpoint.port != rhs.endpoint.port) {
        return lhs.endpoint.port < rhs.endpoint.port;
    }

    if (lhs.dcid.size() != rhs.dcid.size()) {
        return lhs.dcid.size() < rhs.dcid.size();
    }
    for (std::size_t i = 0; i < lhs.dcid.size(); ++i) {
        if (lhs.dcid.data()[i] != rhs.dcid.data()[i]) {
            return lhs.dcid.data()[i] < rhs.dcid.data()[i];
        }
    }
    return false;
}

std::uint64_t AntiAmplification::saturating_add(
    std::uint64_t lhs, std::uint64_t rhs) noexcept {
    if (rhs > std::numeric_limits<std::uint64_t>::max() - lhs) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return lhs + rhs;
}

std::uint64_t AntiAmplification::budget_for(
    std::uint64_t received_bytes) noexcept {
    constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
    if (received_bytes > kMax / kBudgetMultiplier) {
        return kMax;
    }
    return received_bytes * kBudgetMultiplier;
}

std::uint64_t AntiAmplification::remaining_for(
    const PeerState& state) noexcept {
    if (state.verified) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    const std::uint64_t budget = budget_for(state.received_bytes);
    if (state.sent_bytes >= budget) {
        return 0;
    }
    return budget - state.sent_bytes;
}

bool AntiAmplification::record_received(const Endpoint& source,
                                        const ConnectionId& dcid,
                                        std::size_t bytes) {
    if (!source.valid()) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    PeerState& state = peers_[PeerKey{source, dcid}];
    state.received_bytes = saturating_add(
        state.received_bytes, static_cast<std::uint64_t>(bytes));
    return true;
}

SendDecision AntiAmplification::request_send(const Endpoint& source,
                                              const ConnectionId& dcid,
                                              std::size_t bytes) {
    SendDecision decision;
    decision.requested_bytes = static_cast<std::uint64_t>(bytes);

    std::lock_guard<std::mutex> lock(mutex_);
    const auto peer = peers_.find(PeerKey{source, dcid});
    if (peer == peers_.end()) {
        return decision;
    }

    PeerState& state = peer->second;
    decision.received_bytes = state.received_bytes;
    decision.sent_bytes = state.sent_bytes;
    decision.source_verified = state.verified;

    if (state.verified) {
        decision.budget_bytes = std::numeric_limits<std::uint64_t>::max();
        decision.allowed = true;
        state.sent_bytes = saturating_add(state.sent_bytes,
                                          decision.requested_bytes);
        decision.sent_bytes = state.sent_bytes;
        decision.remaining_bytes = std::numeric_limits<std::uint64_t>::max();
        return decision;
    }

    const std::uint64_t budget = budget_for(state.received_bytes);
    decision.budget_bytes = budget;
    const std::uint64_t remaining = remaining_for(state);
    decision.remaining_bytes = remaining;

    if (decision.requested_bytes > remaining) {
        return decision;
    }

    state.sent_bytes = saturating_add(state.sent_bytes,
                                      decision.requested_bytes);
    decision.sent_bytes = state.sent_bytes;
    decision.allowed = true;
    decision.remaining_bytes = budget - state.sent_bytes;
    return decision;
}

bool AntiAmplification::mark_source_verified(
    const Endpoint& source, const ConnectionId& dcid) {
    if (!source.valid()) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const auto peer = peers_.find(PeerKey{source, dcid});
    if (peer == peers_.end()) {
        return false;
    }
    peer->second.verified = true;
    return true;
}

std::optional<AmplificationSnapshot> AntiAmplification::snapshot(
    const Endpoint& source, const ConnectionId& dcid) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto peer = peers_.find(PeerKey{source, dcid});
    if (peer == peers_.end()) {
        return std::nullopt;
    }

    AmplificationSnapshot snapshot_value;
    snapshot_value.received_bytes = peer->second.received_bytes;
    snapshot_value.sent_bytes = peer->second.sent_bytes;
    snapshot_value.source_verified = peer->second.verified;
    snapshot_value.budget_bytes =
        peer->second.verified
            ? std::numeric_limits<std::uint64_t>::max()
            : budget_for(peer->second.received_bytes);
    snapshot_value.remaining_bytes = remaining_for(peer->second);
    return snapshot_value;
}

bool AntiAmplification::erase_peer(const Endpoint& source,
                                   const ConnectionId& dcid) {
    std::lock_guard<std::mutex> lock(mutex_);
    return peers_.erase(PeerKey{source, dcid}) != 0U;
}

void AntiAmplification::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    peers_.clear();
}

std::size_t AntiAmplification::peer_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return peers_.size();
}

}  // namespace quic_gateway
