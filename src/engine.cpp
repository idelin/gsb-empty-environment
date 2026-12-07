#include "pkmv2/engine.hpp"

#include "pkmv2/ccm.hpp"
#include "pkmv2/cmac.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace pkmv2 {

namespace {

void appendU8(Bytes& output, std::uint8_t value) {
    output.push_back(value);
}

void appendBe16(Bytes& output, std::uint16_t value) {
    Byte bytes[2];
    storeBe16(bytes, value);
    output.insert(output.end(), bytes, bytes + sizeof(bytes));
}

void appendBe32(Bytes& output, std::uint32_t value) {
    Byte bytes[4];
    storeBe32(bytes, value);
    output.insert(output.end(), bytes, bytes + sizeof(bytes));
}

void appendBe64(Bytes& output, std::uint64_t value) {
    Byte bytes[8];
    storeBe64(bytes, value);
    output.insert(output.end(), bytes, bytes + sizeof(bytes));
}

bool isZeroRandom(const FixedBytes<kRandomSize>& value) {
    return std::all_of(value.begin(), value.end(),
                       [](Byte byte) { return byte == 0; });
}

}  // namespace

void TekSlot::wipe() {
    secureZero(tek);
    installed = false;
    rxWindow.reset();
    nextTxPn = 1;
    pnLocked = false;
}

Pkmv2Engine::Pkmv2Engine(EngineConfig config) : config_(std::move(config)) {
    if (config_.akId.empty() || config_.akId.size() > 64U) {
        throw std::invalid_argument("PKMv2 AKID must contain 1..64 bytes");
    }
    if (config_.ak.size() != kAes128KeySize) {
        throw std::invalid_argument("PKMv2 AK must be AES-128 sized");
    }
    if (config_.tekLifetimeMillis == 0 || config_.overlapMillis == 0) {
        throw std::invalid_argument("PKMv2 key lifetimes must be non-zero");
    }
    if (config_.pnRekeyThreshold < 2U ||
        config_.pnRekeyThreshold > kPnHardLimit) {
        throw std::invalid_argument("PKMv2 PN rekey threshold is out of range");
    }
    if (!config_.clock) {
        config_.clock = defaultClock();
    }
    if (!config_.random) {
        config_.random = defaultRandom();
    }

    ak_.id = config_.akId;
    ak_.ak = config_.ak;

    Bytes macLabel = makeBytes("PKMv2/CMAC-Key/v1");
    macLabel.insert(macLabel.end(), ak_.id.begin(), ak_.id.end());
    ak_.macKey = aesCmac(ak_.ak, macLabel);

    Bytes kekLabel = makeBytes("PKMv2/KEK/v1");
    kekLabel.insert(kekLabel.end(), ak_.id.begin(), ak_.id.end());
    ak_.kek = aesCmac(ak_.ak, kekLabel);
}

Pkmv2Engine::~Pkmv2Engine() {
    for (auto& entry : sas_) {
        wipeSa(entry.second);
    }
    secureZero(ak_.ak);
    secureZero(ak_.macKey);
    secureZero(ak_.kek);
}

SaState* Pkmv2Engine::findSa(std::uint16_t said) {
    auto iterator = sas_.find(said);
    return iterator == sas_.end() ? nullptr : &iterator->second;
}

const SaState* Pkmv2Engine::findSa(std::uint16_t said) const {
    auto iterator = sas_.find(said);
    return iterator == sas_.end() ? nullptr : &iterator->second;
}

SaState& Pkmv2Engine::createSa(std::uint16_t said) {
    SaState& state = sas_[said];
    state.said = said;
    if (state.suite != Suite::AesCcm128) {
        state.suite = config_.suite;
    }
    return state;
}

void Pkmv2Engine::signControl(ControlMessage& message) const {
    const Bytes input = buildControlMacInput(message);
    message.mac = aesCmac(ak_.macKey, input);
}

bool Pkmv2Engine::verifyControlMac(const ControlMessage& message) const {
    const Bytes input = buildControlMacInput(message);
    const FixedBytes<kCmacTagSize> expected = aesCmac(ak_.macKey, input);
    return constantTimeEquals(expected, message.mac);
}

