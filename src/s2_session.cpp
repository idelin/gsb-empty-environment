#include "s2/s2_session.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace s2 {

namespace {

bool isValidUnicastNode(std::uint8_t node) {
    return node != 0 && node != kZWaveBroadcastNode;
}

S2AadInput makeAadInput(const ParsedS2Frame& frame) {
    S2AadInput input;
    input.sender_node_id = frame.header.source_node;
    input.receiver_node_id = frame.header.destination_node;
    input.home_id = frame.header.home_id;
    input.message_length = frame.header.message_length;
    input.sequence_number = frame.header.sequence;
    input.key_bits = frame.extension.key_bits;
    input.kind = frame.header.kind;
    input.extension_bytes = ByteSpan(frame.extension_bytes);
    return input;
}

}  // namespace

S2Endpoint::S2Endpoint(S2EndpointConfig config) : config_(std::move(config)) {
    if (config_.sequence_window_size == 0) {
        config_.sequence_window_size = 32;
    }
}

S2Status S2Endpoint::setKey(SecurityLevel level, const Aes128Key& key) {
    const std::size_t index = static_cast<std::size_t>(level);
    if (index >= keys_.size()) {
        return S2Status::InvalidArgument;
    }
    keys_[index] = key;
    key_configured_[index] = true;
    return S2Status::Ok;
}

bool S2Endpoint::hasKey(SecurityLevel level) const {
    const std::size_t index = static_cast<std::size_t>(level);
    return index < key_configured_.size() && key_configured_[index];
}

void S2Endpoint::setRequiredLevel(SecurityLevel level) {
    config_.required_level = level;
}

SecurityLevel S2Endpoint::requiredLevel() const {
    return config_.required_level;
}

S2Status S2Endpoint::raiseRequiredLevel(SecurityLevel level) {
    if (securityLevelRank(level) < securityLevelRank(config_.required_level)) {
        return S2Status::LevelDowngrade;
    }
    config_.required_level = level;
    return S2Status::Ok;
}

S2Endpoint::UnicastSession* S2Endpoint::findUnicast(std::uint8_t sender,
                                                   std::uint8_t receiver) {
    auto iterator = unicast_sessions_.find(NodePair{sender, receiver});
    return iterator == unicast_sessions_.end() ? nullptr : &iterator->second;
}

S2Endpoint::MulticastSession* S2Endpoint::findMulticast(std::uint8_t owner,
                                                      std::uint8_t group) {
    auto iterator = multicast_sessions_.find(NodePair{owner, group});
    return iterator == multicast_sessions_.end() ? nullptr : &iterator->second;
}

ByteVector S2Endpoint::buildSpanSeed(std::uint8_t sender, std::uint8_t receiver,
                                      const SpanEntropy& span, SecurityLevel level) const {
    ByteVector seed(32, 0);
    std::memcpy(seed.data(), span.data(), kSpanEntropySize);
    storeBe32(seed.data() + 16, config_.home_id);
    seed[20] = sender;
    seed[21] = receiver;
    seed[22] = static_cast<Byte>(level);
    std::memcpy(seed.data() + 23, "S2-SPAN-1", 9);
    return seed;
}

ByteVector S2Endpoint::buildMpanSeed(std::uint8_t owner, std::uint8_t group,
                                     const MpanInnerState& state,
                                     SecurityLevel level) const {
    ByteVector seed(32, 0);
    std::memcpy(seed.data(), state.data(), kMpanInnerStateSize);
    storeBe32(seed.data() + 16, config_.home_id);
    seed[20] = owner;
    seed[21] = group;
    seed[22] = static_cast<Byte>(level);
    std::memcpy(seed.data() + 23, "S2-MPAN-1", 9);
    return seed;
}

S2Status S2Endpoint::seedSpanDrbg(UnicastSession& session, SecurityLevel level) {
    ByteVector seed = buildSpanSeed(session.sender, session.receiver, session.span, level);
    return session.drbg.instantiate(ByteSpan(seed));
}

S2Status S2Endpoint::seedMpanDrbg(MulticastSession& session, SecurityLevel level) {
    ByteVector seed = buildMpanSeed(session.owner, session.group, session.mpan, level);
    return session.drbg.instantiate(ByteSpan(seed));
}

