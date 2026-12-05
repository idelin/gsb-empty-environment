#include "eigrpsec/neighbor.hpp"

#include <algorithm>
#include <sstream>
#include <utility>

namespace eigrpsec {

const char* neighborStateName(NeighborState state) {
    switch (state) {
        case NeighborState::Pending: return "Pending";
        case NeighborState::Up: return "Up";
        case NeighborState::Down: return "Down";
    }
    return "Unknown";
}

bool NeighborKey::operator<(const NeighborKey& other) const {
    if (!(source == other.source)) {
        return source < other.source;
    }
    if (asn != other.asn) {
        return asn < other.asn;
    }
    return vrid < other.vrid;
}

bool NeighborKey::operator==(const NeighborKey& other) const {
    return source == other.source && asn == other.asn && vrid == other.vrid;
}

std::string NeighborKey::toString() const {
    std::ostringstream stream;
    stream << source.toString() << " AS=" << asn << " VRID=" << vrid;
    return stream.str();
}

NeighborKey makeNeighborKey(const IpAddress& sourceAddress, uint16_t asn, uint16_t vrid) {
    return NeighborKey{sourceAddress, asn, vrid};
}

namespace {

RejectReason mapParseError(ParseErrorCode code) {
    switch (code) {
        case ParseErrorCode::None: return RejectReason::None;
        case ParseErrorCode::BadChecksum: return RejectReason::BadChecksum;
        case ParseErrorCode::DuplicateAuthenticationTlv:
            return RejectReason::DuplicateAuthentication;
        case ParseErrorCode::PacketTooShort:
        case ParseErrorCode::BadVersion:
        case ParseErrorCode::BadOpcode:
        case ParseErrorCode::TlvHeaderTruncated:
        case ParseErrorCode::TlvLengthTooSmall:
        case ParseErrorCode::TlvOverrun:
        case ParseErrorCode::TrailingBytes:
            return RejectReason::MalformedPacket;
    }
    return RejectReason::MalformedPacket;
}

} // namespace

AdjacencyGuard::AdjacencyGuard(GuardConfig config) : config_(std::move(config)) {}

NeighborContext& AdjacencyGuard::contextFor(const NeighborKey& key) {
    auto iterator = neighbors_.find(key);
    if (iterator == neighbors_.end()) {
        NeighborContext context;
        context.key = key;
        iterator = neighbors_.emplace(key, std::move(context)).first;
    }
    return iterator->second;
}

void AdjacencyGuard::recordRejection(NeighborContext& context, RejectReason reason,
                                     const std::string& detail, uint64_t nowMs) {
    context.rejectedPackets += 1;
    context.lastRejectReason = reason;
    context.lastRejectDetail = detail;
    context.lastRejectAtMs = nowMs;
    // Deliberately do NOT touch state, lastSeenMs or holdDeadlineMs:
    // unauthenticated/invalid packets must never refresh a hold timer or
    // trigger establishment/reset.
}

GuardDecision AdjacencyGuard::handlePacket(const std::vector<uint8_t>& packet,
                                           const IpAddress& sourceAddress,
                                           uint64_t nowMs) {
    return handlePacket(packet.data(), packet.size(), sourceAddress, nowMs);
}

GuardDecision AdjacencyGuard::handlePacket(const uint8_t* data, std::size_t length,
                                           const IpAddress& sourceAddress,
                                           uint64_t nowMs) {
    GuardDecision decision;

    // Best-effort identity key for packets too short to parse fully.
    uint16_t preliminaryAsn = length >= 20 ? readBe16(data + 18) : 0;
    uint16_t preliminaryVrid = length >= 20 ? readBe16(data + 16) : 0;
    NeighborKey key = makeNeighborKey(sourceAddress, preliminaryAsn, preliminaryVrid);
    decision.key = key;

    const ParseResult parsed = parseEigrpPacket(data, length, true);
    if (!parsed.valid) {
        if (parsed.packet.raw.size() >= kEigrpHeaderLength) {
            key = makeNeighborKey(sourceAddress,
                                  parsed.packet.header.autonomousSystem,
                                  parsed.packet.header.virtualRouterId);
            decision.key = key;
        }
        NeighborContext& context = contextFor(key);
        decision.stateBefore = context.state;
        decision.stateAfter = context.state;
        const RejectReason reason = mapParseError(parsed.error.code);
        recordRejection(context, reason, parsed.error.message, nowMs);
        decision.accepted = false;
        decision.reason = reason;
        decision.detail = parsed.error.message;
        decision.event = "rejected";
        return decision;
    }

    const ParsedPacket& packet = parsed.packet;
    key = makeNeighborKey(sourceAddress, packet.header.autonomousSystem,
                          packet.header.virtualRouterId);
    decision.key = key;
    NeighborContext& context = contextFor(key);
    decision.stateBefore = context.state;

    // Gate 1: mandatory HMAC-SHA256 authentication (includes anti-downgrade,
    // key-chain time window and constant-time digest verification).
    const AuthVerdict verdict =
        verifyAuthentication(packet, sourceAddress, keyChain_, nowMs, config_.authMode);
    if (!verdict.authenticated) {
        recordRejection(context, verdict.reason, verdict.detail, nowMs);
        decision.accepted = false;
        decision.reason = verdict.reason;
        decision.detail = verdict.detail;
        decision.stateAfter = context.state;
        decision.event = "rejected";
        return decision;
    }

    // Gate 2: AS Number and Virtual Router ID must match local configuration.
    if (packet.header.autonomousSystem != config_.localAsn) {
        std::ostringstream stream;
        stream << "packet AS " << packet.header.autonomousSystem
               << " does not match local AS " << config_.localAsn;
        const std::string detail = stream.str();
        recordRejection(context, RejectReason::AsMismatch, detail, nowMs);
        decision.reason = RejectReason::AsMismatch;
        decision.detail = detail;
        decision.stateAfter = context.state;
        decision.event = "rejected";
        return decision;
    }
    if (config_.requireVridMatch &&
        packet.header.virtualRouterId != config_.localVrid) {
        std::ostringstream stream;
        stream << "packet VRID " << packet.header.virtualRouterId
               << " does not match local VRID " << config_.localVrid;
        const std::string detail = stream.str();
        recordRejection(context, RejectReason::VridMismatch, detail, nowMs);
        decision.reason = RejectReason::VridMismatch;
        decision.detail = detail;
        decision.stateAfter = context.state;
        decision.event = "rejected";
        return decision;
    }

    // Gate 3: only now may semantic TLVs (K-values/Hold/Goodbye) be read.
    KValues parameters;
    std::string parametersError;
    const bool hasParameters = extractParameters(packet, parameters, parametersError);
    if (!hasParameters && !parametersError.empty()) {
        recordRejection(context, RejectReason::ParametersMalformed, parametersError, nowMs);
        decision.reason = RejectReason::ParametersMalformed;
        decision.detail = parametersError;
        decision.stateAfter = context.state;
        decision.event = "rejected";
        return decision;
    }

    const bool goodbyeMarker = hasParameters && parameters.isGoodbyeMarker();
    const bool goodbyeTrigger =
        packet.header.opcode == static_cast<uint8_t>(EigrpOpcode::Hello) && goodbyeMarker;
    const bool initTrigger = isInitUpdate(packet.header);

    // Gate 4: K1-K6 exact match for normal parameters. The all-0xFF encoding
    // is the explicit Cisco Goodbye termination marker and is handled before
    // the K-value comparison (legacy implementations misread it as K mismatch).
    if (hasParameters && !goodbyeMarker) {
        const std::vector<int> differences = parameters.differingKIndices(config_.localK);
        if (!differences.empty()) {
            std::ostringstream stream;
            stream << "K-value mismatch at";
            for (int index : differences) {
                stream << " K" << (index + 1)
                       << "(peer=" << static_cast<unsigned>(parameters.k[index])
                       << ",local=" << static_cast<unsigned>(config_.localK.k[index]) << ')';
            }
            const std::string detail = stream.str();
            recordRejection(context, RejectReason::KValueMismatch, detail, nowMs);
            decision.reason = RejectReason::KValueMismatch;
            decision.detail = detail;
            decision.stateAfter = context.state;
            decision.event = "rejected";
            return decision;
        }
    }

    // Gate 5: Sequence/Ack advancement for anti-replay/anti-flap.
    if (initTrigger || goodbyeTrigger) {
        if (context.triggerSequenceInitialized &&
            packet.header.sequence <= context.triggerSequenceHigh) {
            std::ostringstream stream;
            stream << (goodbyeTrigger ? "Goodbye" : "Init Update")
                   << " sequence " << packet.header.sequence
                   << " is not greater than accepted high-water mark "
                   << context.triggerSequenceHigh << " (stale replay)";
            const std::string detail = stream.str();
            recordRejection(context, RejectReason::StaleSequence, detail, nowMs);
            decision.reason = RejectReason::StaleSequence;
            decision.detail = detail;
            decision.stateAfter = context.state;
            decision.event = "replayed";
            return decision;
        }
        context.triggerSequenceHigh = packet.header.sequence;
        context.triggerSequenceInitialized = true;
    }

    if ((packet.header.flags & kFlagCr) != 0) {
        if (context.crSequenceInitialized &&
            packet.header.sequence <= context.crSequenceHigh) {
            std::ostringstream stream;
            stream << "CR-mode sequence " << packet.header.sequence
                   << " is not greater than accepted high-water mark "
                   << context.crSequenceHigh << " (stale replay)";
            const std::string detail = stream.str();
            recordRejection(context, RejectReason::StaleCrSequence, detail, nowMs);
            decision.reason = RejectReason::StaleCrSequence;
            decision.detail = detail;
            decision.stateAfter = context.state;
            decision.event = "replayed";
            return decision;
        }
        context.crSequenceHigh = packet.header.sequence;
        context.crSequenceInitialized = true;
    }

    if (packet.header.ack != 0 && context.ourSentSequenceHigh != 0 &&
        packet.header.ack > context.ourSentSequenceHigh) {
        std::ostringstream stream;
        stream << "incoming Ack " << packet.header.ack
               << " exceeds highest sequence sent by this router "
               << context.ourSentSequenceHigh;
        const std::string detail = stream.str();
        recordRejection(context, RejectReason::InvalidAck, detail, nowMs);
        decision.reason = RejectReason::InvalidAck;
        decision.detail = detail;
        decision.stateAfter = context.state;
        decision.event = "rejected";
        return decision;
    }

    // Commit accepted packet bookkeeping.
    context.acceptedPackets += 1;
    if (packet.header.sequence != 0) {
        context.lastPeerSequence = std::max(context.lastPeerSequence, packet.header.sequence);
    }
    context.lastPeerAck = std::max(context.lastPeerAck, packet.header.ack);
    if (verdict.auth.has_value()) {
        context.lastAuthKeySequence = verdict.auth->keySequence;
        context.authKeySequenceInitialized = true;
    }
    if (packet.header.opcode == static_cast<uint8_t>(EigrpOpcode::Update)) {
        context.routeUpdatePacketsAccepted += 1;
    }

    // Every authenticated, policy-accepted packet refreshes the Hold Timer.
    uint16_t holdSeconds = hasParameters ? parameters.holdTimeSeconds
                                         : context.lastHoldTimeSeconds;
    if (holdSeconds == 0 && !goodbyeMarker) {
        holdSeconds = config_.defaultHoldTimeSeconds;
    }
    context.lastSeenMs = nowMs;
    context.holdDeadlineMs = nowMs + static_cast<uint64_t>(holdSeconds) * 1000u;
    decision.timerRefreshed = true;

    std::string event;
    bool stateChanged = false;

    if (goodbyeTrigger) {
        context.state = NeighborState::Down;
        context.holdDeadlineMs = 0;
        context.stateChangedAtMs = nowMs;
        context.lastEvent = "Authenticated Goodbye received; adjacency torn down";
        event = "goodbye";
        stateChanged = decision.stateBefore != NeighborState::Down;
    } else if (context.state == NeighborState::Pending) {
        if (packet.header.opcode == static_cast<uint8_t>(EigrpOpcode::Hello) && hasParameters) {
            context.state = NeighborState::Up;
            context.peerK = parameters;
            context.lastHoldTimeSeconds = parameters.holdTimeSeconds;
            context.stateChangedAtMs = nowMs;
            context.lastEvent =
                "Adjacency established: authenticated Hello with matching K1-K6/AS/VRID";
            event = "established";
            stateChanged = true;
        } else {
            context.lastEvent =
                "Authenticated packet accepted from Pending neighbor; "
                "waiting for parameter-carrying Hello to establish";
            event = "accepted-pending";
        }
    } else if (context.state == NeighborState::Up) {
        if (hasParameters && !goodbyeMarker) {
            context.peerK = parameters;
            context.lastHoldTimeSeconds = parameters.holdTimeSeconds;
        }
        if (initTrigger) {
            event = "init-resync";
            context.lastEvent = "Authenticated Init Update accepted; neighbor resynchronizing";
        } else if (packet.header.opcode == static_cast<uint8_t>(EigrpOpcode::Hello)) {
            event = "maintained";
            context.lastEvent = "Authenticated Hello refreshed Hold Timer";
        } else {
            event = "accepted";
            context.lastEvent = "Authenticated control packet accepted";
        }
    } else { // Down
        if (packet.header.opcode == static_cast<uint8_t>(EigrpOpcode::Hello) &&
            hasParameters && !goodbyeMarker) {
            context.state = NeighborState::Up;
            context.peerK = parameters;
            context.lastHoldTimeSeconds = parameters.holdTimeSeconds;
            context.stateChangedAtMs = nowMs;
            context.lastEvent = "Adjacency re-established after Down";
            event = "re-established";
            stateChanged = true;
        } else {
            context.lastEvent = "Authenticated packet accepted while neighbor is Down";
            event = "accepted-from-down";
        }
    }

    decision.accepted = true;
    decision.reason = RejectReason::None;
    decision.detail = context.lastEvent;
    decision.event = event;
    decision.stateAfter = context.state;
    decision.stateChanged = stateChanged;
    return decision;
}

void AdjacencyGuard::noteOutgoingSequence(const NeighborKey& key, uint32_t sequence) {
    NeighborContext& context = contextFor(key);
    context.ourSentSequenceHigh = std::max(context.ourSentSequenceHigh, sequence);
}

std::size_t AdjacencyGuard::expireHoldTimers(uint64_t nowMs) {
    std::size_t expired = 0;
    for (auto& entry : neighbors_) {
        NeighborContext& context = entry.second;
        if (context.state == NeighborState::Up && context.holdDeadlineMs != 0 &&
            nowMs >= context.holdDeadlineMs) {
            context.state = NeighborState::Down;
            context.holdDeadlineMs = 0;
            context.stateChangedAtMs = nowMs;
            context.lastRejectReason = RejectReason::HoldTimerExpired;
            context.lastRejectDetail = "Hold Timer expired without an authenticated refresh";
            context.lastEvent = context.lastRejectDetail;
            ++expired;
        }
    }
    return expired;
}

const NeighborContext* AdjacencyGuard::findNeighbor(const NeighborKey& key) const {
    auto iterator = neighbors_.find(key);
    return iterator == neighbors_.end() ? nullptr : &iterator->second;
}

} // namespace eigrpsec