Bytes Pkmv2Engine::keyWrapAad(const ControlMessage& parent,
                              const TekOffer& offer) const {
    Bytes aad = makeBytes("PKMv2/TEK-WRAP-AAD/v1");
    appendU8(aad, kControlVersion);
    appendU8(aad, static_cast<std::uint8_t>(parent.type));
    appendBe16(aad, parent.said);
    appendBe16(aad, static_cast<std::uint16_t>(parent.akId.size()));
    aad.insert(aad.end(), parent.akId.begin(), parent.akId.end());
    aad.insert(aad.end(), parent.bsRandom.begin(), parent.bsRandom.end());
    aad.insert(aad.end(), parent.msRandom.begin(), parent.msRandom.end());
    appendU8(aad, static_cast<std::uint8_t>(parent.suite));
    appendU8(aad, parent.eks);
    appendBe32(aad, parent.sequence);
    appendU8(aad, offer.eks);
    appendBe64(aad, offer.lifetimeMillis);
    aad.insert(aad.end(), offer.wrapNonce.begin(), offer.wrapNonce.end());
    return aad;
}

Status Pkmv2Engine::wrapTek(const ControlMessage& parent,
                            std::uint8_t eks,
                            const FixedBytes<kAes128KeySize>& tek,
                            TekOffer& offer) const {
    offer = TekOffer{};
    offer.eks = static_cast<Byte>(eks & 0x03U);
    offer.lifetimeMillis = config_.tekLifetimeMillis;
    offer.wrapNonce = config_.random->generateFixed<kCcmNonceLength>();

    const Bytes aad = keyWrapAad(parent, offer);
    const Bytes plaintext(tek.begin(), tek.end());
    offer.wrappedKey = ccmSeal(ak_.kek, offer.wrapNonce, aad, plaintext);
    if (offer.wrappedKey.empty()) {
        return Status(Error::CryptoFailed, "TEK wrap failed");
    }
    return Status();
}

Status Pkmv2Engine::unwrapTek(const ControlMessage& parent,
                             const TekOffer& offer,
                             FixedBytes<kAes128KeySize>& tek) const {
    const Bytes aad = keyWrapAad(parent, offer);
    Bytes plaintext;
    if (!ccmOpen(ak_.kek, offer.wrapNonce, aad, offer.wrappedKey, plaintext) ||
        plaintext.size() != kAes128KeySize) {
        return Status(Error::KeyUnwrapFailed, "TEK CCM authentication failed");
    }
    std::memcpy(tek.data(), plaintext.data(), kAes128KeySize);
    return Status();
}

void Pkmv2Engine::destroySlot(std::optional<TekSlot>& slot) {
    if (slot.has_value()) {
        slot->wipe();
        slot.reset();
    }
}

void Pkmv2Engine::wipeSa(SaState& sa) {
    destroySlot(sa.slots[0]);
    destroySlot(sa.slots[1]);
    secureZero(sa.bsRandom);
    secureZero(sa.msRandom);
    sa.handshake.reset();
    sa.rotation.reset();
    sa.established = false;
}

std::uint8_t Pkmv2Engine::nextRotationEks(const SaState& sa) const {
    return static_cast<std::uint8_t>((sa.activeEks + 1U) & 0x03U);
}

Status Pkmv2Engine::checkTranscript(const ControlMessage& message,
                                     const SaState& sa) const {
    if (message.suite != sa.suite || message.suite != config_.suite) {
        return Status(Error::SuiteMismatch, "suite transcript mismatch");
    }
    if (!constantTimeEquals(message.bsRandom, sa.bsRandom) ||
        !constantTimeEquals(message.msRandom, sa.msRandom)) {
        return Status(Error::RandomMismatch, "random transcript mismatch");
    }
    return Status();
}

Status Pkmv2Engine::findUsableSlot(SaState& sa,
                                   std::uint8_t eks,
                                   TekSlot*& slot) {
    slot = nullptr;
    if (eks >= kEksCount) {
        return Status(Error::EksInvalid, "EKS=" + std::to_string(eks));
    }
    if (sa.revokedEks.test(eks)) {
        return Status(Error::EksRevoked, "EKS " + std::to_string(eks));
    }
    std::optional<TekSlot>& candidate = sa.slots[eks & 1U];
    if (!candidate.has_value() || !candidate->installed ||
        candidate->eks != eks) {
        if (sa.retiredEks.test(eks)) {
            return Status(Error::EksExpired, "EKS " + std::to_string(eks));
        }
        return Status(Error::EksUnknown, "EKS " + std::to_string(eks));
    }
    if (candidate->expiresAtMillis <= config_.clock->nowMillis()) {
        return Status(Error::EksExpired, "EKS " + std::to_string(eks));
    }
    slot = &*candidate;
    return Status();
}

