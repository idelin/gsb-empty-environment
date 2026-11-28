#ifndef QUIC_GATEWAY_ANTI_AMPLIFICATION_HPP
#define QUIC_GATEWAY_ANTI_AMPLIFICATION_HPP

#include "quic_gateway/common.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>

namespace quic_gateway {

struct PeerKey {
    Endpoint endpoint;
    ConnectionId dcid;

    bool operator==(const PeerKey& other) const noexcept;
    bool operator!=(const PeerKey& other) const noexcept {
        return !(*this == other);
    }
};

struct PeerKeyLess {
    bool operator()(const PeerKey& lhs, const PeerKey& rhs) const noexcept;
};

struct AmplificationSnapshot {
    std::uint64_t received_bytes = 0;
    std::uint64_t sent_bytes = 0;
    std::uint64_t budget_bytes = 0;
    std::uint64_t remaining_bytes = 0;
    bool source_verified = false;
};

struct SendDecision {
    bool allowed = false;
    std::uint64_t requested_bytes = 0;
    std::uint64_t received_bytes = 0;
    std::uint64_t sent_bytes = 0;
    std::uint64_t budget_bytes = 0;
    std::uint64_t remaining_bytes = 0;
    bool source_verified = false;
};

class AntiAmplification {
public:
    static constexpr std::uint64_t kBudgetMultiplier = 3;

    AntiAmplification() = default;
    AntiAmplification(const AntiAmplification&) = delete;
    AntiAmplification& operator=(const AntiAmplification&) = delete;

    bool record_received(const Endpoint& source, const ConnectionId& dcid,
                         std::size_t bytes);

    SendDecision request_send(const Endpoint& source,
                              const ConnectionId& dcid,
                              std::size_t bytes);

    bool mark_source_verified(const Endpoint& source,
                              const ConnectionId& dcid);

    std::optional<AmplificationSnapshot> snapshot(
        const Endpoint& source, const ConnectionId& dcid) const;

    bool erase_peer(const Endpoint& source, const ConnectionId& dcid);
    void clear();
    std::size_t peer_count() const;

private:
    struct PeerState {
        std::uint64_t received_bytes = 0;
        std::uint64_t sent_bytes = 0;
        bool verified = false;
    };

    static std::uint64_t saturating_add(std::uint64_t lhs,
                                        std::uint64_t rhs) noexcept;
    static std::uint64_t budget_for(std::uint64_t received_bytes) noexcept;
    static std::uint64_t remaining_for(const PeerState& state) noexcept;

    mutable std::mutex mutex_;
    std::map<PeerKey, PeerState, PeerKeyLess> peers_;
};

}  // namespace quic_gateway

#endif