S2Status S2Endpoint::selectKey(SecurityLevel level, Aes128Key& key) const {
    const std::size_t index = static_cast<std::size_t>(level);
    if (index >= keys_.size() || !key_configured_[index]) {
        return S2Status::KeyNotConfigured;
    }
    key = keys_[index];
    return S2Status::Ok;
}

S2Status S2Endpoint::checkLevelPolicy(SecurityLevel candidate,
                                     SecurityLevel high_water) const {
    if (securityLevelRank(candidate) < securityLevelRank(config_.required_level) ||
        securityLevelRank(candidate) < securityLevelRank(high_water)) {
        return S2Status::LevelDowngrade;
    }
    return S2Status::Ok;
}

S2Status S2Endpoint::startUnicastSpan(std::uint8_t sender, std::uint8_t receiver) {
    if (!isValidUnicastNode(sender) || !isValidUnicastNode(receiver)) {
        return S2Status::InvalidArgument;
    }
    UnicastSession* session = findUnicast(sender, receiver);
    if (session == nullptr) {
        session = &unicast_sessions_[NodePair{sender, receiver}];
        session->sender = sender;
        session->receiver = receiver;
        session->rx_window = SequenceWindow8(config_.sequence_window_size);
    }
    if (session->span_state == SpanState::SpanEstablished) {
        return S2Status::SpanStateInvalid;
    }
    session->span_state = SpanState::WaitNonceReport;
    return S2Status::Ok;
}

S2Status S2Endpoint::completeUnicastSpan(std::uint8_t sender, std::uint8_t receiver,
                                         const SpanEntropy& span, SecurityLevel level) {
    UnicastSession* session = findUnicast(sender, receiver);
    if (session == nullptr) {
        return S2Status::UnknownSession;
    }
    if (session->span_state != SpanState::WaitNonceReport) {
        return S2Status::SpanStateInvalid;
    }
    session->span = span;
    session->high_water = static_cast<SecurityLevel>(
        std::max(securityLevelRank(session->high_water), securityLevelRank(level)));
    S2Status status = seedSpanDrbg(*session, level);
    if (status != S2Status::Ok) {
        return status;
    }
    session->span_state = SpanState::SpanEstablished;
    session->rx_window.reset();
    ++session->generation;
    return S2Status::Ok;
}

S2Status S2Endpoint::installUnicastSpan(std::uint8_t sender, std::uint8_t receiver,
                                         const SpanEntropy& span, SecurityLevel level) {
    if (!isValidUnicastNode(sender) || !isValidUnicastNode(receiver)) {
        return S2Status::InvalidArgument;
    }
    UnicastSession& session = unicast_sessions_[NodePair{sender, receiver}];
    session.sender = sender;
    session.receiver = receiver;
    session.span = span;
    session.high_water = static_cast<SecurityLevel>(
        std::max(securityLevelRank(session.high_water), securityLevelRank(level)));
    session.rx_window = SequenceWindow8(config_.sequence_window_size);
    session.rx_window.reset();
    S2Status status = seedSpanDrbg(session, level);
    if (status != S2Status::Ok) {
        return status;
    }
    session.span_state = SpanState::SpanEstablished;
    ++session.generation;
    return S2Status::Ok;
}

S2Status S2Endpoint::restartUnicastSpan(std::uint8_t sender, std::uint8_t receiver) {
    UnicastSession* session = findUnicast(sender, receiver);
    if (session == nullptr) {
        return S2Status::UnknownSession;
    }
    session->span_state = SpanState::WaitNonceReport;
    return S2Status::Ok;
}

S2Status S2Endpoint::clearUnicastSpan(std::uint8_t sender, std::uint8_t receiver) {
    unicast_sessions_.erase(NodePair{sender, receiver});
    return S2Status::Ok;
}

SpanState S2Endpoint::unicastSpanState(std::uint8_t sender,
                                       std::uint8_t receiver) const {
    auto iterator = unicast_sessions_.find(NodePair{sender, receiver});
    return iterator == unicast_sessions_.end() ? SpanState::NoSpan
                                                 : iterator->second.span_state;
}

void S2Endpoint::setUnicastTxSequence(std::uint8_t sender, std::uint8_t receiver,
                                       std::uint8_t sequence) {
    UnicastSession* session = findUnicast(sender, receiver);
    if (session != nullptr) {
        session->tx_sequence = sequence;
    }
}