Status Pkmv2Engine::findUsableSlot(const SaState& sa,
                                   std::uint8_t eks,
                                   const TekSlot*& slot) const {
    slot = nullptr;
    if (eks >= kEksCount) {
        return Status(Error::EksInvalid, "EKS=" + std::to_string(eks));
    }
    if (sa.revokedEks.test(eks)) {
        return Status(Error::EksRevoked, "EKS " + std::to_string(eks));
    }
    const std::optional<TekSlot>& candidate = sa.slots[eks & 1U];
    if (!candidate.has_value() || !candidate->installed ||
        candidate->eks != eks) {
        if (sa.retiredEks.test(eks)) {
            return Status(Error::EksExpired, "EKS " + std::to_string(eks));
        }
        return Status(Error::EksUnknown, "EKS " + std::to_string(eks));
    }
    if (candidate->expiresAtMillis <= config_.clock->nowMillis()) {
        return Status(Error::EksExpired, "EKS " + std::to_string(eks));
    }
    slot = &*candidate;
    return Status();
}

Status Pkmv2Engine::applyRotation(SaState& sa,
                                 std::uint8_t newEks,
                                 const FixedBytes<kAes128KeySize>& newTek,
                                 std::uint64_t nowMillis) {
    if (newEks >= kEksCount) {
        return Status(Error::EksInvalid);
    }
    if (sa.revokedEks.test(newEks)) {
        return Status(Error::EksRevoked, "candidate EKS was revoked");
    }

    const std::size_t targetIndex = newEks & 1U;
    if (sa.slots[targetIndex].has_value()) {
        const std::uint8_t oldEks = sa.slots[targetIndex]->eks;
        destroySlot(sa.slots[targetIndex]);
        if (oldEks != newEks) {
            sa.retiredEks.set(oldEks);
        }
    }

    TekSlot newSlot(config_.replayWindowBits);
    newSlot.installed = true;
    newSlot.eks = newEks;
    newSlot.generation = ++sa.installationGeneration;
    newSlot.tek = newTek;
    newSlot.issuedAtMillis = nowMillis;
    newSlot.expiresAtMillis = nowMillis + config_.tekLifetimeMillis;
    newSlot.nextTxPn = 1;
    sa.slots[targetIndex] = std::move(newSlot);

    const std::size_t activeIndex = sa.activeEks & 1U;
    if (sa.slots[activeIndex].has_value() &&
        sa.slots[activeIndex]->installed) {
        TekSlot& previousActive = *sa.slots[activeIndex];
        previousActive.expiresAtMillis =
            std::min(previousActive.expiresAtMillis,
                     nowMillis + config_.overlapMillis);
    }

    sa.activeEks = newEks;
    return Status();
}

Status Pkmv2Engine::startChallenge(std::uint16_t said,
                                    ControlMessage& challenge) {
    if (config_.role != Role::Bs) {
        return Status(Error::MessageRoleMismatch, "only BS starts challenge");
    }

    challenge = ControlMessage{};
    challenge.type = ControlType::SaTekChallenge;
    challenge.said = said;
    challenge.akId = ak_.id;
    challenge.bsRandom = config_.random->generateFixed<kRandomSize>();
    challenge.msRandom.fill(0);
    challenge.suite = config_.suite;
    challenge.eks = 0;
    challenge.sequence = 0;
    signControl(challenge);

    SaState& sa = createSa(said);
    sa.suite = config_.suite;
    if (sa.createdAtMillis == 0) {
        sa.createdAtMillis = config_.clock->nowMillis();
    }
    sa.handshake.emplace();
    sa.handshake->lastMessage = ControlType::SaTekChallenge;
    sa.handshake->bsRandom = challenge.bsRandom;
    return Status();
}

