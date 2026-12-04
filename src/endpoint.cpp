#include "pana/endpoint.hpp"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace pana {

const char* fsmStateName(FsmState state) {
    switch (state) {
        case FsmState::Idle: return "Idle";
        case FsmState::ClientInitSent: return "ClientInitSent";
        case FsmState::StartRequestSent: return "StartRequestSent";
        case FsmState::Authenticating: return "Authenticating";
        case FsmState::CompletionRequestSent: return "CompletionRequestSent";
        case FsmState::Established: return "Established";
        case FsmState::TerminationRequestSent: return "TerminationRequestSent";
        case FsmState::PingSent: return "PingSent";
        case FsmState::ReauthSent: return "ReauthSent";
        case FsmState::Terminated: return "Terminated";
        case FsmState::Failed: return "Failed";
    }
    return "Unknown";
}

PanaEndpoint::PanaEndpoint(PanaConfig config)
    : config_(std::move(config)),
      rng_(config_.rng ? config_.rng : std::make_shared<SystemRandom>()),
      msk_(config_.msk),
      keyId_(config_.keyId) {}

Bytes PanaEndpoint::randomBytes(std::size_t length) {
    return rng_->generate(length);
}

std::uint32_t PanaEndpoint::allocateRequestSequence() {
    return ++highWater_;
}

ReceiveResult PanaEndpoint::makeFailure(PanaError error, const std::string& text) const {
    ReceiveResult result;
    result.accepted = false;
    result.error = error;
    result.errorText = text.empty() ? std::string(errorText(error)) : text;
    result.state = state_;
    return result;
}

Bytes PanaEndpoint::initiateClient() {
    if (config_.role != Role::Client) {
        throw PanaException(PanaError::StateTransition,
                            "initiateClient() is only valid for a PaC endpoint");
    }
    if (state_ != FsmState::Idle) {
        throw PanaException(PanaError::StateTransition,
                            "PCI can only be sent from Idle (state=" +
                                std::string(fsmStateName(state_)) + ")");
    }
    if (msk_.empty()) {
        throw PanaException(PanaError::CryptoFailure,
                            "PanaConfig.msk (EAP MSK) must be provisioned before initiation");
    }

    PanaMessage pci;
    pci.type = MessageType::PanaClientInitiation;
    pci.flags = FLAG_R;
    pci.sessionId = 0;  // Session Identifier is assigned by the PAA in PAR(S)
    pci.sequence = config_.initialSequence;

    Bytes wire = pci.encode();
    highWater_ = config_.initialSequence;
    lastOutbound_ = wire;
    state_ = FsmState::ClientInitSent;
    transcript_.append(true, wire);
    return wire;
}

PanaMessage PanaEndpoint::buildResponseMessage(const PanaMessage& request,
                                               std::vector<Avp> avps) const {
    PanaMessage response;
    response.type = answerTypeFor(request.type);
    const FlagView incoming = request.flagView();
    FlagView mirrored;
    // Answers mirror the phase bits S/C/A/P; R is cleared and the PAR-only
    // I bit is never copied into an answer.
    mirrored.start = incoming.start;
    mirrored.complete = incoming.complete;
    mirrored.reauth = incoming.reauth;
    mirrored.ping = incoming.ping;
    response.flags = mirrored.raw();
    response.sessionId = request.sessionId;
    response.sequence = request.sequence;  // lockstep echo
    response.avps = std::move(avps);
    return response;
}

Bytes PanaEndpoint::emitSigned(PanaMessage& message, FsmState nextState,
                               std::uint32_t outstandingSequence) {
    auth::attachAuth(message, authKey_);
    Bytes wire = message.encode();
    lastOutbound_ = wire;
    state_ = nextState;
    outstandingSeq_ = outstandingSequence;
    return wire;
}

Bytes PanaEndpoint::emitUnsigned(PanaMessage& message, FsmState nextState,
                                 std::uint32_t outstandingSequence) {
    Bytes wire = message.encode();
    lastOutbound_ = wire;
    state_ = nextState;
    outstandingSeq_ = outstandingSequence;
    return wire;
}

