#include "eap_ikev2/engine.hpp"

#include <cstring>
#include <utility>

namespace eap_ikev2 {

namespace {

constexpr std::string_view AUTH_KEY_LABEL_INITIATOR = "EAP-IKEv2/AUTH-KEY/INITIATOR/v1";
constexpr std::string_view AUTH_KEY_LABEL_RESPONDER = "EAP-IKEv2/AUTH-KEY/RESPONDER/v1";
constexpr std::string_view EAP_KEY_DERIVATION_LABEL = "EAP-IKEv2/EAP-KEYS/IDENTITY-BOUND/v1";
constexpr std::string_view PRI_KEY_LABEL = "EAP-IKEv2/PRI-KEY/v1";

Bytes labelBytes(std::string_view label) {
    return Bytes(label.begin(), label.end());
}

Bytes be64Bytes(std::uint64_t value) {
    Bytes result(8);
    for (int i = 7; i >= 0; --i) result[7 - i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xff);
    return result;
}

Bytes parseIdentityData(const IkePayload& payload) {
    if (payload.body.size() < 4) throw EngineError(ErrorCode::AuthenticationFailed, "ID payload is truncated");
    if (payload.body[0] != IKE_ID_TYPE_KEY_ID) {
        throw EngineError(ErrorCode::IdentityMismatch, "unsupported EAP-IKEv2 identity type");
    }
    return Bytes(payload.body.begin() + 4, payload.body.end());
}

Bytes parseAuthData(const IkePayload& payload) {
    if (payload.body.size() < 4 + SHA256_DIGEST_LENGTH) {
        throw EngineError(ErrorCode::AuthenticationFailed, "AUTH payload is truncated");
    }
    if (payload.body[0] != IKE_AUTH_METHOD_PSK) {
        throw EngineError(ErrorCode::AuthenticationFailed, "only shared-key AUTH proofs are supported");
    }
    return Bytes(payload.body.begin() + 4, payload.body.end());
}

bool headerHasFlag(const IkeHeader& header, std::uint8_t flag) {
    return (header.flags & flag) == flag;
}

} // namespace

std::string phaseName(Phase phase) {
    switch (phase) {
    case Phase::Idle: return "Idle";
    case Phase::ServerWaitingSaInit: return "ServerWaitingSaInit";
    case Phase::PeerSaInitResponseSent: return "PeerSaInitResponseSent";
    case Phase::ServerWaitingAuth: return "ServerWaitingAuth";
    case Phase::PeerAuthRequestVerified: return "PeerAuthRequestVerified";
    case Phase::PeerWaitingSuccess: return "PeerWaitingSuccess";
    case Phase::ServerResultVerified: return "ServerResultVerified";
    case Phase::ServerSuccessSent: return "ServerSuccessSent";
    case Phase::PeerSuccessAccepted: return "PeerSuccessAccepted";
    case Phase::Failed: return "Failed";
    }
    return "Unknown";
}

EapIkeEngine::EapIkeEngine(EngineConfig config) : config_(std::move(config)) {
    if (!config_.randomSource) {
        random_ = makeSystemRandom();
    } else {
        random_ = std::move(config_.randomSource);
    }
    if (config_.localIdentity.empty() || config_.expectedRemoteIdentity.empty()) {
        throw EngineError(ErrorCode::ConfigurationError, "both local and expected remote identities are required");
    }
    if (config_.serverCredential.empty() || config_.peerCredential.empty()) {
        throw EngineError(ErrorCode::ConfigurationError, "server and peer authentication credentials are required");
    }
    if (config_.fragmentChunkBytes < AES_BLOCK_SIZE) {
        throw EngineError(ErrorCode::ConfigurationError, "fragment chunk size is too small");
    }
}

void EapIkeEngine::markFailed(ErrorCode code, const std::string& message) {
    phase_ = Phase::Failed;
    lastError_ = ErrorInfo{code, message};
    hasIkeKeys_ = false;
    hasSessionKeys_ = false;
    secureWipe(ikeKeys_.skD);
    secureWipe(ikeKeys_.serverToPeerIntegrity);
    secureWipe(ikeKeys_.peerToServerIntegrity);
    secureWipe(ikeKeys_.serverToPeerEncryption);
    secureWipe(ikeKeys_.peerToServerEncryption);
    secureWipe(sessionKeys_.msk);
    secureWipe(sessionKeys_.emsk);
    secureWipe(sessionKeys_.sessionId);
    inboundReassembler_.reset();
    outboundSender_.reset();
    outboundIntegrityKey_.clear();
}

void EapIkeEngine::fail(ErrorCode code, const std::string& message) {
    markFailed(code, message);
    throw EngineError(code, message);
}

void EapIkeEngine::ensureActive() const {
    if (phase_ == Phase::Failed) {
        throw EngineError(lastError_.code, lastError_.message);
    }
    if (phase_ == Phase::ServerSuccessSent || phase_ == Phase::PeerSuccessAccepted) {
        throw EngineError(ErrorCode::InvalidState, "EAP-IKEv2 session is already complete");
    }
}

std::uint8_t EapIkeEngine::allocateRequestIdentifier() {
    return nextRequestIdentifier_++;
}

EngineOutput EapIkeEngine::outputFrame(Bytes packet, Phase phase, bool completed,
                                      std::optional<SessionKeys> keys) const {
    EngineOutput output;
    output.frames.push_back(std::move(packet));
    output.phase = phase;
    output.completed = completed;
    output.keys = std::move(keys);
    return output;
}

SessionKeys EapIkeEngine::deriveSessionKeysForTest(const IkeKeySet& keys, const Bytes& nonceInitiator,
                                                   const Bytes& nonceResponder,
                                                   const Bytes& identityInitiator,
                                                   const Bytes& identityResponder) {
    Bytes context = concatBytes({
        labelBytes(EAP_KEY_DERIVATION_LABEL), nonceInitiator, nonceResponder,
        identityInitiator, identityResponder
    });
    Bytes material = prfPlus(keys.skD, context, 64 + 64 + 32);
    SessionKeys session;
    session.msk.assign(material.begin(), material.begin() + 64);
    session.emsk.assign(material.begin() + 64, material.begin() + 128);
    session.sessionId.assign(material.begin() + 128, material.end());
    session.sessionIdHex = toHex(session.sessionId);
    return session;
}

SessionKeys EapIkeEngine::deriveSessionKeys(const Bytes& identityInitiator,
                                            const Bytes& identityResponder) const {
    return deriveSessionKeysForTest(ikeKeys_, initiatorNonce_, responderNonce_,
                                    identityInitiator, identityResponder);
}

IkeKeySet EapIkeEngine::deriveIkeKeySet(const Bytes& dhShared) const {
    Bytes nonces = concatBytes(initiatorNonce_, responderNonce_);
    Bytes skeyseed = hmacSha256(nonces, dhShared);
    Bytes seed = concatBytes({
        initiatorNonce_, responderNonce_, be64Bytes(initiatorSpi_), be64Bytes(responderSpi_)
    });
    Bytes material = prfPlus(skeyseed, seed, static_cast<std::size_t>(5) * SHA256_DIGEST_LENGTH);
    IkeKeySet keys;
    keys.skD.assign(material.begin(), material.begin() + 32);
    keys.serverToPeerIntegrity.assign(material.begin() + 32, material.begin() + 64);
    keys.peerToServerIntegrity.assign(material.begin() + 64, material.begin() + 96);
    keys.serverToPeerEncryption.assign(material.begin() + 96, material.begin() + 128);
    keys.peerToServerEncryption.assign(material.begin() + 128, material.begin() + 160);
    return keys;
}

Bytes EapIkeEngine::computeAuthProof(bool initiator, const Bytes& identity,
                                     const Bytes& transcript) const {
    const Bytes& credential = initiator ? config_.serverCredential : config_.peerCredential;
    Bytes label = labelBytes(initiator ? AUTH_KEY_LABEL_INITIATOR : AUTH_KEY_LABEL_RESPONDER);
    Bytes authKeyInput = concatBytes(label, identity);
    Bytes authKey = hmacSha256(credential, authKeyInput);
    return hmacSha256(authKey, transcript);
}

void EapIkeEngine::verifyEapIcv(const ParsedEapFrame& frame, const Bytes& raw,
                                 const Bytes& key) const {
    if (frame.icv.size() != IKE_INTEGRITY_TAG_LENGTH || frame.icvOffset >= raw.size()) {
        throw EngineError(ErrorCode::CryptoFailure, "EAP ICV is missing or truncated");
    }
    Bytes covered(raw.begin(), raw.begin() + frame.icvOffset);
    Bytes tag = hmacSha256(key, covered);
    Bytes expected(tag.begin(), tag.begin() + IKE_INTEGRITY_TAG_LENGTH);
    if (!constantTimeEqual(expected, frame.icv)) {
        throw EngineError(ErrorCode::AuthenticationFailed, "EAP-level Integrity Checksum Data mismatch");
    }
}

void EapIkeEngine::verifyIkeEncryptedPayload(const IkeMessage& message, const IkeKeySet& keys,
                                            bool serverToPeerDirection, Bytes& plaintext,
                                            const IkePayload*& encryptedPayload) const {
    encryptedPayload = findIkePayload(message, IKE_PAYLOAD_ENCRYPTED);
    if (encryptedPayload == nullptr) {
        throw EngineError(ErrorCode::InvalidIkeHeader, "IKE_AUTH message lacks an Encrypted payload");
    }
    const IkePayload& payload = *encryptedPayload;
    const Bytes& integrityKey = serverToPeerDirection ? keys.serverToPeerIntegrity
                                                      : keys.peerToServerIntegrity;
    const Bytes& encryptionKey = serverToPeerDirection ? keys.serverToPeerEncryption
                                                       : keys.peerToServerEncryption;

    if (payload.body.size() < AES_BLOCK_SIZE + IKE_INTEGRITY_TAG_LENGTH + AES_BLOCK_SIZE) {
        throw EngineError(ErrorCode::CryptoFailure, "Encrypted payload is too short");
    }
    Bytes tag(payload.body.end() - IKE_INTEGRITY_TAG_LENGTH, payload.body.end());
    Bytes protectedBody(payload.body.begin(), payload.body.end() - IKE_INTEGRITY_TAG_LENGTH);
    Bytes header = encodeIkePayloadHeader(
        IKE_PAYLOAD_ENCRYPTED, static_cast<std::uint16_t>(4 + payload.body.size()),
        payload.nextPayload, payload.critical);
    Bytes macInput = concatBytes(header, protectedBody);
    Bytes fullTag = hmacSha256(integrityKey, macInput);
    Bytes expectedTag(fullTag.begin(), fullTag.begin() + IKE_INTEGRITY_TAG_LENGTH);
    if (!constantTimeEqual(expectedTag, tag)) {
        throw EngineError(ErrorCode::AuthenticationFailed, "IKE SK integrity check failed");
    }

    Bytes iv(protectedBody.begin(), protectedBody.begin() + AES_BLOCK_SIZE);
    Bytes ciphertext(protectedBody.begin() + AES_BLOCK_SIZE, protectedBody.end());
    Aes256Cbc cipher(encryptionKey);
    plaintext = cipher.decrypt(iv, ciphertext);
}

void EapIkeEngine::checkReplay(const Bytes& message) {
    Bytes digest = sha256(message);
    std::string fingerprint(reinterpret_cast<const char*>(digest.data()), digest.size());
    if (!replayHashes_.insert(fingerprint).second) {
        fail(ErrorCode::ReplayDetected, "duplicate protected IKE message detected");
    }
}

Bytes EapIkeEngine::buildSaInitRequest() {
    initiatorDh_ = generateX25519KeyPair(*random_);
    initiatorNonce_ = random_->randomBytes(IKE_NONCE_LENGTH);
    Bytes spiBytes = random_->randomBytes(8);
    initiatorSpi_ = 0;
    for (std::uint8_t byte : spiBytes) initiatorSpi_ = (initiatorSpi_ << 8) | byte;
    if (initiatorSpi_ == 0) initiatorSpi_ = 1;

    IkeMessageBuilder builder(initiatorSpi_, 0, IKE_EXCHANGE_SA_INIT,
                              IKE_HEADER_FLAG_INITIATOR, 0);
    builder.addPayload(IKE_PAYLOAD_SA, buildIkeSaBody());
    builder.addPayload(IKE_PAYLOAD_KE, initiatorDh_.publicKey);
    builder.addPayload(IKE_PAYLOAD_NONCE, initiatorNonce_);
    saInitRequestRaw_ = builder.build();
    return saInitRequestRaw_;
}

Bytes EapIkeEngine::buildSaInitResponse(const IkeMessage& request) {
    responderDh_ = generateX25519KeyPair(*random_);
    responderNonce_ = random_->randomBytes(IKE_NONCE_LENGTH);
    Bytes spiBytes = random_->randomBytes(8);
    responderSpi_ = 0;
    for (std::uint8_t byte : spiBytes) responderSpi_ = (responderSpi_ << 8) | byte;
    if (responderSpi_ == 0) responderSpi_ = 2;

    const IkePayload* sa = findIkePayload(request, IKE_PAYLOAD_SA);
    Bytes saBody = sa != nullptr ? sa->body : buildIkeSaBody();
    IkeMessageBuilder builder(request.header.initiatorSpi, responderSpi_, IKE_EXCHANGE_SA_INIT,
                              IKE_HEADER_FLAG_RESPONSE, 0);
    builder.addPayload(IKE_PAYLOAD_SA, std::move(saBody));
    builder.addPayload(IKE_PAYLOAD_KE, responderDh_.publicKey);
    builder.addPayload(IKE_PAYLOAD_NONCE, responderNonce_);
    saInitResponseRaw_ = builder.build();
    return saInitResponseRaw_;
}

Bytes EapIkeEngine::protectIkeAuthMessage(bool initiatorToResponder, std::uint8_t flags,
                                         std::uint32_t messageId,
                                         const std::vector<std::pair<std::uint8_t, Bytes>>& innerPayloads,
                                         std::uint8_t firstInnerType) {
    const IkeKeySet& keys = ikeKeys_;
    const Bytes& encryptionKey = initiatorToResponder ? keys.serverToPeerEncryption
                                                      : keys.peerToServerEncryption;
    const Bytes& integrityKey = initiatorToResponder ? keys.serverToPeerIntegrity
                                                     : keys.peerToServerIntegrity;

    Bytes innerChain = buildIkePayloadChain(innerPayloads);
    Bytes iv = random_->randomBytes(AES_BLOCK_SIZE);
    Aes256Cbc cipher(encryptionKey);
    Bytes ciphertext = cipher.encrypt(iv, innerChain);
    Bytes content = concatBytes(iv, ciphertext);

    Bytes macHeader = encodeIkePayloadHeader(
        IKE_PAYLOAD_ENCRYPTED, static_cast<std::uint16_t>(4 + content.size() + IKE_INTEGRITY_TAG_LENGTH),
        firstInnerType, false);
    Bytes macInput = concatBytes(macHeader, content);
    Bytes fullTag = hmacSha256(integrityKey, macInput);
    Bytes tag(fullTag.begin(), fullTag.begin() + IKE_INTEGRITY_TAG_LENGTH);
    Bytes encryptedBody = concatBytes(content, tag);

    IkeMessageBuilder builder(initiatorSpi_, responderSpi_, IKE_EXCHANGE_AUTH, flags, messageId);
    builder.addPayload(IKE_PAYLOAD_ENCRYPTED, std::move(encryptedBody), false, firstInnerType);
    return builder.build();
}

Bytes EapIkeEngine::buildServerAuthRequest() {
    Bytes identityBody = buildIdentityPayloadBody(IKE_ID_TYPE_KEY_ID, config_.localIdentity);
    Bytes transcript = concatBytes(saInitRequestRaw_, saInitResponseRaw_);
    Bytes authProof = computeAuthProof(true, config_.localIdentity, transcript);
    Bytes authBody = buildAuthPayloadBody(IKE_AUTH_METHOD_PSK, authProof);

    std::vector<std::pair<std::uint8_t, Bytes>> inner = {
        {IKE_PAYLOAD_IDI, std::move(identityBody)},
        {IKE_PAYLOAD_AUTH, std::move(authBody)}
    };
    serverAuthRequestRaw_ = protectIkeAuthMessage(
        true, IKE_HEADER_FLAG_INITIATOR, 1, inner, IKE_PAYLOAD_IDI);
    return serverAuthRequestRaw_;
}

Bytes EapIkeEngine::buildPeerAuthResponse(const IkeMessage& serverAuthMessage,
                                          const Bytes& initiatorIdentity) {
    SessionKeys session = deriveSessionKeys(initiatorIdentity, config_.localIdentity);
    sessionKeys_ = session;
    hasSessionKeys_ = true;

    ProtectedResult result;
    result.sessionId = session.sessionId;
    result.nonce = random_->randomBytes(16);
    result.sequence = 1;
    result.result = 1;
    result.mac.assign(SHA256_DIGEST_LENGTH, 0);
    Bytes encodedWithoutMac = buildProtectedResultBody(result);
    Bytes macInput(encodedWithoutMac.begin(), encodedWithoutMac.end() - SHA256_DIGEST_LENGTH);
    Bytes priKey = hmacSha256(session.emsk, labelBytes(PRI_KEY_LABEL));
    Bytes priMac = hmacSha256(priKey, macInput);
    result.mac = std::move(priMac);
    Bytes priBody = buildProtectedResultBody(result);

    Bytes identityBody = buildIdentityPayloadBody(IKE_ID_TYPE_KEY_ID, config_.localIdentity);
    Bytes transcript = concatBytes({saInitRequestRaw_, saInitResponseRaw_, serverAuthMessage.raw});
    Bytes authProof = computeAuthProof(false, config_.localIdentity, transcript);
    Bytes authBody = buildAuthPayloadBody(IKE_AUTH_METHOD_PSK, authProof);

    std::vector<std::pair<std::uint8_t, Bytes>> inner = {
        {IKE_PAYLOAD_IDR, std::move(identityBody)},
        {IKE_PAYLOAD_AUTH, std::move(authBody)},
        {IKE_PAYLOAD_PROTECTED_RESULT, std::move(priBody)}
    };
    return protectIkeAuthMessage(false, IKE_HEADER_FLAG_RESPONSE, 1, inner, IKE_PAYLOAD_IDR);
}

EngineOutput EapIkeEngine::sendOutboundIke(Bytes ikeMessage, std::uint8_t code, std::uint8_t identifier,
                                           const Bytes* integrityKey) {
    outboundSender_.emplace(std::move(ikeMessage), config_.fragmentChunkBytes);
    outboundUsesIcv_ = integrityKey != nullptr;
    outboundIntegrityKey_ = integrityKey != nullptr ? *integrityKey : Bytes{};
    const Bytes* key = outboundUsesIcv_ ? &outboundIntegrityKey_ : nullptr;

    EapFragmentSender::Fragment fragment = outboundSender_->buildNext(code, identifier, key);
    if (!fragment.moreFragments) {
        outboundSender_.reset();
        outboundUsesIcv_ = false;
        outboundIntegrityKey_.clear();
    }
    if (config_.role == Role::Server && code == EAP_CODE_REQUEST) {
        pendingRequestIdentifier_ = identifier;
        hasPendingRequest_ = true;
    }
    return outputFrame(std::move(fragment.packet), phase_);
}

EngineOutput EapIkeEngine::start() {
    if (config_.role != Role::Server) {
        throw EngineError(ErrorCode::ConfigurationError, "only the server engine can start an EAP-IKEv2 run");
    }
    ensureActive();
    try {
        Bytes initial = buildSaInitRequest();
        phase_ = Phase::ServerWaitingSaInit;
        std::uint8_t identifier = allocateRequestIdentifier();
        return sendOutboundIke(std::move(initial), EAP_CODE_REQUEST, identifier, nullptr);
    } catch (const EngineError&) {
        if (phase_ != Phase::Failed) markFailed(ErrorCode::InvalidState, "failed to create initial EAP-IKEv2 request");
        throw;
    }
}

EngineOutput EapIkeEngine::handleFrame(const Bytes& eapFrame) {
    try {
        return handleFrameUnsafe(eapFrame);
    } catch (const EngineError& error) {
        if (phase_ != Phase::Failed) markFailed(error.code(), error.what());
        throw;
    }
}

EngineOutput EapIkeEngine::handleFrameUnsafe(const Bytes& eapFrame) {
    ensureActive();
    if (eapFrame.empty()) throw EngineError(ErrorCode::InvalidEapFrame, "empty EAP frame");

    std::uint8_t code = eapFrame[0];
    if (code == EAP_CODE_SUCCESS || code == EAP_CODE_FAILURE) {
        return handleResultFrame(eapFrame);
    }

    ParsedEapFrame frame = parseEapMethodFrame(eapFrame);
    return handleMethodFrame(frame, eapFrame);
}

EngineOutput EapIkeEngine::handleResultFrame(const Bytes& eapFrame) {
    EapResultFrame result = parseEapResultFrame(eapFrame);
    if (config_.role == Role::Server) {
        fail(ErrorCode::InvalidEapFrame, "server engine does not accept EAP-Success or EAP-Failure");
    }
    if (result.code == EAP_CODE_FAILURE) {
        fail(ErrorCode::AuthenticationFailed, "peer received EAP-Failure before protected completion");
    }
    if (phase_ != Phase::PeerWaitingSuccess || !serverAuthenticated_ || !hasSessionKeys_) {
        fail(ErrorCode::PlaintextResultDowngrade,
             "EAP-Success arrived before server AUTH and Protected Result were verified");
    }
    if (result.identifier != lastPeerRequestIdentifier_) {
        fail(ErrorCode::IdentifierMismatch, "EAP-Success Identifier does not match the last EAP Request");
    }
    phase_ = Phase::PeerSuccessAccepted;
    EngineOutput output;
    output.phase = phase_;
    output.completed = true;
    output.keys = sessionKeys_;
    return output;
}

EngineOutput EapIkeEngine::handleFragmentAck(const ParsedEapFrame& frame) {
    if (!outboundSender_.has_value() || outboundSender_->finished()) {
        fail(ErrorCode::FragmentProtocol, "received fragment acknowledgment without an outbound fragment stream");
    }
    const Bytes* key = outboundUsesIcv_ ? &outboundIntegrityKey_ : nullptr;

    if (config_.role == Role::Server) {
        std::uint8_t identifier = allocateRequestIdentifier();
        EapFragmentSender::Fragment fragment =
            outboundSender_->buildNext(EAP_CODE_REQUEST, identifier, key);
        if (!fragment.moreFragments) {
            outboundSender_.reset();
            outboundUsesIcv_ = false;
            outboundIntegrityKey_.clear();
        }
        pendingRequestIdentifier_ = identifier;
        hasPendingRequest_ = true;
        return outputFrame(std::move(fragment.packet), phase_);
    }

    EapFragmentSender::Fragment fragment =
        outboundSender_->buildNext(EAP_CODE_RESPONSE, frame.identifier, key);
    if (!fragment.moreFragments) {
        outboundSender_.reset();
        outboundUsesIcv_ = false;
        outboundIntegrityKey_.clear();
    }
    return outputFrame(std::move(fragment.packet), phase_);
}

EngineOutput EapIkeEngine::handleMethodFrame(const ParsedEapFrame& frame, const Bytes& raw) {
    if (config_.role == Role::Server && frame.code != EAP_CODE_RESPONSE) {
        fail(ErrorCode::UnsupportedEapCode, "server expects EAP-Response frames");
    }
    if (config_.role == Role::Peer && frame.code != EAP_CODE_REQUEST) {
        fail(ErrorCode::UnsupportedEapCode, "peer expects EAP-Request frames");
    }

    if (config_.role == Role::Server && hasPendingRequest_ &&
        frame.identifier != pendingRequestIdentifier_) {
        fail(ErrorCode::IdentifierMismatch, "EAP Response Identifier does not match outstanding EAP Request");
    }
    if (config_.role == Role::Peer) lastPeerRequestIdentifier_ = frame.identifier;

    if (frame.fragmentAck) return handleFragmentAck(frame);

    if (hasIkeKeys_) {
        const Bytes& eapKey = config_.role == Role::Server
                                  ? ikeKeys_.peerToServerIntegrity
                                  : ikeKeys_.serverToPeerIntegrity;
        if ((frame.flags & EAP_IKEV2_FLAG_ICV_INCLUDED) != 0) {
            verifyEapIcv(frame, raw, eapKey);
        } else if (config_.requireProtectedEapIcv) {
            fail(ErrorCode::CryptoFailure, "protected EAP-IKEv2 fragment omitted its Integrity Checksum Data");
        }
    }

    Bytes complete = inboundReassembler_.accept(
        frame, config_.maximumMessageBytes, config_.maximumFragmentCount);
    if (complete.empty()) {
        if (config_.role == Role::Server) {
            std::uint8_t ackIdentifier = allocateRequestIdentifier();
            Bytes ack = encodeFragmentAck(EAP_CODE_REQUEST, ackIdentifier);
            pendingRequestIdentifier_ = ackIdentifier;
            hasPendingRequest_ = true;
            return outputFrame(std::move(ack), phase_);
        }
        Bytes ack = encodeFragmentAck(EAP_CODE_RESPONSE, frame.identifier);
        return outputFrame(std::move(ack), phase_);
    }
    return acceptCompleteIke(complete, frame.identifier);
}

EngineOutput EapIkeEngine::acceptCompleteIke(const Bytes& ikeMessage, std::uint8_t eapIdentifier) {
    checkReplay(ikeMessage);
    IkeMessage message = parseIkeMessage(ikeMessage);

    if (config_.role == Role::Server) {
        if (phase_ == Phase::ServerWaitingSaInit) {
            return handleSaInitResponse(message, eapIdentifier);
        }
        if (phase_ == Phase::ServerWaitingAuth) {
            return handlePeerAuthResponse(message, eapIdentifier);
        }
        fail(ErrorCode::InvalidState, "server received an unexpected IKE message in phase " + phaseName(phase_));
    }

    if (phase_ == Phase::Idle) return handleSaInitRequest(message);
    if (phase_ == Phase::PeerSaInitResponseSent) return handleServerAuthRequest(message);
    fail(ErrorCode::InvalidState, "peer received an unexpected IKE message in phase " + phaseName(phase_));
}

EngineOutput EapIkeEngine::handleSaInitRequest(const IkeMessage& message) {
    const IkeHeader& header = message.header;
    if (!headerHasFlag(header, IKE_HEADER_FLAG_INITIATOR) ||
        headerHasFlag(header, IKE_HEADER_FLAG_RESPONSE) ||
        header.messageId != 0 || header.initiatorSpi == 0 || header.responderSpi != 0) {
        fail(ErrorCode::InvalidIkeHeader, "invalid IKE_SA_INIT request header");
    }
    const IkePayload* sa = findIkePayload(message, IKE_PAYLOAD_SA);
    const IkePayload* ke = findIkePayload(message, IKE_PAYLOAD_KE);
    const IkePayload* nonce = findIkePayload(message, IKE_PAYLOAD_NONCE);
    if (sa == nullptr || ke == nullptr || nonce == nullptr) {
        fail(ErrorCode::InvalidIkeHeader, "IKE_SA_INIT must contain SA, KE and Nonce payloads");
    }
    parseIkeSaBody(sa->body);
    if (ke->body.size() != X25519_KEY_LENGTH || nonce->body.size() != IKE_NONCE_LENGTH) {
        fail(ErrorCode::LengthOverflow, "invalid KE or Nonce length in IKE_SA_INIT");
    }

    initiatorSpi_ = header.initiatorSpi;
    initiatorNonce_ = nonce->body;
    saInitRequestRaw_ = message.raw;

    Bytes response = buildSaInitResponse(message);
    Bytes shared = x25519SharedSecret(responderDh_.privateKey, ke->body);
    ikeKeys_ = deriveIkeKeySet(shared);
    hasIkeKeys_ = true;
    saInitResponseRaw_ = std::move(response);

    phase_ = Phase::PeerSaInitResponseSent;
    return sendOutboundIke(saInitResponseRaw_, EAP_CODE_RESPONSE, lastPeerRequestIdentifier_, nullptr);
}

EngineOutput EapIkeEngine::handleSaInitResponse(const IkeMessage& message, std::uint8_t eapIdentifier) {
    (void)eapIdentifier;
    const IkeHeader& header = message.header;
    if (!headerHasFlag(header, IKE_HEADER_FLAG_RESPONSE) ||
        headerHasFlag(header, IKE_HEADER_FLAG_INITIATOR) ||
        header.messageId != 0 || header.initiatorSpi != initiatorSpi_ ||
        header.responderSpi == 0) {
        fail(ErrorCode::InvalidIkeHeader, "invalid IKE_SA_INIT response header or SPI mismatch");
    }
    const IkePayload* sa = findIkePayload(message, IKE_PAYLOAD_SA);
    const IkePayload* ke = findIkePayload(message, IKE_PAYLOAD_KE);
    const IkePayload* nonce = findIkePayload(message, IKE_PAYLOAD_NONCE);
    if (sa == nullptr || ke == nullptr || nonce == nullptr) {
        fail(ErrorCode::InvalidIkeHeader, "IKE_SA_INIT response must contain SA, KE and Nonce payloads");
    }
    parseIkeSaBody(sa->body);
    if (ke->body.size() != X25519_KEY_LENGTH || nonce->body.size() != IKE_NONCE_LENGTH) {
        fail(ErrorCode::LengthOverflow, "invalid responder KE or Nonce length");
    }

    responderSpi_ = header.responderSpi;
    responderNonce_ = nonce->body;
    saInitResponseRaw_ = message.raw;
    Bytes shared = x25519SharedSecret(initiatorDh_.privateKey, ke->body);
    ikeKeys_ = deriveIkeKeySet(shared);
    hasIkeKeys_ = true;

    Bytes authRequest = buildServerAuthRequest();
    phase_ = Phase::ServerWaitingAuth;
    const Bytes* eapIcvKey = config_.requireProtectedEapIcv
                                  ? &ikeKeys_.serverToPeerIntegrity
                                  : nullptr;
    return sendOutboundIke(std::move(authRequest), EAP_CODE_REQUEST,
                           allocateRequestIdentifier(), eapIcvKey);
}

EngineOutput EapIkeEngine::handleServerAuthRequest(const IkeMessage& message) {
    const IkeHeader& header = message.header;
    if (!headerHasFlag(header, IKE_HEADER_FLAG_INITIATOR) ||
        headerHasFlag(header, IKE_HEADER_FLAG_RESPONSE) ||
        header.exchangeType != IKE_EXCHANGE_AUTH || header.messageId != 1 ||
        header.initiatorSpi != initiatorSpi_ || header.responderSpi != responderSpi_) {
        fail(ErrorCode::InvalidIkeHeader, "invalid IKE_AUTH request header or SPI/Message-ID mismatch");
    }

    Bytes plaintext;
    const IkePayload* encrypted = nullptr;
    verifyIkeEncryptedPayload(message, ikeKeys_, true, plaintext, encrypted);
    std::vector<IkePayload> inner = parseIkePayloadChain(plaintext, encrypted->nextPayload);
    const IkePayload* idi = nullptr;
    const IkePayload* auth = nullptr;
    for (const IkePayload& payload : inner) {
        if (payload.type == IKE_PAYLOAD_IDI) idi = &payload;
        if (payload.type == IKE_PAYLOAD_AUTH) auth = &payload;
    }
    if (idi == nullptr || auth == nullptr) {
        fail(ErrorCode::InvalidIkeHeader, "IKE_AUTH request must contain encrypted IDi and AUTH payloads");
    }

    Bytes initiatorIdentity = parseIdentityData(*idi);
    if (!constantTimeEqual(initiatorIdentity, config_.expectedRemoteIdentity)) {
        fail(ErrorCode::IdentityMismatch, "server identity does not match configured expected identity");
    }
    Bytes receivedProof = parseAuthData(*auth);
    Bytes transcript = concatBytes(saInitRequestRaw_, saInitResponseRaw_);
    Bytes expectedProof = computeAuthProof(true, initiatorIdentity, transcript);
    if (!constantTimeEqual(receivedProof, expectedProof)) {
        fail(ErrorCode::AuthenticationFailed, "server AUTH proof verification failed");
    }

    serverAuthenticated_ = true;
    phase_ = Phase::PeerAuthRequestVerified;
    Bytes authResponse = buildPeerAuthResponse(message, initiatorIdentity);
    phase_ = Phase::PeerWaitingSuccess;
    const Bytes* eapIcvKey = config_.requireProtectedEapIcv
                                  ? &ikeKeys_.peerToServerIntegrity
                                  : nullptr;
    return sendOutboundIke(std::move(authResponse), EAP_CODE_RESPONSE,
                           lastPeerRequestIdentifier_, eapIcvKey);
}

EngineOutput EapIkeEngine::handlePeerAuthResponse(const IkeMessage& message,
                                                 std::uint8_t eapIdentifier) {
    const IkeHeader& header = message.header;
    if (!headerHasFlag(header, IKE_HEADER_FLAG_RESPONSE) ||
        headerHasFlag(header, IKE_HEADER_FLAG_INITIATOR) ||
        header.exchangeType != IKE_EXCHANGE_AUTH || header.messageId != 1 ||
        header.initiatorSpi != initiatorSpi_ || header.responderSpi != responderSpi_) {
        fail(ErrorCode::InvalidIkeHeader, "invalid IKE_AUTH response header or SPI/Message-ID mismatch");
    }

    Bytes plaintext;
    const IkePayload* encrypted = nullptr;
    verifyIkeEncryptedPayload(message, ikeKeys_, false, plaintext, encrypted);
    std::vector<IkePayload> inner = parseIkePayloadChain(plaintext, encrypted->nextPayload);
    const IkePayload* idr = nullptr;
    const IkePayload* auth = nullptr;
    const IkePayload* pri = nullptr;
    for (const IkePayload& payload : inner) {
        if (payload.type == IKE_PAYLOAD_IDR) idr = &payload;
        if (payload.type == IKE_PAYLOAD_AUTH) auth = &payload;
        if (payload.type == IKE_PAYLOAD_PROTECTED_RESULT) pri = &payload;
    }
    if (idr == nullptr || auth == nullptr || pri == nullptr) {
        fail(ErrorCode::InvalidIkeHeader,
             "IKE_AUTH response must contain encrypted IDr, AUTH and Protected Result payloads");
    }

    Bytes responderIdentity = parseIdentityData(*idr);
    if (!constantTimeEqual(responderIdentity, config_.expectedRemoteIdentity)) {
        fail(ErrorCode::IdentityMismatch, "peer identity does not match configured expected identity");
    }
    Bytes receivedProof = parseAuthData(*auth);
    Bytes transcript = concatBytes({saInitRequestRaw_, saInitResponseRaw_, serverAuthRequestRaw_});
    Bytes expectedProof = computeAuthProof(false, responderIdentity, transcript);
    if (!constantTimeEqual(receivedProof, expectedProof)) {
        fail(ErrorCode::AuthenticationFailed, "peer AUTH proof verification failed");
    }

    ProtectedResult result = parseProtectedResultBody(pri->body);
    if (result.result != 1 || result.sequence != 1) {
        fail(ErrorCode::ResultNotVerified, "Protected Result indicates failure or unsupported sequence");
    }
    SessionKeys session = deriveSessionKeys(config_.localIdentity, responderIdentity);
    if (!constantTimeEqual(result.sessionId, session.sessionId)) {
        fail(ErrorCode::ResultNotVerified, "Protected Result Session-ID binding mismatch");
    }
    Bytes priKey = hmacSha256(session.emsk, labelBytes(PRI_KEY_LABEL));
    Bytes macInput(pri->body.begin(), pri->body.end() - SHA256_DIGEST_LENGTH);
    Bytes expectedMac = hmacSha256(priKey, macInput);
    if (!constantTimeEqual(result.mac, expectedMac)) {
        fail(ErrorCode::AuthenticationFailed, "Protected Result MAC verification failed");
    }
    std::string nonceFingerprint(reinterpret_cast<const char*>(result.nonce.data()), result.nonce.size());
    if (!seenPriNonces_.insert(nonceFingerprint).second) {
        fail(ErrorCode::ReplayDetected, "Protected Result nonce was reused");
    }

    sessionKeys_ = std::move(session);
    hasSessionKeys_ = true;
    peerResultVerified_ = true;
    phase_ = Phase::ServerResultVerified;

    Bytes success = encodeEapResultFrame(EAP_CODE_SUCCESS, eapIdentifier);
    hasPendingRequest_ = false;
    pendingRequestIdentifier_ = 0;
    phase_ = Phase::ServerSuccessSent;
    EngineOutput output;
    output.frames.push_back(std::move(success));
    output.phase = phase_;
    output.completed = true;
    output.keys = sessionKeys_;
    return output;
}

} // namespace eap_ikev2