Status Pkmv2Engine::buildKeyRequest(std::uint16_t said,
                                    ControlMessage& request) {
    if (config_.role != Role::Ms) {
        return Status(Error::MessageRoleMismatch, "only MS sends Key-Request");
    }
    SaState* sa = findSa(said);
    if (sa == nullptr) {
        return Status(Error::UnknownSa);
    }
    if (!sa->established) {
        return Status(Error::HandshakeIncomplete);
    }
    if (sa->rotation.has_value()) {
        return Status(Error::InvalidState, "Key-Request is already pending");
    }

    const std::uint32_t sequence = sa->controlSequence + 1U;
    sa->controlSequence = sequence;

    request = ControlMessage{};
    request.type = ControlType::KeyRequest;
    request.said = said;
    request.akId = ak_.id;
    request.bsRandom = sa->bsRandom;
    request.msRandom = sa->msRandom;
    request.suite = sa->suite;
    request.eks = sa->activeEks;
    request.sequence = sequence;
    signControl(request);

    sa->rotation = RotationRequestState{sequence, sa->activeEks};
    return Status();
}

Status Pkmv2Engine::handleChallenge(const ControlMessage& message,
                                   std::optional<ControlMessage>& reply) {
    if (message.type != ControlType::SaTekChallenge || !message.teks.empty() ||
        message.eks != 0 || message.sequence != 0) {
        return Status(Error::HandshakeOrder, "malformed challenge stage");
    }
    if (isZeroRandom(message.bsRandom)) {
        return Status(Error::RandomMismatch, "BS_Random is zero");
    }
    if (!isZeroRandom(message.msRandom)) {
        return Status(Error::RandomMismatch,
                       "challenge must not carry MS_Random");
    }

    SaState& sa = createSa(message.said);
    sa.suite = message.suite;
    if (sa.createdAtMillis == 0) {
        sa.createdAtMillis = config_.clock->nowMillis();
    }

    FixedBytes<kRandomSize> msRandom{};
    for (int attempt = 0; attempt < 4 && isZeroRandom(msRandom); ++attempt) {
        msRandom = config_.random->generateFixed<kRandomSize>();
    }
    if (isZeroRandom(msRandom)) {
        return Status(Error::CryptoFailed, "failed to generate MS_Random");
    }

    sa.handshake.emplace();
    sa.handshake->lastMessage = ControlType::SaTekRequest;
    sa.handshake->bsRandom = message.bsRandom;
    sa.handshake->msRandom = msRandom;

    ControlMessage request;
    request.type = ControlType::SaTekRequest;
    request.said = message.said;
    request.akId = ak_.id;
    request.bsRandom = message.bsRandom;
    request.msRandom = msRandom;
    request.suite = message.suite;
    request.eks = 0;
    request.sequence = 0;
    signControl(request);
    reply.emplace(std::move(request));
    return Status();
}

Status Pkmv2Engine::handleRequest(const ControlMessage& message,
                                 std::optional<ControlMessage>& reply) {
    SaState* sa = findSa(message.said);
    if (sa == nullptr) {
        return Status(Error::UnknownSa);
    }
    if (!sa->handshake.has_value()) {
        return Status(Error::HandshakeOrder, "no challenge transcript");
    }
    if (message.type != ControlType::SaTekRequest || !message.teks.empty() ||
        message.eks != 0 || message.sequence != 0) {
        return Status(Error::HandshakeOrder, "malformed request stage");
    }
    if (isZeroRandom(message.msRandom)) {
        return Status(Error::RandomMismatch, "MS_Random is zero");
    }
    if (!constantTimeEquals(message.bsRandom, sa->handshake->bsRandom)) {
        return Status(Error::RandomMismatch,
                       "request BS_Random differs from challenge");
    }

    ControlMessage response;
    response.type = ControlType::SaTekResponse;
    response.said = message.said;
    response.akId = ak_.id;
    response.bsRandom = message.bsRandom;
    response.msRandom = message.msRandom;
    response.suite = message.suite;
    response.eks = 0;
    response.sequence = 0;

    const FixedBytes<kAes128KeySize> tek0 =
        config_.random->generateFixed<kAes128KeySize>();
    const FixedBytes<kAes128KeySize> tek1 =
        config_.random->generateFixed<kAes128KeySize>();

    TekOffer offer0;
    TekOffer offer1;
    Status wrap0 = wrapTek(response, 0, tek0, offer0);
    if (!wrap0) return wrap0;
    Status wrap1 = wrapTek(response, 1, tek1, offer1);
    if (!wrap1) return wrap1;
    response.teks.push_back(std::move(offer0));
    response.teks.push_back(std::move(offer1));
    signControl(response);

    const std::uint64_t now = config_.clock->nowMillis();
    destroySlot(sa->slots[0]);
    destroySlot(sa->slots[1]);

    sa->established = true;
    sa->suite = message.suite;
    sa->bsRandom = message.bsRandom;
    sa->msRandom = message.msRandom;
    sa->handshake.reset();
    sa->rotation.reset();
    sa->revokedEks.reset();
    sa->retiredEks.reset();

    const std::uint32_t baseGeneration = sa->installationGeneration;
    TekSlot slot0(config_.replayWindowBits);
    slot0.installed = true;
    slot0.eks = 0;
    slot0.generation = baseGeneration + 1;
    slot0.tek = tek0;
    slot0.issuedAtMillis = now;
    slot0.expiresAtMillis = now + config_.tekLifetimeMillis;
    sa->slots[0] = std::move(slot0);

    TekSlot slot1(config_.replayWindowBits);
    slot1.installed = true;
    slot1.eks = 1;
    slot1.generation = baseGeneration + 2;
    slot1.tek = tek1;
    slot1.issuedAtMillis = now;
    slot1.expiresAtMillis = now + config_.tekLifetimeMillis;
    sa->slots[1] = std::move(slot1);
    sa->installationGeneration = baseGeneration + 2;
    sa->activeEks = 0;

    reply.emplace(std::move(response));
    return Status();
}