PanaEndpoint::SeqVerdict PanaEndpoint::checkRequestSequence(const PanaMessage& message,
                                                            const Bytes& wire,
                                                            Bytes& cachedReply) {
    const Bytes digest = messageDigest(wire);

    // The PAA adopts the PaC's initial sequence number from PCI.
    if (message.type == MessageType::PanaClientInitiation &&
        config_.role == Role::Agent && state_ == FsmState::Idle) {
        highWater_ = message.sequence;
        lastHandledRequestSeq_ = message.sequence;
        lastHandledRequestDigest_ = digest;
        return SeqVerdict::Continue;
    }

    // Strict lockstep: every new request must be exactly highWater + 1.
    if (message.sequence == highWater_ + 1u) {
        highWater_ = message.sequence;
        lastHandledRequestSeq_ = message.sequence;
        lastHandledRequestDigest_ = digest;
        return SeqVerdict::Continue;
    }

    // Idempotent retransmission of the most recently handled request with the
    // exact same bytes: replay the cached answer instead of advancing state.
    if (message.sequence == lastHandledRequestSeq_ &&
        constantTimeEqual(digest, lastHandledRequestDigest_) &&
        !lastAutoReply_.empty()) {
        cachedReply = lastAutoReply_;
        return SeqVerdict::Retransmit;
    }
    auto cached = replyCache_.find(message.sequence);
    if (message.sequence == lastHandledRequestSeq_ && cached != replyCache_.end() &&
        constantTimeEqual(digest, lastHandledRequestDigest_)) {
        cachedReply = cached->second;
        return SeqVerdict::Retransmit;
    }

    lastError_ = PanaError::ReplayDetected;
    lastErrorText_ = "request sequence " + std::to_string(message.sequence) +
                     " is outside the strict lockstep (high-water " +
                     std::to_string(highWater_) + ")";
    return SeqVerdict::Reject;
}

bool PanaEndpoint::checkResponseSequence(const PanaMessage& message, ReceiveResult& result) {
    if (outstandingSeq_ == 0 || message.sequence != outstandingSeq_) {
        lastError_ = PanaError::SequenceMismatch;
        lastErrorText_ = "answer sequence " + std::to_string(message.sequence) +
                         " does not match outstanding request " +
                         std::to_string(outstandingSeq_);
        result.error = lastError_;
        result.errorText = lastErrorText_;
        return false;
    }
    outstandingSeq_ = 0;
    return true;
}

bool PanaEndpoint::verifyIncomingAuth(const PanaMessage& message, ReceiveResult& result) {
    const Avp* authAvpPtr = auth::authAvp(message);
    if (authAvpPtr == nullptr) {
        lastError_ = PanaError::AuthMissing;
        lastErrorText_ = std::string(messageTypeName(message.type)) +
                         " message carries no AUTH AVP";
        result.error = lastError_;
        result.errorText = lastErrorText_;
        return false;
    }
    if (authAvpPtr->value.size() != AUTH_MAC_LENGTH_SHA256) {
        lastError_ = PanaError::AuthInvalid;
        lastErrorText_ = "AUTH AVP length " + std::to_string(authAvpPtr->value.size()) +
                         " is not " + std::to_string(AUTH_MAC_LENGTH_SHA256);
        result.error = lastError_;
        result.errorText = lastErrorText_;
        return false;
    }
    if (authKey_.empty()) {
        lastError_ = PanaError::AuthMissing;
        lastErrorText_ = "PANA_AUTH_KEY not established yet";
        result.error = lastError_;
        result.errorText = lastErrorText_;
        return false;
    }
    if (!auth::verifyAuth(message, authKey_)) {
        lastError_ = PanaError::AuthInvalid;
        lastErrorText_ = "AUTH HMAC-SHA-256 verification failed for " +
                         std::string(messageTypeName(message.type)) + " seq " +
                         std::to_string(message.sequence);
        result.error = lastError_;
        result.errorText = lastErrorText_;
        return false;
    }
    return true;
}