std::uint8_t S2Endpoint::unicastTxSequence(std::uint8_t sender,
                                           std::uint8_t receiver) const {
    auto iterator = unicast_sessions_.find(NodePair{sender, receiver});
    return iterator == unicast_sessions_.end() ? 0 : iterator->second.tx_sequence;
}

S2Status S2Endpoint::installMpan(std::uint8_t owner, std::uint8_t group,
                                 const MpanInnerState& state, SecurityLevel level) {
    if (!isValidUnicastNode(owner)) {
        return S2Status::InvalidArgument;
    }
    MulticastSession& session = multicast_sessions_[NodePair{owner, group}];
    session.owner = owner;
    session.group = group;
    session.mpan = state;
    session.high_water = static_cast<SecurityLevel>(
        std::max(securityLevelRank(session.high_water), securityLevelRank(level)));
    session.rx_window = SequenceWindow8(config_.sequence_window_size);
    session.rx_window.reset();
    S2Status status = seedMpanDrbg(session, level);
    if (status != S2Status::Ok) {
        return status;
    }
    session.mpan_state = MpanState::Established;
    session.mos_pending = false;
    ++session.generation;
    return S2Status::Ok;
}

S2Status S2Endpoint::beginMpanRenegotiation(std::uint8_t owner, std::uint8_t group) {
    MulticastSession* session = findMulticast(owner, group);
    if (session == nullptr) {
        return S2Status::UnknownSession;
    }
    session->mpan_state = MpanState::Synchronizing;
    session->mos_pending = true;
    return S2Status::Ok;
}

S2Status S2Endpoint::completeMpanRenegotiation(std::uint8_t owner, std::uint8_t group,
                                              const MpanInnerState& state,
                                              SecurityLevel level) {
    MulticastSession* session = findMulticast(owner, group);
    if (session == nullptr) {
        return S2Status::UnknownSession;
    }
    if (session->mpan_state != MpanState::Synchronizing) {
        return S2Status::MpanStateInvalid;
    }
    session->mpan = state;
    session->high_water = static_cast<SecurityLevel>(
        std::max(securityLevelRank(session->high_water), securityLevelRank(level)));
    S2Status status = seedMpanDrbg(*session, level);
    if (status != S2Status::Ok) {
        return status;
    }
    session->mpan_state = MpanState::Established;
    session->mos_pending = false;
    session->rx_window.reset();
    ++session->generation;
    return S2Status::Ok;
}

MpanState S2Endpoint::mpanState(std::uint8_t owner, std::uint8_t group) const {
    auto iterator = multicast_sessions_.find(NodePair{owner, group});
    return iterator == multicast_sessions_.end() ? MpanState::Absent
                                                 : iterator->second.mpan_state;
}

void S2Endpoint::setMulticastTxSequence(std::uint8_t owner, std::uint8_t group,
                                        std::uint8_t sequence) {
    MulticastSession* session = findMulticast(owner, group);
    if (session != nullptr) {
        session->tx_sequence = sequence;
    }
}

std::uint8_t S2Endpoint::multicastTxSequence(std::uint8_t owner,
                                             std::uint8_t group) const {
    auto iterator = multicast_sessions_.find(NodePair{owner, group});
    return iterator == multicast_sessions_.end() ? 0 : iterator->second.tx_sequence;
}

bool S2Endpoint::unicastDiagnostics(std::uint8_t sender, std::uint8_t receiver,
                                    UnicastDiagnostics& diagnostics) const {
    auto iterator = unicast_sessions_.find(NodePair{sender, receiver});
    if (iterator == unicast_sessions_.end()) {
        return false;
    }
    const UnicastSession& session = iterator->second;
    const SequenceWindow8::Snapshot window = session.rx_window.snapshot();
    diagnostics = UnicastDiagnostics{};
    diagnostics.state = session.span_state;
    diagnostics.high_water = session.high_water;
    diagnostics.tx_sequence = session.tx_sequence;
    diagnostics.rx_newest = window.newest;
    diagnostics.rx_bitmap = window.bitmap;
    diagnostics.drbg_ready = session.drbg.instantiated();
    return true;
}