Status Pkmv2Engine::handleResponse(const ControlMessage& message,
                                   std::optional<ControlMessage>& reply) {
    SaState* sa = findSa(message.said);
    if (sa == nullptr) {
        return Status(Error::UnknownSa);
    }
    if (!sa->handshake.has_value()) {
        return Status(Error::HandshakeOrder, "no request transcript");
    }
    if (message.type != ControlType::SaTekResponse ||
        message.teks.size() != 2U || message.eks != 0 ||
        message.sequence != 0) {
        return Status(Error::TekEncodingInvalid, "malformed SA-TEK-Response");
    }

    const HandshakeSession& handshake = *sa->handshake;
    if (!constantTimeEquals(message.bsRandom, handshake.bsRandom) ||
        !constantTimeEquals(message.msRandom, handshake.msRandom)) {
        return Status(Error::RandomMismatch,
                       "response randoms differ from handshake transcript");
    }

    FixedBytes<kAes128KeySize> keys[2]{};
    for (std::size_t i = 0; i < message.teks.size(); ++i) {
        const TekOffer& offer = message.teks[i];
        if (offer.eks != static_cast<std::uint8_t>(i) ||
            offer.lifetimeMillis == 0 ||
            offer.wrappedKey.size() < kCcmTagSize + kAes128KeySize) {
            return Status(Error::TekEncodingInvalid, "bad TEK offer at index");
        }
        Status unwrap = unwrapTek(message, offer, keys[i]);
        if (!unwrap) {
            return unwrap;
        }
    }

    const std::uint64_t now = config_.clock->nowMillis();
    const std::uint32_t baseGeneration = sa->installationGeneration;
    std::array<std::optional<TekSlot>, 2> tentativeSlots;
    for (std::size_t i = 0; i < 2; ++i) {
        TekSlot slot(config_.replayWindowBits);
        slot.installed = true;
        slot.eks = static_cast<std::uint8_t>(i);
        slot.generation = baseGeneration + static_cast<std::uint32_t>(i) + 1U;
        slot.tek = keys[i];
        slot.issuedAtMillis = now;
        slot.expiresAtMillis = now + message.teks[i].lifetimeMillis;
        tentativeSlots[i] = std::move(slot);
    }

    destroySlot(sa->slots[0]);
    destroySlot(sa->slots[1]);
    sa->slots = std::move(tentativeSlots);
    sa->established = true;
    sa->suite = message.suite;
    sa->bsRandom = message.bsRandom;
    sa->msRandom = message.msRandom;
    sa->activeEks = message.eks;
    sa->installationGeneration = baseGeneration + 2U;
    sa->handshake.reset();
    sa->rotation.reset();
    sa->revokedEks.reset();
    sa->retiredEks.reset();
    reply.reset();
    return Status();
}