ReceiveResult PanaEndpoint::receive(const Bytes& datagram) {
    ReceiveResult result;
    result.state = state_;

    PanaMessage message;
    try {
        message = decodeMessage(datagram);
    } catch (const PanaException& e) {
        lastError_ = e.error();
        lastErrorText_ = e.what();
        result.error = e.error();
        result.errorText = e.what();
        result.state = state_;
        return result;
    } catch (const std::exception& e) {
        lastError_ = PanaError::CryptoFailure;
        lastErrorText_ = e.what();
        result.error = PanaError::CryptoFailure;
        result.errorText = e.what();
        return result;
    }

    result.type = message.type;
    result.flags = message.flags;
    result.sessionId = message.sessionId;
    result.sequence = message.sequence;

    try {
        if (isRequestType(message.type)) {
            Bytes cachedReply;
            SeqVerdict verdict = checkRequestSequence(message, datagram, cachedReply);
            if (verdict == SeqVerdict::Reject) {
                result.error = lastError_;
                result.errorText = lastErrorText_;
                result.state = state_;
                return result;
            }
            if (verdict == SeqVerdict::Retransmit) {
                result.accepted = true;
                result.reply = std::move(cachedReply);
                result.state = state_;
                return result;
            }
        }

        switch (message.type) {
            case MessageType::PanaClientInitiation:
                handlePci(message, datagram, result);
                break;
            case MessageType::PanaAuthRequest:
                handlePar(message, datagram, result);
                break;
            case MessageType::PanaAuthAnswer:
                handlePan(message, datagram, result);
                break;
            case MessageType::PanaTerminationRequest:
                handlePtr(message, datagram, result);
                break;
            case MessageType::PanaTerminationAnswer:
                handlePtn(message, datagram, result);
                break;
            case MessageType::PanaNotificationRequest:
                handlePnr(message, datagram, result);
                break;
            case MessageType::PanaNotificationAnswer:
                handlePna(message, datagram, result);
                break;
        }

        replay_.insertMessage(datagram);
        transcript_.append(false, datagram);
        if (!result.reply.empty()) {
            transcript_.append(true, result.reply);
        }
        result.accepted = true;
        result.state = state_;
    } catch (const PanaException& e) {
        lastError_ = e.error();
        lastErrorText_ = e.what();
        result.accepted = false;
        result.error = e.error();
        result.errorText = e.what();
        result.state = state_;
    } catch (const std::exception& e) {
        lastError_ = PanaError::CryptoFailure;
        lastErrorText_ = e.what();
        result.accepted = false;
        result.error = PanaError::CryptoFailure;
        result.errorText = e.what();
        result.state = state_;
    }
    return result;
}

void PanaEndpoint::handlePci(const PanaMessage& message, const Bytes& /*wire*/,
                              ReceiveResult& result) {
    if (config_.role != Role::Agent) {
        throw PanaException(PanaError::StateTransition,
                            "PCI is only accepted by a PAA endpoint");
    }
    if (state_ != FsmState::Idle) {
        throw PanaException(PanaError::StateTransition,
                            "PAA already has a session (state=" +
                                std::string(fsmStateName(state_)) + ")");
    }
    if (message.sessionId != 0) {
        throw PanaException(PanaError::SessionMismatch,
                            "PCI must carry Session Identifier 0");
    }
    if (msk_.empty()) {
        throw PanaException(PanaError::CryptoFailure,
                            "PAA PanaConfig.msk must be provisioned");
    }

    Bytes sidBytes = randomBytes(4);
    sessionId_ = readBe32(sidBytes.data());
    if (sessionId_ == 0) {
        sessionId_ = 1;  // Session Identifier must be nonzero after assignment
    }
    keyId_ = config_.keyId;
    paaNonce_ = randomBytes(config_.nonceLength);

    PanaMessage par;
    par.type = MessageType::PanaAuthRequest;
    par.flags = FLAG_R | FLAG_S;
    par.sessionId = sessionId_;
    par.sequence = allocateRequestSequence();  // lockstep after PCI seq
    par.avps.push_back(Avp::u32Value(AVP_CODE_INTEGRITY_ALGORITHM,
                                      INTEGRITY_ALG_HMAC_SHA256_256));
    par.avps.push_back(Avp::u32Value(AVP_CODE_PRF_ALGORITHM, PRF_ALG_HMAC_SHA256));
    par.avps.push_back(Avp::octetValue(AVP_CODE_NONCE, paaNonce_));
    par.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, keyId_));
    if (!config_.agentInitialEap.empty()) {
        par.avps.push_back(Avp::octetValue(AVP_CODE_EAP_PAYLOAD, config_.agentInitialEap));
    }

    Bytes reply = emitUnsigned(par, FsmState::StartRequestSent, par.sequence);
    lastAutoReply_ = reply;
    replyCache_[message.sequence] = reply;
    result.reply = std::move(reply);
}