bool S2Endpoint::multicastDiagnostics(std::uint8_t owner, std::uint8_t group,
                                     MulticastDiagnostics& diagnostics) const {
    auto iterator = multicast_sessions_.find(NodePair{owner, group});
    if (iterator == multicast_sessions_.end()) {
        return false;
    }
    const MulticastSession& session = iterator->second;
    const SequenceWindow8::Snapshot window = session.rx_window.snapshot();
    diagnostics = MulticastDiagnostics{};
    diagnostics.state = session.mpan_state;
    diagnostics.high_water = session.high_water;
    diagnostics.tx_sequence = session.tx_sequence;
    diagnostics.rx_newest = window.newest;
    diagnostics.rx_bitmap = window.bitmap;
    diagnostics.drbg_ready = session.drbg.instantiated();
    diagnostics.mos_pending = session.mos_pending;
    diagnostics.generation = session.generation;
    return true;
}

S2Status S2Endpoint::sealUnicast(std::uint8_t peer, SecurityLevel level,
                                  ByteSpan plaintext, ByteVector& wire,
                                  std::uint8_t* used_sequence) {
    return sealUnicastInternal(peer, level, nullptr, plaintext, wire, used_sequence);
}

S2Status S2Endpoint::sealUnicastResync(std::uint8_t peer, SecurityLevel level,
                                      const SpanEntropy& new_span, ByteSpan plaintext,
                                      ByteVector& wire, std::uint8_t* used_sequence) {
    return sealUnicastInternal(peer, level, &new_span, plaintext, wire, used_sequence);
}

S2Status S2Endpoint::sealUnicastInternal(std::uint8_t peer, SecurityLevel level,
                                         const SpanEntropy* resync_span,
                                         ByteSpan plaintext, ByteVector& wire,
                                         std::uint8_t* used_sequence) {
    if (!isValidUnicastNode(config_.local_node) || !isValidUnicastNode(peer)) {
        return S2Status::InvalidArgument;
    }
    UnicastSession* session = findUnicast(config_.local_node, peer);
    if (session == nullptr) {
        return S2Status::UnknownSession;
    }
    Aes128Key key{};
    S2Status status = selectKey(level, key);
    if (status != S2Status::Ok) {
        return status;
    }

    const bool resynchronizing = resync_span != nullptr;
    if (!resynchronizing &&
        (session->span_state != SpanState::SpanEstablished || !session->drbg.instantiated())) {
        return S2Status::SpanNotEstablished;
    }

    S2Extension extension;
    extension.key_bits = securityKeyMask(level);
    CtrDrbgAes128 candidate_drbg;
    CtrDrbgAes128* nonce_drbg = &session->drbg;
    CtrDrbgAes128::State drbg_snapshot = session->drbg.snapshot();

    if (resynchronizing) {
        extension.has_span = true;
        extension.span = *resync_span;
        ByteVector seed = buildSpanSeed(config_.local_node, peer, *resync_span, level);
        status = candidate_drbg.instantiate(ByteSpan(seed));
        if (status != S2Status::Ok) {
            return status;
        }
        nonce_drbg = &candidate_drbg;
    }

    ByteVector extension_bytes;
    status = encodeS2Extension(extension, extension_bytes);
    if (status != S2Status::Ok) {
        return status;
    }

    const std::uint8_t sequence = session->tx_sequence;
    CcmNonce nonce{};
    status = nonce_drbg->generate(nonce.data(), nonce.size());
    if (status != S2Status::Ok) {
        session->drbg.restore(drbg_snapshot);
        return S2Status::DrbgFailure;
    }

    S2FrameHeader header;
    header.kind = FrameKind::Unicast;
    header.home_id = config_.home_id;
    header.source_node = config_.local_node;
    header.destination_node = peer;
    header.sequence = sequence;
    header.message_length = static_cast<std::uint16_t>(plaintext.size());

    S2AadInput aad_input;
    aad_input.sender_node_id = header.source_node;
    aad_input.receiver_node_id = header.destination_node;
    aad_input.home_id = header.home_id;
    aad_input.message_length = header.message_length;
    aad_input.sequence_number = header.sequence;
    aad_input.key_bits = extension.key_bits;
    aad_input.kind = header.kind;
    aad_input.extension_bytes = ByteSpan(extension_bytes);
    ByteVector aad = encodeS2Aad(aad_input);

    ByteVector ciphertext;
    CcmTag tag{};
    status = ccmSeal(key, nonce, ByteSpan(aad), plaintext, ciphertext, tag);
    if (status != S2Status::Ok) {
        session->drbg.restore(drbg_snapshot);
        return status;
    }

    status = encodeS2Frame(header, ByteSpan(extension_bytes), ByteSpan(ciphertext), tag, wire);
    if (status != S2Status::Ok) {
        session->drbg.restore(drbg_snapshot);
        return status;
    }

    session->tx_sequence = static_cast<std::uint8_t>(sequence + 1);
    if (resynchronizing) {
        session->span = *resync_span;
        session->drbg = candidate_drbg;
        session->span_state = SpanState::SpanEstablished;
        ++session->generation;
    }
    if (used_sequence != nullptr) {
        *used_sequence = sequence;
    }
    return S2Status::Ok;
}