Status Pkmv2Engine::handleKeyRequest(const ControlMessage& message,
                                     std::optional<ControlMessage>& reply) {
    SaState* sa = findSa(message.said);
    if (sa == nullptr) {
        return Status(Error::UnknownSa);
    }
    if (!sa->established) {
        return Status(Error::HandshakeIncomplete, "Key-Request before SA established");
    }
    if (message.type != ControlType::KeyRequest || !message.teks.empty() ||
        message.sequence == 0) {
        return Status(Error::RotationSequenceMismatch, "malformed Key-Request");
    }
    Status transcript = checkTranscript(message, *sa);
    if (!transcript) return transcript;
    if (message.eks != sa->activeEks) {
        return Status(Error::EksInvalid,
                      "Key-Request EKS does not match active slot");
    }

    const std::uint8_t newEks = nextRotationEks(*sa);
    if (sa->revokedEks.test(newEks)) {
        return Status(Error::NoAvailableEks,
                      "next EKS was revoked; full rehandshake required");
    }

    ControlMessage keyReply;
    keyReply.type = ControlType::KeyReply;
    keyReply.said = message.said;
    keyReply.akId = ak_.id;
    keyReply.bsRandom = message.bsRandom;
    keyReply.msRandom = message.msRandom;
    keyReply.suite = message.suite;
    keyReply.eks = newEks;
    keyReply.sequence = message.sequence;

    const FixedBytes<kAes128KeySize> newTek =
        config_.random->generateFixed<kAes128KeySize>();
    TekOffer offer;
    Status wrap = wrapTek(keyReply, newEks, newTek, offer);
    if (!wrap) return wrap;
    keyReply.teks.push_back(std::move(offer));
    signControl(keyReply);

    Status rotation =
        applyRotation(*sa, newEks, newTek, config_.clock->nowMillis());
    if (!rotation) return rotation;

    reply.emplace(std::move(keyReply));
    return Status();
}

Status Pkmv2Engine::handleKeyReply(const ControlMessage& message,
                                   std::optional<ControlMessage>& reply) {
    SaState* sa = findSa(message.said);
    if (sa == nullptr) {
        return Status(Error::UnknownSa);
    }
    if (!sa->established) {
        return Status(Error::HandshakeIncomplete, "Key-Reply before SA established");
    }
    if (!sa->rotation.has_value()) {
        return Status(Error::HandshakeOrder, "no pending Key-Request");
    }
    if (message.type != ControlType::KeyReply || message.teks.size() != 1U) {
        return Status(Error::TekEncodingInvalid, "malformed Key-Reply");
    }
    if (message.sequence != sa->rotation->sequence) {
        return Status(Error::RotationSequenceMismatch, "sequence mismatch");
    }

    const TekOffer& offer = message.teks[0];
    if (offer.eks != message.eks) {
        return Status(Error::EksInvalid, "offer EKS differs from message EKS");
    }
    const std::uint8_t expectedEks = nextRotationEks(*sa);
    if (message.eks != expectedEks) {
        return Status(Error::EksInvalid,
                      "Key-Reply does not advance EKS from active slot");
    }
    if (sa->revokedEks.test(message.eks)) {
        return Status(Error::EksRevoked, "Key-Reply revives a revoked EKS");
    }
    Status transcript = checkTranscript(message, *sa);
    if (!transcript) return transcript;
    if (offer.lifetimeMillis == 0 ||
        offer.wrappedKey.size() < kCcmTagSize + kAes128KeySize) {
        return Status(Error::TekEncodingInvalid, "bad rotated TEK offer");
    }

    FixedBytes<kAes128KeySize> newTek{};
    Status unwrap = unwrapTek(message, offer, newTek);
    if (!unwrap) return unwrap;

    Status rotation =
        applyRotation(*sa, message.eks, newTek, config_.clock->nowMillis());
    if (!rotation) return rotation;
    sa->rotation.reset();
    reply.reset();
    return Status();
}