void PanaEndpoint::handlePar(const PanaMessage& message, const Bytes& /*wire*/,
                             ReceiveResult& result) {
    const FlagView flags = message.flagView();

    if (flags.start) {
        // Initial PAR(S): algorithm negotiation + PAA nonce; the PaC answers
        // with PAN(S) carrying its nonce and the first AUTH (key confirmation).
        if (state_ != FsmState::ClientInitSent && state_ != FsmState::Idle) {
            throw PanaException(PanaError::StateTransition,
                                "PAR(S) unexpected in state " +
                                    std::string(fsmStateName(state_)));
        }
        if (message.sessionId == 0) {
            throw PanaException(PanaError::SessionMismatch,
                                "PAR(S) must carry the PAA-assigned Session Identifier");
        }
        if (sessionId_ != 0 && sessionId_ != message.sessionId) {
            throw PanaException(PanaError::SessionMismatch,
                                "PAR(S) Session Identifier does not match");
        }

        const Avp* integrity = message.findAvp(AVP_CODE_INTEGRITY_ALGORITHM);
        const Avp* prf = message.findAvp(AVP_CODE_PRF_ALGORITHM);
        if (integrity == nullptr ||
            integrity->asU32() != INTEGRITY_ALG_HMAC_SHA256_256) {
            throw PanaException(PanaError::UnsupportedAlgorithm,
                                "only Integrity-Algorithm HMAC-SHA-256 profile is supported");
        }
        if (prf == nullptr || prf->asU32() != PRF_ALG_HMAC_SHA256) {
            throw PanaException(PanaError::UnsupportedAlgorithm,
                                "only PRF-Algorithm PRF+-HMAC-SHA-256 is supported");
        }
        const Avp* paaNonce = message.findAvp(AVP_CODE_NONCE);
        if (paaNonce == nullptr || paaNonce->value.empty()) {
            throw PanaException(PanaError::MissingAvp, "PAR(S) missing PAA Nonce AVP");
        }
        const Avp* keyIdAvp = message.findAvp(AVP_CODE_KEY_ID);
        if (keyIdAvp == nullptr) {
            throw PanaException(PanaError::MissingAvp, "PAR(S) missing Key-Id AVP");
        }

        sessionId_ = message.sessionId;
        keyId_ = keyIdAvp->asU32();
        paaNonce_ = paaNonce->value;
        pacNonce_ = randomBytes(config_.nonceLength);
        authKey_ = auth::deriveAuthKey(msk_, pacNonce_, paaNonce_, sessionId_, keyId_);

        PanaMessage pan = buildResponseMessage(message, {});
        pan.avps.push_back(Avp::octetValue(AVP_CODE_NONCE, pacNonce_));
        pan.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, keyId_));
        pan.avps.push_back(Avp::u32Value(AVP_CODE_INTEGRITY_ALGORITHM,
                                         INTEGRITY_ALG_HMAC_SHA256_256));
        pan.avps.push_back(Avp::u32Value(AVP_CODE_PRF_ALGORITHM, PRF_ALG_HMAC_SHA256));
        const Avp* eapRequest = message.findAvp(AVP_CODE_EAP_PAYLOAD);
        if (eapRequest != nullptr && config_.eapResponder) {
            Bytes eapResponse = config_.eapResponder(eapRequest->value);
            if (!eapResponse.empty()) {
                pan.avps.push_back(Avp::octetValue(AVP_CODE_EAP_PAYLOAD,
                                                   std::move(eapResponse)));
            }
        }

        Bytes reply = emitSigned(pan, FsmState::Authenticating, 0);
        lastAutoReply_ = reply;
        replyCache_[message.sequence] = reply;
        result.reply = std::move(reply);
        return;
    }

    // All non-start PAR messages are authenticated and session bound.
    if (sessionId_ == 0 || message.sessionId != sessionId_) {
        throw PanaException(PanaError::SessionMismatch,
                             "PAR Session Identifier does not bind to the session");
    }
    if (authKey_.empty()) {
        throw PanaException(PanaError::StateTransition,
                           "PAR received before PANA_AUTH_KEY establishment");
    }
    if (!verifyIncomingAuth(message, result)) {
        throw PanaException(lastError_, lastErrorText_);
    }
    if (state_ != FsmState::Authenticating && state_ != FsmState::Established) {
        throw PanaException(PanaError::StateTransition,
                            "PAR in state " + std::string(fsmStateName(state_)));
    }

    if (flags.complete) {
        const Avp* resultCodeAvp = message.findAvp(AVP_CODE_RESULT_CODE);
        if (resultCodeAvp == nullptr) {
            throw PanaException(PanaError::MissingAvp, "completion PAR(C) missing Result-Code");
        }
        resultCode_ = resultCodeAvp->asU32();
        if (resultCode_ == static_cast<std::uint32_t>(ResultCode::Success)) {
            const Avp* lifetime = message.findAvp(AVP_CODE_SESSION_LIFETIME);
            if (lifetime == nullptr) {
                throw PanaException(PanaError::MissingAvp,
                                     "successful PAR(C) with PANA_SUCCESS must carry "
                                     "Session-Lifetime");
            }
            if (lifetime->asU32() == 0) {
                throw PanaException(PanaError::BadLength,
                                    "Session-Lifetime must be nonzero");
            }
        }

        PanaMessage pan = buildResponseMessage(message, {});
        pan.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, keyId_));
        Bytes reply = emitSigned(
            pan,
            resultCode_ == static_cast<std::uint32_t>(ResultCode::Success)
                ? FsmState::Established
                : FsmState::Failed,
            0);
        lastAutoReply_ = reply;
        replyCache_[message.sequence] = reply;
        result.reply = std::move(reply);
        return;
    }

    // Ordinary EAP authentication round.
    PanaMessage pan = buildResponseMessage(message, {});
    pan.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, keyId_));
    const Avp* eapRequest = message.findAvp(AVP_CODE_EAP_PAYLOAD);
    if (eapRequest != nullptr && config_.eapResponder) {
        Bytes eapResponse = config_.eapResponder(eapRequest->value);
        if (!eapResponse.empty()) {
            pan.avps.push_back(Avp::octetValue(AVP_CODE_EAP_PAYLOAD,
                                               std::move(eapResponse)));
        }
    }
    Bytes reply = emitSigned(pan, FsmState::Authenticating, 0);
    lastAutoReply_ = reply;
    replyCache_[message.sequence] = reply;
    result.reply = std::move(reply);
}