S2Status S2Endpoint::sealMulticast(std::uint8_t group, SecurityLevel level,
                                   ByteSpan plaintext, ByteVector& wire,
                                   const MulticastSealOptions& options,
                                   std::uint8_t* used_sequence) {
    if (!isValidUnicastNode(config_.local_node)) {
        return S2Status::InvalidArgument;
    }
    if (options.new_mpan.has_value() && options.new_mpan->group_id != group) {
        return S2Status::InvalidArgument;
    }
    MulticastSession* session = findMulticast(config_.local_node, group);
    if (session == nullptr) {
        return S2Status::UnknownSession;
    }
    Aes128Key key{};
    S2Status status = selectKey(level, key);
    if (status != S2Status::Ok) {
        return status;
    }

    const bool resynchronizing = options.new_mpan.has_value();
    if (!resynchronizing &&
        (session->mpan_state != MpanState::Established || !session->drbg.instantiated())) {
        return S2Status::MpanNotEstablished;
    }

    S2Extension extension;
    extension.key_bits = securityKeyMask(level);
    extension.has_mgrp = true;
    extension.mgrp = group;

    CtrDrbgAes128 candidate_drbg;
    CtrDrbgAes128* nonce_drbg = &session->drbg;
    CtrDrbgAes128::State drbg_snapshot = session->drbg.snapshot();

    if (resynchronizing) {
        extension.has_mpan = true;
        extension.mpan = *options.new_mpan;
        ByteVector seed = buildMpanSeed(config_.local_node, group,
                                         options.new_mpan->inner_state, level);
        status = candidate_drbg.instantiate(ByteSpan(seed));
        if (status != S2Status::Ok) {
            return status;
        }
        nonce_drbg = &candidate_drbg;
    }
    if (options.mos) {
        extension.has_mos = true;
        extension.mos_value = 1;
    }

    ByteVector extension_bytes;
    status = encodeS2Extension(extension, extension_bytes);
    if (status != S2Status::Ok) {
        return status;
    }

    const std::uint8_t sequence = session->tx_sequence;
    CcmNonce nonce{};
    status = nonce_drbg->generate(nonce.data(), nonce.size());
    if (status != S2Status::Ok) {
        session->drbg.restore(drbg_snapshot);
        return S2Status::DrbgFailure;
    }

    S2FrameHeader header;
    header.kind = FrameKind::Multicast;
    header.home_id = config_.home_id;
    header.source_node = config_.local_node;
    header.destination_node = kZWaveBroadcastNode;
    header.sequence = sequence;
    header.message_length = static_cast<std::uint16_t>(plaintext.size());

    S2AadInput aad_input;
    aad_input.sender_node_id = header.source_node;
    aad_input.receiver_node_id = header.destination_node;
    aad_input.home_id = header.home_id;
    aad_input.message_length = header.message_length;
    aad_input.sequence_number = header.sequence;
    aad_input.key_bits = extension.key_bits;
    aad_input.kind = header.kind;
    aad_input.extension_bytes = ByteSpan(extension_bytes);
    ByteVector aad = encodeS2Aad(aad_input);

    ByteVector ciphertext;
    CcmTag tag{};
    status = ccmSeal(key, nonce, ByteSpan(aad), plaintext, ciphertext, tag);
    if (status != S2Status::Ok) {
        session->drbg.restore(drbg_snapshot);
        return status;
    }

    status = encodeS2Frame(header, ByteSpan(extension_bytes), ByteSpan(ciphertext), tag, wire);
    if (status != S2Status::Ok) {
        session->drbg.restore(drbg_snapshot);
        return status;
    }

    session->tx_sequence = static_cast<std::uint8_t>(sequence + 1);
    if (resynchronizing) {
        session->mpan = options.new_mpan->inner_state;
        session->drbg = candidate_drbg;
        session->mpan_state = MpanState::Established;
        session->mos_pending = false;
        ++session->generation;
    } else if (options.mos) {
        session->mos_pending = true;
    }
    if (used_sequence != nullptr) {
        *used_sequence = sequence;
    }
    return S2Status::Ok;
}

