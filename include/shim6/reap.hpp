#pragma once

#include <cstdint>
#include <map>

#include "shim6/context.hpp"
#include "shim6/random.hpp"

namespace shim6 {

struct SentProbeRecord {
    ProbeEntry entry;
    std::uint64_t sent_at = 0;
    bool reported_received = false;
};

struct ReceivedProbeRecord {
    ProbeEntry entry;
    std::uint64_t received_at = 0;
};

struct ReapRuntime {
    ReapState mode = ReapState::Operational;
    std::map<std::uint32_t, SentProbeRecord> sent;
    std::map<std::uint32_t, ReceivedProbeRecord> received;
    Ipv6Address active_source;
    Ipv6Address active_destination;
    std::uint64_t last_activity = 0;
};

struct ReapReceiveOutcome {
    Bytes reply;
    PacketEnvelope envelope;
    bool path_switch_completed = false;
    std::uint32_t acknowledged_nonce = 0;
    ReapState state = ReapState::Operational;
};

class ReapEngine {
public:
    ReapEngine(LocatorOwnershipCallback ownership, RandomSource& random, Clock& clock);

    Result<Bytes> buildKeepalive(const Context& context);
    Result<Bytes> buildProbe(const Context& context, const Ipv6Address& source,
                             const Ipv6Address& destination, std::uint32_t data = 0);

    Status handleKeepalive(Context& context, const PacketEnvelope& packet);
    Result<ReapReceiveOutcome> handleProbe(Context& context, const PacketEnvelope& packet);

    ReapRuntime& runtime() { return runtime_; }
    const ReapRuntime& runtime() const { return runtime_; }

private:
    std::uint32_t nextNonce();
    Status validateProbePath(const Context& context, const ProbeEntry& entry) const;
    Status validateKeepaliveEnvelope(const Context& context,
                                      const PacketEnvelope& packet) const;
    Bytes encodeProbeMessage(const Context& context, const ProbeContent& content) const;
    Result<ReapReceiveOutcome> buildProbeReply(const Context& context,
                                               const ShimMessage& incoming,
                                               bool completed,
                                               std::uint32_t acknowledged_nonce);

    LocatorOwnershipCallback ownership_;
    RandomSource& random_;
    Clock& clock_;
    ReapRuntime runtime_;
};

} // namespace shim6