void PanaEndpoint::handlePan(const PanaMessage& message, const Bytes& /*wire*/,
                             ReceiveResult& result) {
    if (!checkResponseSequence(message, result)) {
        throw PanaException(lastError_, lastErrorText_);
    }
    if (sessionId_ == 0 || message.sessionId != sessionId_) {
        throw PanaException(PanaError::SessionMismatch,
                            "PAN Session Identifier does not bind to the session");
    }
    const FlagView flags = message.flagView();

    if (flags.start) {
        // PAN(S) from the PaC: derive the key from the PaC nonce and confirm
        // it via the AUTH AVP.
        const Avp* pacNonce = message.findAvp(AVP_CODE_NONCE);
        if (pacNonce == nullptr || pacNonce->value.empty()) {
            throw PanaException(PanaError::MissingAvp, "PAN(S) missing PaC Nonce AVP");
        }
        const Avp* keyIdAvp = message.findAvp(AVP_CODE_KEY_ID);
        if (keyIdAvp == nullptr) {
            throw PanaException(PanaError::MissingAvp, "PAN(S) missing Key-Id AVP");
        }
        if (keyIdAvp->asU32() != keyId_) {
            throw PanaException(PanaError::SessionMismatch,
                                "PAN(S) Key-Id does not match the negotiated Key-Id");
        }
        pacNonce_ = pacNonce->value;
        authKey_ = auth::deriveAuthKey(msk_, pacNonce_, paaNonce_, sessionId_, keyId_);
        if (!verifyIncomingAuth(message, result)) {
            throw PanaException(lastError_, lastErrorText_);
        }
        state_ = FsmState::Authenticating;
        return;
    }

    if (authKey_.empty()) {
        throw PanaException(PanaError::StateTransition,
                            "PAN received before PANA_AUTH_KEY establishment");
    }
    if (!verifyIncomingAuth(message, result)) {
        throw PanaException(lastError_, lastErrorText_);
    }

    if (flags.complete) {
        state_ = (resultCode_ == static_cast<std::uint32_t>(ResultCode::Success))
                     ? FsmState::Established
                     : FsmState::Failed;
        return;
    }
    state_ = FsmState::Authenticating;
}