S2Status S2Endpoint::openFrame(ByteSpan wire, ByteVector& plaintext, S2FrameInfo* info) {
    ParsedS2Frame frame;
    S2Status status = parseS2Frame(wire, frame);
    if (status != S2Status::Ok) {
        return status;
    }
    if (frame.header.home_id != config_.home_id) {
        return S2Status::HomeIdMismatch;
    }

    if (frame.header.kind == FrameKind::Unicast) {
        if (frame.header.destination_node != config_.local_node) {
            return S2Status::NodeMismatch;
        }
        return openUnicast(frame, plaintext, info);
    }

    if (frame.header.destination_node != kZWaveBroadcastNode) {
        return S2Status::NodeMismatch;
    }
    std::uint8_t group = 0;
    if (frame.extension.has_mgrp) {
        group = frame.extension.mgrp;
    } else if (frame.extension.has_mpan) {
        group = frame.extension.mpan.group_id;
    } else {
        return S2Status::MalformedExtension;
    }
    if (frame.extension.has_mgrp && frame.extension.has_mpan &&
        frame.extension.mpan.group_id != group) {
        return S2Status::MalformedExtension;
    }
    return openMulticast(frame, group, plaintext, info);
}

S2Status S2Endpoint::openUnicast(const ParsedS2Frame& frame, ByteVector& plaintext,
                                 S2FrameInfo* info) {
    const S2FrameHeader& header = frame.header;
    UnicastSession* session = findUnicast(header.source_node, header.destination_node);
    if (session == nullptr) {
        return S2Status::UnknownSession;
    }

    SecurityLevel level = SecurityLevel::Unauthenticated;
    S2Status status = securityLevelFromKeyMask(frame.extension.key_bits, &level);
    if (status != S2Status::Ok) {
        return S2Status::MalformedExtension;
    }
    status = checkLevelPolicy(level, session->high_water);
    if (status != S2Status::Ok) {
        return status;
    }

    const SequenceWindow8::Snapshot window_snapshot = session->rx_window.snapshot();
    if (!session->rx_window.accept(header.sequence)) {
        return S2Status::ReplayWindow;
    }

    const bool resynchronizing = frame.extension.has_span;
    CtrDrbgAes128 candidate_drbg;
    CtrDrbgAes128* nonce_drbg = &session->drbg;
    const CtrDrbgAes128::State drbg_snapshot = session->drbg.snapshot();

    if (resynchronizing) {
        ByteVector seed = buildSpanSeed(header.source_node, header.destination_node,
                                        frame.extension.span, level);
        status = candidate_drbg.instantiate(ByteSpan(seed));
        if (status != S2Status::Ok) {
            session->rx_window.restore(window_snapshot);
            return status;
        }
        nonce_drbg = &candidate_drbg;
    } else if (session->span_state != SpanState::SpanEstablished ||
               !session->drbg.instantiated()) {
        session->rx_window.restore(window_snapshot);
        return S2Status::SpanNotEstablished;
    }

    CcmNonce nonce{};
    status = nonce_drbg->generate(nonce.data(), nonce.size());
    if (status != S2Status::Ok) {
        session->rx_window.restore(window_snapshot);
        if (!resynchronizing) {
            session->drbg.restore(drbg_snapshot);
        }
        return S2Status::DrbgFailure;
    }

    ByteVector aad = encodeS2Aad(makeAadInput(frame));
    Aes128Key key{};
    status = selectKey(level, key);
    if (status != S2Status::Ok) {
        session->rx_window.restore(window_snapshot);
        if (!resynchronizing) {
            session->drbg.restore(drbg_snapshot);
        }
        return status;
    }

    ByteVector recovered;
    status = ccmOpen(key, nonce, ByteSpan(aad), ByteSpan(frame.ciphertext), frame.tag,
                     recovered);
    if (status != S2Status::Ok) {
        session->rx_window.restore(window_snapshot);
        if (!resynchronizing) {
            session->drbg.restore(drbg_snapshot);
        }
        return status;
    }

    if (resynchronizing) {
        session->span = frame.extension.span;
        session->drbg = candidate_drbg;
        session->span_state = SpanState::SpanEstablished;
        ++session->generation;
    }
    if (securityLevelRank(level) > securityLevelRank(session->high_water)) {
        session->high_water = level;
    }

    plaintext = std::move(recovered);
    if (info != nullptr) {
        *info = S2FrameInfo{};
        info->kind = FrameKind::Unicast;
        info->level = level;
        info->home_id = header.home_id;
        info->source_node = header.source_node;
        info->destination_node = header.destination_node;
        info->sequence = header.sequence;
        info->span_resynchronized = resynchronizing;
    }
    return S2Status::Ok;
}