Status Pkmv2Engine::handleControl(const ControlMessage& message,
                                 std::optional<ControlMessage>& reply) {
    reply.reset();
    if (message.akId != ak_.id) {
        return Status(Error::AkidMismatch, "message AKID is not bound to engine");
    }
    if (message.suite != config_.suite) {
        return Status(Error::SuiteMismatch, "unsupported or downgraded suite");
    }
    if (!verifyControlMac(message)) {
        return Status(Error::MacInvalid, "CMAC binding verification failed");
    }

    if (config_.role == Role::Bs) {
        switch (message.type) {
            case ControlType::SaTekChallenge:
            case ControlType::SaTekResponse:
            case ControlType::KeyReply:
                return Status(Error::MessageRoleMismatch,
                              "BS cannot process this MS-to-BS message");
            case ControlType::SaTekRequest:
                return handleRequest(message, reply);
            case ControlType::KeyRequest:
                return handleKeyRequest(message, reply);
        }
    } else {
        switch (message.type) {
            case ControlType::SaTekRequest:
            case ControlType::KeyRequest:
                return Status(Error::MessageRoleMismatch,
                              "MS cannot process this MS-to-BS message");
            case ControlType::SaTekChallenge:
                return handleChallenge(message, reply);
            case ControlType::SaTekResponse:
                return handleResponse(message, reply);
            case ControlType::KeyReply:
                return handleKeyReply(message, reply);
        }
    }
    return Status(Error::UnknownControlType);
}

Status Pkmv2Engine::dispatchWire(const Bytes& wireIn, Bytes& wireOut) {
    wireOut.clear();
    ControlMessage message;
    Status decoded = decodeControlMessage(wireIn, message);
    if (!decoded) {
        return decoded;
    }

    std::optional<ControlMessage> reply;
    Status handled = handleControl(message, reply);
    if (!handled) {
        return handled;
    }
    if (reply.has_value()) {
        wireOut = encodeControlMessage(*reply);
    }
    return Status();
}

Status Pkmv2Engine::protect(DataFrame& frame, const Bytes& plaintext) {
    if (frame.eks >= kEksCount) {
        return Status(Error::EksInvalid);
    }
    SaState* sa = findSa(frame.said);
    if (sa == nullptr) {
        return Status(Error::UnknownSa);
    }
    if (!sa->established) {
        return Status(Error::HandshakeIncomplete,
                       "data frame before completed SA-TEK handshake");
    }

    TekSlot* slot = nullptr;
    Status slotStatus = findUsableSlot(*sa, frame.eks, slot);
    if (!slotStatus) {
        return slotStatus;
    }
    if (slot->pnLocked || slot->nextTxPn >= config_.pnRekeyThreshold) {
        slot->pnLocked = true;
        return Status(Error::PnExhausted,
                      "PN threshold reached; Key-Request/Reply required");
    }

    const std::uint32_t sequencePn = slot->nextTxPn;
    if (sequencePn > kPnHardLimit) {
        slot->pnLocked = true;
        return Status(Error::PnExhausted);
    }

    frame.wirePn = encodeWirePn(frame.direction, sequencePn);
    const Bytes aad = buildDataAad(frame, sa->suite);
    const FixedBytes<kCcmNonceLength> nonce = dataNonce(frame);
    Bytes sealed = ccmSeal(slot->tek, nonce, aad, plaintext);
    if (sealed.empty()) {
        return Status(Error::CryptoFailed);
    }

    slot->nextTxPn = sequencePn + 1U;
    if (slot->nextTxPn >= config_.pnRekeyThreshold) {
        slot->pnLocked = true;
    }
    frame.sealedPayload = std::move(sealed);
    return Status();
}

Status Pkmv2Engine::unprotect(const DataFrame& frame, Bytes& plaintext) {
    plaintext.clear();
    if (frame.eks >= kEksCount ||
        !wirePnMatchesDirection(frame.direction, frame.wirePn)) {
        return Status(Error::FrameInvalid, "bad EKS or direction-encoded PN");
    }

    SaState* sa = findSa(frame.said);
    if (sa == nullptr) {
        return Status(Error::UnknownSa);
    }
    if (!sa->established) {
        return Status(Error::HandshakeIncomplete);
    }

    TekSlot* slot = nullptr;
    Status slotStatus = findUsableSlot(*sa, frame.eks, slot);
    if (!slotStatus) {
        return slotStatus;
    }

    const PnVerdict verdict = slot->rxWindow.inspect(frame.wirePn);
    if (verdict == PnVerdict::Replay) {
        return Status(Error::PnReplay, "PN already accepted");
    }
    if (verdict == PnVerdict::OutsideWindow) {
        return Status(Error::PnOutsideWindow, "PN too old");
    }

    const Bytes aad = buildDataAad(frame, sa->suite);
    const FixedBytes<kCcmNonceLength> nonce = dataNonce(frame);
    Bytes recovered;
    if (!ccmOpen(slot->tek, nonce, aad, frame.sealedPayload, recovered)) {
        return Status(Error::MacInvalid, "AES-CCM authentication failed");
    }

    slot->rxWindow.commit(frame.wirePn);
    plaintext = std::move(recovered);
    return Status();
}