void PanaEndpoint::handlePtr(const PanaMessage& message, const Bytes& /*wire*/,
                             ReceiveResult& result) {
    if (sessionId_ == 0 || message.sessionId != sessionId_) {
        throw PanaException(PanaError::SessionMismatch,
                            "PTR Session Identifier does not bind to the session");
    }
    if (authKey_.empty()) {
        throw PanaException(PanaError::StateTransition, "PTR before key establishment");
    }
    if (!verifyIncomingAuth(message, result)) {
        throw PanaException(lastError_, lastErrorText_);
    }
    if (state_ != FsmState::Established && state_ != FsmState::Authenticating &&
        state_ != FsmState::CompletionRequestSent &&
        state_ != FsmState::PingSent && state_ != FsmState::ReauthSent) {
        throw PanaException(PanaError::StateTransition,
                            "PTR in state " + std::string(fsmStateName(state_)));
    }

    PanaMessage ptn = buildResponseMessage(message, {});
    ptn.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, keyId_));
    Bytes reply = emitSigned(ptn, FsmState::Terminated, 0);
    lastAutoReply_ = reply;
    replyCache_[message.sequence] = reply;
    result.reply = std::move(reply);
}

void PanaEndpoint::handlePtn(const PanaMessage& message, const Bytes& /*wire*/,
                             ReceiveResult& result) {
    if (!checkResponseSequence(message, result)) {
        throw PanaException(lastError_, lastErrorText_);
    }
    if (sessionId_ == 0 || message.sessionId != sessionId_) {
        throw PanaException(PanaError::SessionMismatch,
                            "PTN Session Identifier does not bind to the session");
    }
    if (!verifyIncomingAuth(message, result)) {
        throw PanaException(lastError_, lastErrorText_);
    }
    state_ = FsmState::Terminated;
}

void PanaEndpoint::handlePnr(const PanaMessage& message, const Bytes& /*wire*/,
                             ReceiveResult& result) {
    if (sessionId_ == 0 || message.sessionId != sessionId_) {
        throw PanaException(PanaError::SessionMismatch,
                            "PNR Session Identifier does not bind to the session");
    }
    if (authKey_.empty()) {
        throw PanaException(PanaError::StateTransition, "PNR before key establishment");
    }
    if (!verifyIncomingAuth(message, result)) {
        throw PanaException(lastError_, lastErrorText_);
    }

    const FlagView flags = message.flagView();
    PanaMessage pna = buildResponseMessage(message, {});
    pna.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, keyId_));
    Bytes reply = emitSigned(pna, state_, 0);
    lastAutoReply_ = reply;
    replyCache_[message.sequence] = reply;
    if (flags.reauth) {
        reauthRequested_ = true;
    }
    result.reply = std::move(reply);
}

void PanaEndpoint::handlePna(const PanaMessage& message, const Bytes& /*wire*/,
                             ReceiveResult& result) {
    if (!checkResponseSequence(message, result)) {
        throw PanaException(lastError_, lastErrorText_);
    }
    if (sessionId_ == 0 || message.sessionId != sessionId_) {
        throw PanaException(PanaError::SessionMismatch,
                            "PNA Session Identifier does not bind to the session");
    }
    if (!verifyIncomingAuth(message, result)) {
        throw PanaException(lastError_, lastErrorText_);
    }
    if (state_ == FsmState::PingSent || state_ == FsmState::ReauthSent) {
        state_ = FsmState::Established;
    } else {
        throw PanaException(PanaError::StateTransition,
                            "unexpected PNA in state " +
                                std::string(fsmStateName(state_)));
    }
}

Bytes PanaEndpoint::sendAuthRound(const Bytes& eapPayload) {
    if (!keyEstablished()) {
        throw PanaException(PanaError::StateTransition, "sendAuthRound before key setup");
    }
    if (state_ != FsmState::Authenticating) {
        throw PanaException(PanaError::StateTransition,
                            "sendAuthRound only in Authenticating (state=" +
                                std::string(fsmStateName(state_)) + ")");
    }
    PanaMessage par;
    par.type = MessageType::PanaAuthRequest;
    par.flags = FLAG_R;
    par.sessionId = sessionId_;
    par.sequence = allocateRequestSequence();
    if (!eapPayload.empty()) {
        par.avps.push_back(Avp::octetValue(AVP_CODE_EAP_PAYLOAD, eapPayload));
    }
    par.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, keyId_));
    Bytes wire = emitSigned(par, FsmState::Authenticating, par.sequence);
    transcript_.append(true, wire);
    return wire;
}

