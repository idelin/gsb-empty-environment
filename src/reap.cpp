#include "shim6/reap.hpp"

#include <utility>

namespace shim6 {

ReapEngine::ReapEngine(LocatorOwnershipCallback ownership, RandomSource& random,
                       Clock& clock)
    : ownership_(std::move(ownership)), random_(random), clock_(clock) {}

std::uint32_t ReapEngine::nextNonce() {
    for (int attempt = 0; attempt < 16; ++attempt) {
        std::uint32_t nonce = random_.nextU32();
        if (nonce != 0 && runtime_.sent.find(nonce) == runtime_.sent.end()) {
            return nonce;
        }
    }
    return static_cast<std::uint32_t>(clock_.nowSeconds() & 0xffffffffU) | 1U;
}

Status ReapEngine::validateProbePath(const Context& context, const ProbeEntry& entry) const {
    if (entry.source.isUnspecified() || entry.destination.isUnspecified()) {
        return Status::failure(ProtocolError::InvalidAddress, "Probe path contains unspecified address");
    }
    LocatorListOption source_list{context.peer_locators.generation, {entry.source}};
    Status source_status = ownership_(context.peer_ulid, source_list);
    if (!source_status.ok()) {
        return source_status;
    }
    LocatorListOption destination_list{context.local_locators.generation, {entry.destination}};
    Status destination_status = ownership_(context.local_ulid, destination_list);
    if (!destination_status.ok()) {
        return destination_status;
    }
    return Status::success();
}

Status ReapEngine::validateKeepaliveEnvelope(const Context& context,
                                             const PacketEnvelope& packet) const {
    if (!addressInLocatorList(packet.source, context.peer_locators)) {
        return Status::failure(ProtocolError::UnauthorizedLocator,
                               "Keepalive source is not an authorized peer locator");
    }
    if (!addressInLocatorList(packet.destination, context.local_locators)) {
        return Status::failure(ProtocolError::UnauthorizedLocator,
                               "Keepalive destination is not a local locator");
    }
    return Status::success();
}

Bytes ReapEngine::encodeProbeMessage(const Context& context,
                                     const ProbeContent& content) const {
    ShimMessage message;
    message.type = MessageType::Probe;
    message.context_tag = context.peer_tag;
    message.has_probe = true;
    message.probe = content;
    Result<Bytes> encoded = encodeMessage(message);
    if (!encoded.ok()) {
        return {};
    }
    return encoded.value();
}

Result<Bytes> ReapEngine::buildKeepalive(const Context& context) {
    if (context.phase != ContextPhase::Established) {
        return Result<Bytes>(ProtocolError::StateViolation, "Keepalive requires ESTABLISHED context");
    }
    ShimMessage message;
    message.type = MessageType::Keepalive;
    message.context_tag = context.peer_tag;
    message.reserved2 = 0;
    return encodeMessage(message);
}

Result<Bytes> ReapEngine::buildProbe(const Context& context, const Ipv6Address& source,
                                     const Ipv6Address& destination, std::uint32_t data) {
    if (context.phase != ContextPhase::Established) {
        return Result<Bytes>(ProtocolError::StateViolation, "Probe requires ESTABLISHED context");
    }
    ProbeEntry entry;
    entry.source = source;
    entry.destination = destination;
    entry.nonce = nextNonce();
    entry.data = data == 0 ? random_.nextU32() : data;

    Status path_status = validateProbePath(context, entry);
    if (!path_status.ok()) {
        return Result<Bytes>(path_status.error(), path_status.message());
    }

    runtime_.mode = ReapState::Exploring;
    runtime_.sent.emplace(entry.nonce,
                          SentProbeRecord{entry, clock_.nowSeconds(), false});
    runtime_.last_activity = clock_.nowSeconds();

    ProbeContent content;
    content.probes_sent = 1;
    content.probes_received = 0;
    content.state = ReapState::Exploring;
    content.sent.push_back(entry);

    ShimMessage message;
    message.type = MessageType::Probe;
    message.context_tag = context.peer_tag;
    message.has_probe = true;
    message.probe = content;
    return encodeMessage(message);
}

Status ReapEngine::handleKeepalive(Context& context, const PacketEnvelope& packet) {
    Result<ShimMessage> decoded = decodeMessage(packet.shim);
    if (!decoded.ok()) {
        return Status::failure(decoded.error(), decoded.message());
    }
    ShimMessage message = decoded.take();
    if (message.type != MessageType::Keepalive) {
        return Status::failure(ProtocolError::StateViolation, "expected Keepalive");
    }
    if (message.context_tag != context.local_tag) {
        return Status::failure(ProtocolError::ContextTagCollision,
                                "Keepalive Context Tag does not match local tag");
    }
    if (context.phase != ContextPhase::Established) {
        return Status::failure(ProtocolError::StateViolation, "context is not ESTABLISHED");
    }
    Status envelope_status = validateKeepaliveEnvelope(context, packet);
    if (!envelope_status.ok()) {
        return envelope_status;
    }
    context.last_activity = clock_.nowSeconds();
    runtime_.last_activity = context.last_activity;
    return Status::success();
}

Result<ReapReceiveOutcome> ReapEngine::handleProbe(Context& context,
                                                  const PacketEnvelope& packet) {
    Result<ShimMessage> decoded = decodeMessage(packet.shim);
    if (!decoded.ok()) {
        return Result<ReapReceiveOutcome>(decoded.error(), decoded.message());
    }
    ShimMessage message = decoded.take();
    if (message.type != MessageType::Probe) {
        return Result<ReapReceiveOutcome>(ProtocolError::StateViolation, "expected Probe");
    }
    if (message.context_tag != context.local_tag) {
        return Result<ReapReceiveOutcome>(ProtocolError::ContextTagCollision,
                                          "Probe Context Tag collided with another context");
    }
    if (context.phase != ContextPhase::Established) {
        return Result<ReapReceiveOutcome>(ProtocolError::StateViolation,
                                           "Probe before ESTABLISHED state");
    }
    if (!message.has_probe || message.probe.sent.empty()) {
        return Result<ReapReceiveOutcome>(ProtocolError::ProbeStateInvalid,
                                          "current sent Probe entry is mandatory");
    }
    const ProbeEntry& current = message.probe.sent.front();
    if (packet.source != current.source || packet.destination != current.destination) {
        return Result<ReapReceiveOutcome>(ProtocolError::PathSwitchRejected,
                                          "outer locator pair does not match Probe entry");
    }

    for (const ProbeEntry& entry : message.probe.sent) {
        Status path_status = validateProbePath(context, entry);
        if (!path_status.ok()) {
            return Result<ReapReceiveOutcome>(path_status.error(), path_status.message());
        }
        auto existing = runtime_.received.find(entry.nonce);
        if (existing != runtime_.received.end() && existing->second.entry != entry) {
            return Result<ReapReceiveOutcome>(ProtocolError::ProbeNonceMismatch,
                                              "Probe Nonce reused with different path");
        }
        runtime_.received.emplace(entry.nonce, ReceivedProbeRecord{entry, clock_.nowSeconds()});
    }

    std::uint32_t acknowledged_nonce = 0;
    for (const ProbeEntry& report : message.probe.received) {
        auto sent = runtime_.sent.find(report.nonce);
        if (sent == runtime_.sent.end()) {
            return Result<ReapReceiveOutcome>(ProtocolError::ProbeNonceMismatch,
                                              "Probe report references unknown local Nonce");
        }
        if (sent->second.entry.source != report.source ||
            sent->second.entry.destination != report.destination ||
            sent->second.entry.data != report.data) {
            return Result<ReapReceiveOutcome>(ProtocolError::ProbeNonceMismatch,
                                              "Probe report does not match sent record");
        }
        sent->second.reported_received = true;
        acknowledged_nonce = report.nonce;
    }

    bool completed = false;
    std::uint32_t completed_nonce = 0;
    for (auto& record : runtime_.sent) {
        if (!record.second.reported_received) {
            continue;
        }
        bool reverse_observed = false;
        for (const auto& received : runtime_.received) {
            const ProbeEntry& reverse = received.second.entry;
            if (reverse.source == record.second.entry.destination &&
                reverse.destination == record.second.entry.source) {
                reverse_observed = true;
                break;
            }
        }
        if (reverse_observed) {
            runtime_.mode = ReapState::Operational;
            runtime_.active_source = record.second.entry.source;
            runtime_.active_destination = record.second.entry.destination;
            completed = true;
            completed_nonce = record.first;
        }
    }

    return buildProbeReply(context, message, completed,
                           completed_nonce != 0 ? completed_nonce : acknowledged_nonce);
}

Result<ReapReceiveOutcome> ReapEngine::buildProbeReply(
    const Context& context, const ShimMessage& incoming, bool completed,
    std::uint32_t acknowledged_nonce) {
    const ProbeEntry& current = incoming.probe.sent.front();
    ProbeEntry reply_entry;
    reply_entry.source = current.destination;
    reply_entry.destination = current.source;
    reply_entry.nonce = nextNonce();
    reply_entry.data = random_.nextU32();

    Status path_status = validateProbePath(context, reply_entry);
    if (!path_status.ok()) {
        return Result<ReapReceiveOutcome>(path_status.error(), path_status.message());
    }

    if (runtime_.mode == ReapState::Operational && !completed) {
        runtime_.mode = ReapState::Exploring;
    }
    runtime_.sent.emplace(reply_entry.nonce,
                          SentProbeRecord{reply_entry, clock_.nowSeconds(), false});
    runtime_.last_activity = clock_.nowSeconds();

    ProbeContent outgoing;
    outgoing.probes_sent = 1;
    outgoing.sent.push_back(reply_entry);
    outgoing.probes_received = static_cast<std::uint8_t>(incoming.probe.sent.size());
    outgoing.received = incoming.probe.sent;
    outgoing.state = runtime_.mode;

    Bytes wire = encodeProbeMessage(context, outgoing);
    if (wire.empty()) {
        return Result<ReapReceiveOutcome>(ProtocolError::InvalidLength,
                                            "failed to encode REAP Probe reply");
    }

    ReapReceiveOutcome outcome;
    outcome.reply = std::move(wire);
    outcome.envelope.source = reply_entry.source;
    outcome.envelope.destination = reply_entry.destination;
    outcome.envelope.shim = outcome.reply;
    outcome.path_switch_completed = completed;
    outcome.acknowledged_nonce = acknowledged_nonce;
    outcome.state = runtime_.mode;
    return outcome;
}

} // namespace shim6