Status Pkmv2Engine::tick(std::uint64_t nowMillis) {
    for (auto& entry : sas_) {
        SaState& sa = entry.second;
        for (std::size_t i = 0; i < sa.slots.size(); ++i) {
            std::optional<TekSlot>& slot = sa.slots[i];
            if (slot.has_value() && slot->installed &&
                slot->expiresAtMillis <= nowMillis) {
                const std::uint8_t expiredEks = slot->eks;
                destroySlot(slot);
                sa.retiredEks.set(expiredEks);
            }
        }

        if (!sa.slots[sa.activeEks & 1U].has_value() ||
            !sa.slots[sa.activeEks & 1U]->installed ||
            sa.slots[sa.activeEks & 1U]->eks != sa.activeEks) {
            for (std::size_t i = 0; i < sa.slots.size(); ++i) {
                if (sa.slots[i].has_value() && sa.slots[i]->installed) {
                    sa.activeEks = sa.slots[i]->eks;
                    break;
                }
            }
        }
    }
    return Status();
}

Status Pkmv2Engine::expireSlots() {
    return tick(config_.clock->nowMillis());
}

Status Pkmv2Engine::revokeEks(std::uint16_t said, std::uint8_t eks) {
    SaState* sa = findSa(said);
    if (sa == nullptr) {
        return Status(Error::UnknownSa);
    }
    if (eks >= kEksCount) {
        return Status(Error::EksInvalid);
    }
    sa->revokedEks.set(eks);
    std::optional<TekSlot>& slot = sa->slots[eks & 1U];
    if (slot.has_value() && slot->installed && slot->eks == eks) {
        destroySlot(slot);
    }

    if (sa->activeEks == eks) {
        sa->activeEks = 0;
        for (std::size_t i = 0; i < sa->slots.size(); ++i) {
            if (sa->slots[i].has_value() && sa->slots[i]->installed) {
                sa->activeEks = sa->slots[i]->eks;
                break;
            }
        }
    }
    return Status();
}

Status Pkmv2Engine::resetSa(std::uint16_t said) {
    SaState* sa = findSa(said);
    if (sa == nullptr) {
        return Status(Error::UnknownSa);
    }
    wipeSa(*sa);
    sas_.erase(said);
    return Status();
}

bool Pkmv2Engine::hasSa(std::uint16_t said) const {
    return findSa(said) != nullptr;
}

std::size_t Pkmv2Engine::saCount() const {
    return sas_.size();
}

Status Pkmv2Engine::snapshot(std::uint16_t said, SaSnapshot& snapshot) const {
    snapshot = SaSnapshot{};
    const SaState* sa = findSa(said);
    if (sa == nullptr) {
        return Status(Error::UnknownSa);
    }
    snapshot.exists = true;
    snapshot.established = sa->established;
    snapshot.said = sa->said;
    snapshot.activeEks = sa->activeEks;
    for (std::size_t i = 0; i < kEksCount; ++i) {
        snapshot.revokedEks[i] = sa->revokedEks.test(i);
        snapshot.retiredEks[i] = sa->retiredEks.test(i);
    }
    for (std::size_t i = 0; i < sa->slots.size(); ++i) {
        snapshot.slotInstalled[i] =
            sa->slots[i].has_value() && sa->slots[i]->installed;
        if (snapshot.slotInstalled[i]) {
            snapshot.slotEks[i] = sa->slots[i]->eks;
            snapshot.slotTxPn[i] = sa->slots[i]->nextTxPn;
            snapshot.slotRxHighest[i] = sa->slots[i]->rxWindow.highest();
        }
    }
    return Status();
}

}  // namespace pkmv2
