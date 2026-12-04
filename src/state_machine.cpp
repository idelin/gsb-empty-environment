#include "sake/eap_sake.hpp"

#include <algorithm>
#include <initializer_list>
#include <stdexcept>
#include <unordered_set>

namespace sake {
namespace {

Attribute attribute(AttributeType type, Bytes value = {}) {
    return Attribute{static_cast<std::uint8_t>(type), std::move(value)};
}

std::uint8_t nonzeroSessionId(std::uint8_t forbidden) {
    std::uint8_t candidate = 0;
    do {
        candidate = randomBytes(1).front();
    } while (candidate == 0 || candidate == forbidden);
    return candidate;
}

bool isPlainEapSuccessOrFailure(const Bytes& packet) {
    return !packet.empty() &&
           (packet[0] == static_cast<std::uint8_t>(EapCode::Success) ||
            packet[0] == static_cast<std::uint8_t>(EapCode::Failure));
}

bool validPlainEap(const Bytes& packet) {
    if (packet.size() != 4U) {
        return false;
    }
    const std::uint16_t declared =
        static_cast<std::uint16_t>((static_cast<std::uint16_t>(packet[2]) << 8U) |
                                   static_cast<std::uint16_t>(packet[3]));
    return declared == packet.size();
}

Bytes eapSuccess(std::uint8_t identifier) {
    return Bytes{static_cast<std::uint8_t>(EapCode::Success), identifier, 0, 4};
}

bool hasOnlyAllowedAttributes(
    const SakePacket& packet,
    std::initializer_list<AttributeType> allowedMandatoryAndKnown,
    std::string* error) {
    std::unordered_set<std::uint8_t> allowed;
    for (AttributeType type : allowedMandatoryAndKnown) {
        allowed.insert(static_cast<std::uint8_t>(type));
    }
    for (const auto& current : packet.attributes) {
        if (current.type < 128U && allowed.count(current.type) == 0) {
            *error = "unexpected mandatory SAKE attribute";
            return false;
        }
        if (current.type == static_cast<std::uint8_t>(AttributeType::EncryptedData) ||
            current.type == static_cast<std::uint8_t>(AttributeType::Iv) ||
            current.type == static_cast<std::uint8_t>(AttributeType::Padding) ||
            current.type == static_cast<std::uint8_t>(AttributeType::NextTemporaryId) ||
            current.type == static_cast<std::uint8_t>(AttributeType::MskLifetime)) {
            if (allowed.count(current.type) == 0) {
                *error = "unexpected SAKE attribute";
                return false;
            }
        }
    }
    return true;
}

bool containsAesCbcSpi(const Bytes& spis) {
    return std::find(spis.begin(), spis.end(), kAesCbcSpi) != spis.end();
}

bool validateNonce(const Attribute* value, const char* name,
                   std::string* error) {
    if (value == nullptr) {
        *error = std::string("missing ") + name;
        return false;
    }
    if (value->value.size() != kNonceLength) {
        *error = std::string("invalid ") + name + " length";
        return false;
    }
    return true;
}

bool validateMic(const Attribute* value, const char* name,
                 std::string* error) {
    if (value == nullptr) {
        *error = std::string("missing ") + name;
        return false;
    }
    if (value->value.size() != kMicLength) {
        *error = std::string("invalid ") + name + " length";
        return false;
    }
    return true;
}

bool verifyMic(const SakePacket& packet, const SakeKeys& keys,
               HashAlgorithm algorithm, const Bytes& randS,
               const Bytes& randP, const Bytes& serverId,
               const Bytes& peerId, bool peer, std::string* error) {
    const Attribute* received =
        packet.find(static_cast<std::uint8_t>(
            peer ? AttributeType::MicP : AttributeType::MicS));
    if (received == nullptr || received->value.size() != kMicLength) {
        *error = peer ? "missing AT_MIC_P" : "missing AT_MIC_S";
        return false;
    }
    const Bytes expected =
        computeSakeMic(keys.tekAuth, algorithm, randS, randP, serverId,
                       peerId, peer, packet);
    if (!constantTimeEqual(expected, received->value)) {
        *error = peer ? "MIC_P verification failed" : "MIC_S verification failed";
        return false;
    }
    return true;
}

void fillMic(SakePacket& packet, const SakeKeys& keys,
             HashAlgorithm algorithm, const Bytes& randS, const Bytes& randP,
             const Bytes& serverId, const Bytes& peerId, bool peer) {
    const AttributeType micType =
        peer ? AttributeType::MicP : AttributeType::MicS;
    for (auto& current : packet.attributes) {
        if (current.type == static_cast<std::uint8_t>(micType)) {
            current.value =
                computeSakeMic(keys.tekAuth, algorithm, randS, randP, serverId,
                               peerId, peer, packet);
            return;
        }
    }
    throw std::invalid_argument("packet has no MIC placeholder");
}

}  // namespace

SakeServer::SakeServer(Credentials credentials, MachineOptions options,
                       std::shared_ptr<TemporaryIdentityStore> temporaryIds)
    : credentials_(std::move(credentials)),
      options_(options),
      temporaryIds_(temporaryIds ? std::move(temporaryIds)
                                 : std::make_shared<TemporaryIdentityStore>()),
      serverId_(credentials_.serverId),
      peerId_(credentials_.peerId) {
    if (credentials_.rootSecretA.size() != 16U ||
        credentials_.rootSecretB.size() != 16U) {
        throw std::invalid_argument(
            "both EAP-SAKE root secrets must be exactly 16 bytes");
    }
}

StepResult SakeServer::fail(const std::string& error) {
    phase_ = Phase::Failed;
    keys_ = SakeKeys{};
    StepResult result;
    result.status = Status::Failure;
    result.phase = phase_;
    result.error = error;
    return result;
}

StepResult SakeServer::beginIdentity(bool requestPermanent,
                                    const Bytes& serverId,
                                    std::uint8_t sessionId) {
    phase_ = Phase::Idle;
    sessionId_ = sessionId == 0 ? nonzeroSessionId(lastSessionId_) : sessionId;
    lastSessionId_ = sessionId_;
    requestId_ = 1;
    expectedRequestId_ = requestId_;
    randS_.clear();
    randP_.clear();
    lastIssuedTemporaryId_.clear();
    peerId_ = credentials_.peerId;
    identityEstablished_ = false;
    keys_ = SakeKeys{};
    if (!serverId.empty()) {
        serverId_ = serverId;
    }

    SakePacket request;
    request.code = EapCode::Request;
    request.identifier = requestId_;
    request.sessionId = sessionId_;
    request.subtype = SakeSubtype::Identity;
    request.attributes.push_back(attribute(
        requestPermanent ? AttributeType::PermIdReq : AttributeType::AnyIdReq,
        Bytes{0, 0}));
    if (!serverId_.empty()) {
        request.attributes.push_back(attribute(AttributeType::ServerId, serverId_));
    }

    phase_ = Phase::IdentityRequested;
    StepResult result;
    result.status = Status::Continue;
    result.phase = phase_;
    result.outgoing = request.serialize();
    return result;
}

StepResult SakeServer::buildChallenge(const Bytes& randS,
                                     std::uint8_t sessionId) {
    if (randS.size() != kNonceLength) {
        return fail("RAND_S must be exactly 16 bytes");
    }
    randS_ = randS;
    sessionId_ = sessionId;
    lastSessionId_ = sessionId_;

    SakePacket request;
    request.code = EapCode::Request;
    request.identifier = requestId_;
    request.sessionId = sessionId_;
    request.subtype = SakeSubtype::Challenge;
    request.attributes.push_back(attribute(AttributeType::RandS, randS_));
    if (!serverId_.empty()) {
        request.attributes.push_back(attribute(AttributeType::ServerId, serverId_));
    }

    expectedRequestId_ = requestId_;
    phase_ = Phase::ChallengeSent;
    StepResult result;
    result.status = Status::Continue;
    result.phase = phase_;
    result.outgoing = request.serialize();
    return result;
}

StepResult SakeServer::beginChallenge(const Bytes& randS,
                                      std::uint8_t sessionId) {
    phase_ = Phase::Idle;
    const Bytes nonce =
        randS.empty() ? randomBytes(kNonceLength) : randS;
    const std::uint8_t selectedSession =
        sessionId == 0 ? nonzeroSessionId(lastSessionId_) : sessionId;
    requestId_ = 1;
    expectedRequestId_ = requestId_;
    randP_.clear();
    lastIssuedTemporaryId_.clear();
    peerId_ = credentials_.peerId;
    identityEstablished_ = false;
    keys_ = SakeKeys{};
    return buildChallenge(nonce, selectedSession);
}

StepResult SakeServer::process(const Bytes& packet) {
    if (phase_ == Phase::Failed) {
        return fail("EAP-SAKE server session is already failed");
    }
    if (phase_ == Phase::Authenticated) {
        return fail("EAP-SAKE server session is already authenticated");
    }
    if (packet.empty()) {
        return fail("empty EAP packet");
    }

    if (isPlainEapSuccessOrFailure(packet)) {
        if (!validPlainEap(packet)) {
            return fail("malformed plain EAP Success/Failure packet");
        }
        if (packet[0] == static_cast<std::uint8_t>(EapCode::Failure)) {
            return fail("peer reported EAP failure");
        }
        return fail("unexpected EAP Success before peer Confirm");
    }

    auto parsed = SakePacket::parse(packet);
    if (!parsed.ok) {
        return fail(parsed.error);
    }
    const SakePacket& message = parsed.packet;
    if (message.subtype == SakeSubtype::AuthReject) {
        if (sessionId_ != message.sessionId) {
            return fail("Auth-Reject belongs to a different SAKE session");
        }
        phase_ = Phase::Failed;
        keys_ = SakeKeys{};
        StepResult result;
        result.status = Status::Rejected;
        result.phase = phase_;
        result.error = "peer rejected EAP-SAKE authentication";
        return result;
    }
    if (message.code == EapCode::Request) {
        return fail("server expected an EAP Response from the peer");
    }
    if (message.sessionId != sessionId_) {
        return fail("SAKE Session ID is not in lockstep");
    }
    if (message.identifier != expectedRequestId_) {
        return fail("EAP Identifier is not in lockstep");
    }

    switch (message.subtype) {
        case SakeSubtype::Identity:
            return handleIdentityResponse(message);
        case SakeSubtype::Challenge:
            return handleChallengeResponse(message);
        case SakeSubtype::Confirm:
            return handleConfirmResponse(message);
        case SakeSubtype::AuthReject:
            break;
    }
    return fail("unexpected EAP-SAKE subtype");
}

bool SakeServer::acceptPeerIdentity(const Bytes& identity, std::string* error) {
    if (identity.empty()) {
        *error = "PEERID must not be empty";
        return false;
    }
    if ((!credentials_.permanentPeerId.empty() &&
         constantTimeEqual(identity, credentials_.permanentPeerId)) ||
        (!credentials_.peerId.empty() &&
         constantTimeEqual(identity, credentials_.peerId))) {
        return true;
    }

    const auto consumed = temporaryIds_->consumeOnce(identity);
    if (consumed == TemporaryIdentityStore::ConsumeResult::Accepted) {
        return true;
    }
    if (consumed == TemporaryIdentityStore::ConsumeResult::AlreadyConsumed) {
        *error = "temporary identity was already consumed";
        return false;
    }
    if (credentials_.allowUnknownPeerId) {
        return true;
    }
    *error = "unknown peer identity";
    return false;
}

StepResult SakeServer::handleIdentityResponse(const SakePacket& packet) {
    if (phase_ != Phase::IdentityRequested) {
        return fail("SAKE/Identity response arrived in an invalid state");
    }
    std::string error;
    if (!hasOnlyAllowedAttributes(
            packet, {AttributeType::PeerId}, &error)) {
        return fail(error);
    }
    const Attribute* peerId =
        packet.find(static_cast<std::uint8_t>(AttributeType::PeerId));
    if (peerId == nullptr || packet.count(
            static_cast<std::uint8_t>(AttributeType::PeerId)) != 1U) {
        return fail("SAKE/Identity response must contain exactly one AT_PEERID");
    }
    if (!acceptPeerIdentity(peerId->value, &error)) {
        return fail(error);
    }
    peerId_ = peerId->value;
    identityEstablished_ = true;

    requestId_ = static_cast<std::uint8_t>(requestId_ + 1U);
    expectedRequestId_ = requestId_;
    return buildChallenge(randomBytes(kNonceLength), sessionId_);
}

StepResult SakeServer::handleChallengeResponse(const SakePacket& packet) {
    if (phase_ != Phase::ChallengeSent) {
        return fail("SAKE/Challenge response arrived in an invalid state");
    }
    std::string error;
    if (!hasOnlyAllowedAttributes(
            packet,
            {AttributeType::RandP, AttributeType::PeerId,
             AttributeType::SpiP, AttributeType::MicP},
            &error)) {
        return fail(error);
    }
    const Attribute* randP =
        packet.find(static_cast<std::uint8_t>(AttributeType::RandP));
    const Attribute* mic =
        packet.find(static_cast<std::uint8_t>(AttributeType::MicP));
    if (!validateNonce(randP, "AT_RAND_P", &error) ||
        !validateMic(mic, "AT_MIC_P", &error)) {
        return fail(error);
    }
    randP_ = randP->value;

    const Attribute* claimedPeerId =
        packet.find(static_cast<std::uint8_t>(AttributeType::PeerId));
    if (claimedPeerId != nullptr) {
        if (claimedPeerId->value.empty()) {
            return fail("AT_PEERID must not be empty");
        }
        if (identityEstablished_ &&
            !constantTimeEqual(claimedPeerId->value, peerId_)) {
            return fail("peer changed its identity inside the SAKE session");
        }
        peerId_ = claimedPeerId->value;
    }
    if (peerId_.empty()) {
        return fail("no peer identity is available for MIC verification");
    }

    try {
        keys_ = deriveSakeKeys(credentials_.rootSecretA,
                               credentials_.rootSecretB, randS_, randP_,
                               options_.hash);
    } catch (const std::exception& exception) {
        return fail(exception.what());
    }
    if (!verifyMic(packet, keys_, options_.hash, randS_, randP_, serverId_,
                   peerId_, true, &error)) {
        return fail(error);
    }

    bool encryptionSelected = false;
    const Attribute* spiP =
        packet.find(static_cast<std::uint8_t>(AttributeType::SpiP));
    if (spiP != nullptr) {
        encryptionSelected =
            options_.useEncryption && containsAesCbcSpi(spiP->value);
    }
    if (options_.useEncryption && spiP == nullptr) {
        encryptionSelected = false;
    }

    requestId_ = static_cast<std::uint8_t>(requestId_ + 1U);
    SakePacket confirmation;
    confirmation.code = EapCode::Request;
    confirmation.identifier = requestId_;
    confirmation.sessionId = sessionId_;
    confirmation.subtype = SakeSubtype::Confirm;

    Bytes issuedTemporaryId;
    if (encryptionSelected && options_.issueTemporaryIdentity) {
        for (std::size_t attempt = 0; attempt < 8U; ++attempt) {
            issuedTemporaryId = randomBytes(kNonceLength);
            if (temporaryIds_->issue(issuedTemporaryId)) {
                break;
            }
            issuedTemporaryId.clear();
        }
        if (issuedTemporaryId.empty()) {
            return fail("could not allocate a fresh temporary identity");
        }
        lastIssuedTemporaryId_ = issuedTemporaryId;
    } else {
        encryptionSelected = false;
    }

    if (encryptionSelected) {
        confirmation.attributes.push_back(
            attribute(AttributeType::SpiS, Bytes{kAesCbcSpi, 0}));
        const Bytes iv = randomBytes(kAesBlockLength);
        const SealedAttributes sealed = sealAttributes(
            keys_, {attribute(AttributeType::NextTemporaryId,
                              issuedTemporaryId)},
            iv, options_.hash);
        confirmation.attributes.push_back(attribute(AttributeType::Iv, iv));
        confirmation.attributes.push_back(
            attribute(AttributeType::EncryptedData, sealed.ciphertext));
    }
    confirmation.attributes.push_back(
        attribute(AttributeType::MicS, Bytes(kMicLength, 0)));
    fillMic(confirmation, keys_, options_.hash, randS_, randP_, serverId_,
            peerId_, false);

    expectedRequestId_ = requestId_;
    phase_ = Phase::ConfirmSent;
    StepResult result;
    result.status = Status::Continue;
    result.phase = phase_;
    result.outgoing = confirmation.serialize();
    return result;
}

StepResult SakeServer::handleConfirmResponse(const SakePacket& packet) {
    if (phase_ != Phase::ConfirmSent) {
        return fail("SAKE/Confirm response arrived in an invalid state");
    }
    std::string error;
    if (!hasOnlyAllowedAttributes(packet, {AttributeType::MicP}, &error)) {
        return fail(error);
    }
    const Attribute* mic =
        packet.find(static_cast<std::uint8_t>(AttributeType::MicP));
    if (!validateMic(mic, "AT_MIC_P", &error)) {
        return fail(error);
    }
    if (!verifyMic(packet, keys_, options_.hash, randS_, randP_, serverId_,
                   peerId_, true, &error)) {
        return fail(error);
    }

    phase_ = Phase::Authenticated;
    StepResult result;
    result.status = Status::Success;
    result.phase = phase_;
    result.outgoing = eapSuccess(requestId_);
    return result;
}

SakePeer::SakePeer(Credentials credentials, MachineOptions options,
                   const Bytes& temporaryIdentity)
    : credentials_(std::move(credentials)),
      options_(options),
      peerId_(credentials_.peerId),
      serverId_(credentials_.serverId),
      temporaryIdentity_(temporaryIdentity) {
    if (credentials_.rootSecretA.size() != 16U ||
        credentials_.rootSecretB.size() != 16U) {
        throw std::invalid_argument(
            "both EAP-SAKE root secrets must be exactly 16 bytes");
    }
}

StepResult SakePeer::fail(const std::string& error) {
    phase_ = Phase::Failed;
    keys_ = SakeKeys{};
    StepResult result;
    result.status = Status::Failure;
    result.phase = phase_;
    result.error = error;
    return result;
}

StepResult SakePeer::process(const Bytes& packet) {
    if (phase_ == Phase::Failed) {
        return fail("EAP-SAKE peer session is already failed");
    }
    if (isPlainEapSuccessOrFailure(packet)) {
        if (packet[0] == static_cast<std::uint8_t>(EapCode::Success)) {
            return handleSuccess(packet);
        }
        return handleFailure(packet);
    }

    auto parsed = SakePacket::parse(packet);
    if (!parsed.ok) {
        return fail(parsed.error);
    }
    const SakePacket& message = parsed.packet;
    if (message.subtype == SakeSubtype::AuthReject) {
        if (phase_ != Phase::Idle && message.sessionId != sessionId_) {
            return fail("Auth-Reject belongs to a different SAKE session");
        }
        phase_ = Phase::Failed;
        keys_ = SakeKeys{};
        StepResult result;
        result.status = Status::Rejected;
        result.phase = phase_;
        result.error = "server rejected EAP-SAKE authentication";
        return result;
    }
    if (message.code != EapCode::Request) {
        return fail("peer expected an EAP Request from the server");
    }

    switch (message.subtype) {
        case SakeSubtype::Identity:
            return handleIdentityRequest(message);
        case SakeSubtype::Challenge:
            return handleChallengeRequest(message);
        case SakeSubtype::Confirm:
            return handleConfirmRequest(message);
        case SakeSubtype::AuthReject:
            break;
    }
    return fail("unexpected EAP-SAKE subtype");
}

StepResult SakePeer::handleIdentityRequest(const SakePacket& packet) {
    if (phase_ == Phase::ChallengeResponded || phase_ == Phase::ConfirmSent) {
        return fail("identity request injected during an active SAKE exchange");
    }
    if (hasCompletedSession_ && packet.sessionId == lastCompletedSessionId_) {
        return fail("identity request replays a completed SAKE session");
    }
    if (phase_ == Phase::IdentityResponded &&
        packet.sessionId == sessionId_) {
        return fail("duplicate SAKE/Identity request");
    }
    if (packet.sessionId != sessionId_ ||
        phase_ == Phase::Idle || phase_ == Phase::Authenticated ||
        phase_ == Phase::Failed) {
        sessionId_ = packet.sessionId;
    }
    expectedRequestId_ = packet.identifier;
    pendingTemporaryIdentity_.clear();

    std::string error;
    if (!hasOnlyAllowedAttributes(
            packet,
            {AttributeType::AnyIdReq, AttributeType::PermIdReq,
             AttributeType::ServerId},
            &error)) {
        return fail(error);
    }
    const bool anyRequest =
        packet.find(static_cast<std::uint8_t>(AttributeType::AnyIdReq)) != nullptr;
    const bool permanentRequest =
        packet.find(static_cast<std::uint8_t>(AttributeType::PermIdReq)) != nullptr;
    if (anyRequest == permanentRequest) {
        return fail("SAKE/Identity request must contain exactly one identity request attribute");
    }
    const Attribute* receivedServerId =
        packet.find(static_cast<std::uint8_t>(AttributeType::ServerId));
    if (receivedServerId != nullptr) {
        if (receivedServerId->value.empty()) {
            return fail("AT_SERVERID must not be empty");
        }
        if (!serverId_.empty() &&
            !constantTimeEqual(receivedServerId->value, serverId_)) {
            return fail("AT_SERVERID does not match the configured server");
        }
        serverId_ = receivedServerId->value;
    }

    Bytes responseIdentity;
    if (permanentRequest) {
        responseIdentity = credentials_.permanentPeerId.empty()
                               ? credentials_.peerId
                               : credentials_.permanentPeerId;
    } else if (!temporaryIdentity_.empty()) {
        responseIdentity = temporaryIdentity_;
        temporaryIdentity_.clear();
    } else {
        responseIdentity = credentials_.peerId;
    }
    if (responseIdentity.empty()) {
        return fail("peer has no identity to answer the SAKE/Identity request");
    }
    peerId_ = responseIdentity;

    SakePacket response;
    response.code = EapCode::Response;
    response.identifier = packet.identifier;
    response.sessionId = packet.sessionId;
    response.subtype = SakeSubtype::Identity;
    response.attributes.push_back(
        attribute(AttributeType::PeerId, responseIdentity));

    phase_ = Phase::IdentityResponded;
    StepResult result;
    result.status = Status::Continue;
    result.phase = phase_;
    result.outgoing = response.serialize();
    return result;
}

StepResult SakePeer::handleChallengeRequest(const SakePacket& packet) {
    if (phase_ == Phase::ChallengeResponded || phase_ == Phase::ConfirmSent) {
        return fail("challenge request injected during an active SAKE exchange");
    }
    if (hasCompletedSession_ && packet.sessionId == lastCompletedSessionId_) {
        return fail("challenge request replays a completed SAKE session");
    }
    if (phase_ == Phase::IdentityResponded &&
        packet.sessionId != sessionId_) {
        return fail("challenge Session ID does not match the identity exchange");
    }
    if (phase_ == Phase::Idle || phase_ == Phase::Authenticated ||
        phase_ == Phase::Failed) {
        sessionId_ = packet.sessionId;
    }
    expectedRequestId_ = packet.identifier;
    pendingTemporaryIdentity_.clear();

    std::string error;
    if (!hasOnlyAllowedAttributes(
            packet, {AttributeType::RandS, AttributeType::ServerId}, &error)) {
        return fail(error);
    }
    const Attribute* randS =
        packet.find(static_cast<std::uint8_t>(AttributeType::RandS));
    if (!validateNonce(randS, "AT_RAND_S", &error)) {
        return fail(error);
    }
    randS_ = randS->value;
    const Attribute* receivedServerId =
        packet.find(static_cast<std::uint8_t>(AttributeType::ServerId));
    if (receivedServerId != nullptr) {
        if (receivedServerId->value.empty()) {
            return fail("AT_SERVERID must not be empty");
        }
        if (!serverId_.empty() &&
            !constantTimeEqual(receivedServerId->value, serverId_)) {
            return fail("AT_SERVERID does not match the configured server");
        }
        serverId_ = receivedServerId->value;
    }
    if (peerId_.empty()) {
        return fail("peer identity is not configured");
    }

    randP_ = randomBytes(kNonceLength);
    try {
        keys_ = deriveSakeKeys(credentials_.rootSecretA,
                               credentials_.rootSecretB, randS_, randP_,
                               options_.hash);
    } catch (const std::exception& exception) {
        return fail(exception.what());
    }

    SakePacket response;
    response.code = EapCode::Response;
    response.identifier = packet.identifier;
    response.sessionId = packet.sessionId;
    response.subtype = SakeSubtype::Challenge;
    response.attributes.push_back(attribute(AttributeType::RandP, randP_));
    response.attributes.push_back(attribute(AttributeType::PeerId, peerId_));
    if (options_.useEncryption) {
        response.attributes.push_back(
            attribute(AttributeType::SpiP, Bytes{kAesCbcSpi, 0}));
    }
    response.attributes.push_back(
        attribute(AttributeType::MicP, Bytes(kMicLength, 0)));
    fillMic(response, keys_, options_.hash, randS_, randP_, serverId_, peerId_,
            true);

    phase_ = Phase::ChallengeResponded;
    StepResult result;
    result.status = Status::Continue;
    result.phase = phase_;
    result.outgoing = response.serialize();
    return result;
}

StepResult SakePeer::handleConfirmRequest(const SakePacket& packet) {
    if (phase_ != Phase::ChallengeResponded) {
        return fail("SAKE/Confirm arrived before the peer Challenge response");
    }
    if (packet.sessionId != sessionId_) {
        return fail("SAKE Session ID is not in lockstep");
    }
    if (packet.identifier != expectedRequestId_ + 1U) {
        return fail("EAP Identifier is not in lockstep");
    }

    std::string error;
    if (!hasOnlyAllowedAttributes(
            packet,
            {AttributeType::SpiS, AttributeType::Iv,
             AttributeType::EncryptedData, AttributeType::MicS},
            &error)) {
        return fail(error);
    }
    const Attribute* mic =
        packet.find(static_cast<std::uint8_t>(AttributeType::MicS));
    if (!validateMic(mic, "AT_MIC_S", &error)) {
        return fail(error);
    }
    if (!verifyMic(packet, keys_, options_.hash, randS_, randP_, serverId_,
                   peerId_, false, &error)) {
        return fail(error);
    }

    const Attribute* spiS =
        packet.find(static_cast<std::uint8_t>(AttributeType::SpiS));
    const Attribute* iv =
        packet.find(static_cast<std::uint8_t>(AttributeType::Iv));
    const Attribute* encrypted =
        packet.find(static_cast<std::uint8_t>(AttributeType::EncryptedData));
    if (iv != nullptr && encrypted == nullptr) {
        return fail("AT_IV is present without AT_ENCR_DATA");
    }

    Bytes nextTemporaryIdentity;
    if (encrypted != nullptr) {
        if (spiS == nullptr) {
            return fail("encrypted SAKE data is missing AT_SPI_S");
        }
        if (!containsAesCbcSpi(spiS->value)) {
            return fail("server selected an unsupported SAKE ciphersuite");
        }
        if (iv == nullptr) {
            return fail("encrypted SAKE data is missing AT_IV");
        }
        auto opened = openAttributes(keys_, iv->value, encrypted->value,
                                     options_.hash);
        if (!opened.ok) {
            return fail(opened.error);
        }
        std::size_t nextCount = 0;
        for (const auto& inner : opened.attributes) {
            if (inner.type < 128U) {
                return fail("mandatory attribute injected inside AT_ENCR_DATA");
            }
            if (inner.type ==
                static_cast<std::uint8_t>(AttributeType::NextTemporaryId)) {
                ++nextCount;
                if (inner.value.empty()) {
                    return fail("AT_NEXT_TMPID must not be empty");
                }
                nextTemporaryIdentity = inner.value;
            } else if (inner.type !=
                           static_cast<std::uint8_t>(AttributeType::MskLifetime) &&
                       inner.type !=
                           static_cast<std::uint8_t>(AttributeType::Padding)) {
                if (inner.type <=
                    static_cast<std::uint8_t>(AttributeType::MskLifetime)) {
                    return fail("unexpected attribute inside AT_ENCR_DATA");
                }
            }
        }
        if (nextCount > 1U) {
            return fail("duplicate AT_NEXT_TMPID inside AT_ENCR_DATA");
        }
        if (!nextTemporaryIdentity.empty() &&
            (constantTimeEqual(nextTemporaryIdentity, temporaryIdentity_) ||
             constantTimeEqual(nextTemporaryIdentity,
                               pendingTemporaryIdentity_))) {
            return fail("temporary identity was replayed or reused");
        }
    } else if (spiS != nullptr) {
        if (!containsAesCbcSpi(spiS->value)) {
            return fail("server selected an unsupported SAKE ciphersuite");
        }
    } else if (iv != nullptr) {
        return fail("AT_IV is present without AT_ENCR_DATA");
    }

    SakePacket response;
    response.code = EapCode::Response;
    response.identifier = packet.identifier;
    response.sessionId = packet.sessionId;
    response.subtype = SakeSubtype::Confirm;
    response.attributes.push_back(
        attribute(AttributeType::MicP, Bytes(kMicLength, 0)));
    fillMic(response, keys_, options_.hash, randS_, randP_, serverId_, peerId_,
            true);

    pendingTemporaryIdentity_ = nextTemporaryIdentity;
    phase_ = Phase::ConfirmSent;
    StepResult result;
    result.status = Status::Continue;
    result.phase = phase_;
    result.outgoing = response.serialize();
    return result;
}

StepResult SakePeer::handleSuccess(const Bytes& packet) {
    if (!validPlainEap(packet)) {
        return fail("malformed EAP Success packet");
    }
    if (phase_ != Phase::ConfirmSent) {
        return fail("EAP Success received before the peer completed Confirm");
    }
    if (packet[1] != expectedRequestId_ + 1U) {
        return fail("EAP Success Identifier is not in lockstep");
    }
    if (!pendingTemporaryIdentity_.empty()) {
        temporaryIdentity_ = pendingTemporaryIdentity_;
        pendingTemporaryIdentity_.clear();
    }
    lastCompletedSessionId_ = sessionId_;
    hasCompletedSession_ = true;
    phase_ = Phase::Authenticated;
    StepResult result;
    result.status = Status::Success;
    result.phase = phase_;
    return result;
}

StepResult SakePeer::handleFailure(const Bytes& packet) {
    if (!validPlainEap(packet)) {
        return fail("malformed EAP Failure packet");
    }
    phase_ = Phase::Failed;
    keys_ = SakeKeys{};
    StepResult result;
    result.status = Status::Failure;
    result.phase = phase_;
    result.error = "server reported EAP failure";
    return result;
}

}  // namespace sake