S2Status S2Endpoint::openMulticast(const ParsedS2Frame& frame, std::uint8_t group,
                                  ByteVector& plaintext, S2FrameInfo* info) {
    const S2FrameHeader& header = frame.header;
    MulticastSession* session = findMulticast(header.source_node, group);
    if (session == nullptr) {
        return S2Status::UnknownSession;
    }

    SecurityLevel level = SecurityLevel::Unauthenticated;
    S2Status status = securityLevelFromKeyMask(frame.extension.key_bits, &level);
    if (status != S2Status::Ok) {
        return S2Status::MalformedExtension;
    }
    status = checkLevelPolicy(level, session->high_water);
    if (status != S2Status::Ok) {
        return status;
    }

    const SequenceWindow8::Snapshot window_snapshot = session->rx_window.snapshot();
    if (!session->rx_window.accept(header.sequence)) {
        return S2Status::ReplayWindow;
    }

    const bool resynchronizing = frame.extension.has_mpan;
    const bool mos = frame.extension.has_mos;
    CtrDrbgAes128 candidate_drbg;
    CtrDrbgAes128* nonce_drbg = &session->drbg;
    const CtrDrbgAes128::State drbg_snapshot = session->drbg.snapshot();

    if (resynchronizing) {
        ByteVector seed = buildMpanSeed(header.source_node, group,
                                         frame.extension.mpan.inner_state, level);
        status = candidate_drbg.instantiate(ByteSpan(seed));
        if (status != S2Status::Ok) {
            session->rx_window.restore(window_snapshot);
            return status;
        }
        nonce_drbg = &candidate_drbg;
    } else if (session->mpan_state != MpanState::Established ||
               !session->drbg.instantiated()) {
        session->rx_window.restore(window_snapshot);
        return S2Status::MpanNotEstablished;
    }

    CcmNonce nonce{};
    status = nonce_drbg->generate(nonce.data(), nonce.size());
    if (status != S2Status::Ok) {
        session->rx_window.restore(window_snapshot);
        if (!resynchronizing) {
            session->drbg.restore(drbg_snapshot);
        }
        return S2Status::DrbgFailure;
    }

    ByteVector aad = encodeS2Aad(makeAadInput(frame));
    Aes128Key key{};
    status = selectKey(level, key);
    if (status != S2Status::Ok) {
        session->rx_window.restore(window_snapshot);
        if (!resynchronizing) {
            session->drbg.restore(drbg_snapshot);
        }
        return status;
    }

    ByteVector recovered;
    status = ccmOpen(key, nonce, ByteSpan(aad), ByteSpan(frame.ciphertext), frame.tag,
                     recovered);
    if (status != S2Status::Ok) {
        session->rx_window.restore(window_snapshot);
        if (!resynchronizing) {
            session->drbg.restore(drbg_snapshot);
        }
        return status;
    }

    if (resynchronizing) {
        session->mpan = frame.extension.mpan.inner_state;
        session->drbg = candidate_drbg;
        session->mpan_state = MpanState::Established;
        session->mos_pending = false;
        ++session->generation;
    } else if (mos) {
        session->mos_pending = true;
    }
    if (securityLevelRank(level) > securityLevelRank(session->high_water)) {
        session->high_water = level;
    }

    plaintext = std::move(recovered);
    if (info != nullptr) {
        *info = S2FrameInfo{};
        info->kind = FrameKind::Multicast;
        info->level = level;
        info->home_id = header.home_id;
        info->source_node = header.source_node;
        info->destination_node = header.destination_node;
        info->sequence = header.sequence;
        info->span_resynchronized = false;
        info->mpan_resynchronized = resynchronizing;
        info->mos = mos;
        info->mgrp = group;
    }

    if (mos && !resynchronizing) {
        return S2Status::MosResyncRequired;
    }
    return S2Status::Ok;
}

}  // namespace s2