Bytes PanaEndpoint::sendCompletion(ResultCode result, const Bytes& eapPayload,
                                   std::uint32_t lifetime) {
    if (!keyEstablished()) {
        throw PanaException(PanaError::StateTransition, "sendCompletion before key setup");
    }
    if (state_ != FsmState::Authenticating) {
        throw PanaException(PanaError::StateTransition,
                            "sendCompletion only in Authenticating (state=" +
                                std::string(fsmStateName(state_)) + ")");
    }
    const auto resultValue = static_cast<std::uint32_t>(result);
    PanaMessage par;
    par.type = MessageType::PanaAuthRequest;
    par.flags = FLAG_R | FLAG_C;
    par.sessionId = sessionId_;
    par.sequence = allocateRequestSequence();
    par.avps.push_back(Avp::u32Value(AVP_CODE_RESULT_CODE, resultValue));
    if (result == ResultCode::Success) {
        std::uint32_t advertised = lifetime != 0 ? lifetime : config_.sessionLifetime;
        if (advertised == 0) {
            advertised = 3600;
        }
        par.avps.push_back(Avp::u32Value(AVP_CODE_SESSION_LIFETIME, advertised));
    }
    par.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, keyId_));
    if (!eapPayload.empty()) {
        par.avps.push_back(Avp::octetValue(AVP_CODE_EAP_PAYLOAD, eapPayload));
    }
    resultCode_ = resultValue;
    Bytes wire = emitSigned(par, FsmState::CompletionRequestSent, par.sequence);
    transcript_.append(true, wire);
    return wire;
}

Bytes PanaEndpoint::sendTermination(TerminationCause cause) {
    if (state_ != FsmState::Established && state_ != FsmState::Authenticating) {
        throw PanaException(PanaError::StateTransition,
                            "sendTermination requires an active session (state=" +
                                std::string(fsmStateName(state_)) + ")");
    }
    PanaMessage ptr;
    ptr.type = MessageType::PanaTerminationRequest;
    ptr.flags = FLAG_R;
    ptr.sessionId = sessionId_;
    ptr.sequence = allocateRequestSequence();
    ptr.avps.push_back(Avp::u32Value(AVP_CODE_TERMINATION_CAUSE,
                                      static_cast<std::uint32_t>(cause)));
    ptr.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, keyId_));
    Bytes wire = emitSigned(ptr, FsmState::TerminationRequestSent, ptr.sequence);
    transcript_.append(true, wire);
    return wire;
}

Bytes PanaEndpoint::sendPing() {
    if (state_ != FsmState::Established) {
        throw PanaException(PanaError::StateTransition,
                            "sendPing requires Established (state=" +
                                std::string(fsmStateName(state_)) + ")");
    }
    PanaMessage pnr;
    pnr.type = MessageType::PanaNotificationRequest;
    pnr.flags = FLAG_R | FLAG_P;
    pnr.sessionId = sessionId_;
    pnr.sequence = allocateRequestSequence();
    pnr.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, keyId_));
    Bytes wire = emitSigned(pnr, FsmState::PingSent, pnr.sequence);
    transcript_.append(true, wire);
    return wire;
}

Bytes PanaEndpoint::sendReauthNotify() {
    if (state_ != FsmState::Established) {
        throw PanaException(PanaError::StateTransition,
                            "sendReauthNotify requires Established (state=" +
                                std::string(fsmStateName(state_)) + ")");
    }
    PanaMessage pnr;
    pnr.type = MessageType::PanaNotificationRequest;
    pnr.flags = FLAG_R | FLAG_A;
    pnr.sessionId = sessionId_;
    pnr.sequence = allocateRequestSequence();
    pnr.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, keyId_));
    Bytes wire = emitSigned(pnr, FsmState::ReauthSent, pnr.sequence);
    transcript_.append(true, wire);
    return wire;
}

Bytes PanaEndpoint::retransmitLast() const {
    return lastOutbound_;
}

}  // namespace pana
