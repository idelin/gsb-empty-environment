#include "knxsecure/endpoint.hpp"

#include <algorithm>
#include <cstring>
#include <random>
#include <utility>

namespace knxsecure {
namespace {

std::uint64_t readSequence(const std::uint8_t* data) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < kSequenceBytes; ++i) {
        value = (value << 8) | data[i];
    }
    return value;
}

void writeSequence(std::uint64_t value, std::uint8_t* out) {
    for (std::size_t i = 0; i < kSequenceBytes; ++i) {
        out[kSequenceBytes - 1 - i] = static_cast<std::uint8_t>(value & 0xFF);
        value >>= 8;
    }
}

std::uint8_t buildControl2(DestinationType type, std::uint8_t hopCount,
                           std::uint8_t extendedFrameFormat) {
    std::uint8_t control2 =
        static_cast<std::uint8_t>((hopCount & 0x07U) << 4);
    control2 = static_cast<std::uint8_t>(control2 |
                                         (extendedFrameFormat & 0x0FU));
    if (type == DestinationType::Group) {
        control2 = static_cast<std::uint8_t>(control2 | 0x80U);
    }
    return control2;
}

}  // namespace

bool SecureEndpoint::SyncKey::operator<(const SyncKey& other) const {
    if (wildcardRemote != other.wildcardRemote) {
        return wildcardRemote < other.wildcardRemote;
    }
    if (remote != other.remote) {
        return remote < other.remote;
    }
    if (destination != other.destination) {
        return destination < other.destination;
    }
    if (destinationType != other.destinationType) {
        return static_cast<std::uint8_t>(destinationType) <
               static_cast<std::uint8_t>(other.destinationType);
    }
    return keySlot < other.keySlot;
}

SecureEndpoint::SecureEndpoint(Options options, RandomFn random)
    : options_(options), random_(std::move(random)) {
    if (options_.initialSendSequence == 0) {
        options_.initialSendSequence = 1;
    }
    if (options_.initialSendSequence > kMaxSequence) {
        options_.initialSendSequence = kMaxSequence;
    }
    if (options_.initialReceiveSequence == 0) {
        options_.initialReceiveSequence = 1;
    }
    if (options_.initialReceiveSequence > kMaxSequence) {
        options_.initialReceiveSequence = kMaxSequence;
    }
}

void SecureEndpoint::fillRandom(std::uint8_t* out, std::size_t length) {
    if (random_) {
        random_(out, length);
        return;
    }
    std::random_device device;
    std::size_t offset = 0;
    while (offset < length) {
        const unsigned int value = device();
        const std::size_t take = std::min(length - offset, sizeof(value));
        for (std::size_t i = 0; i < take; ++i) {
            out[offset + i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFF);
        }
        offset += take;
    }
}

std::uint64_t SecureEndpoint::nextSendSequence(std::uint8_t keySlot) const {
    const auto it = nextSend_.find(keySlot);
    return it == nextSend_.end() ? options_.initialSendSequence : it->second;
}

std::optional<std::uint64_t> SecureEndpoint::lastAcceptedSequence(
    std::uint16_t source, std::uint8_t keySlot) const {
    const auto it = receiveState_.find(std::make_pair(source, keySlot));
    if (it == receiveState_.end() || !it->second.hasLastAccepted) {
        return std::nullopt;
    }
    return it->second.lastAccepted;
}

const Key* SecureEndpoint::selectSendKey(const SecurityControlField& scf,
                                         std::uint16_t destination,
                                         DestinationType destinationType,
                                         std::uint8_t keySlot) const {
    if (scf.toolAccess) {
        return keys_.toolKey(destination);
    }
    if (destinationType == DestinationType::Group) {
        return keys_.groupKey(destination, keySlot);
    }
    return keys_.peerKey(destination, keySlot);
}

const Key* SecureEndpoint::selectReceiveKey(const SecurityControlField& scf,
                                            std::uint16_t source,
                                            std::uint16_t destination,
                                            DestinationType destinationType,
                                            std::uint8_t keySlot) const {
    if (scf.toolAccess) {
        // A tool key belongs to the device being configured.  In a request the
        // device is the destination; in the response it is the source.
        if (destination == options_.localAddress) {
            if (const Key* key = keys_.toolKey(options_.localAddress)) {
                return key;
            }
        }
        if (const Key* key = keys_.toolKey(source)) {
            return key;
        }
        return keys_.toolKey(destination);
    }
    if (destinationType == DestinationType::Group) {
        return keys_.groupKey(destination, keySlot);
    }
    return keys_.peerKey(source, keySlot);
}

SecureEndpoint::EncodeResult SecureEndpoint::buildSecureFrame(
    std::uint16_t destination, DestinationType destinationType,
    const SecurityControlField& scf, std::uint8_t keySlot,
    std::uint8_t control1, std::uint8_t hopCount,
    std::uint8_t extendedFrameFormat, std::uint8_t tpci,
    const std::vector<std::uint8_t>& plaintext, const Key* explicitKey) {
    EncodeResult result;

    if (scf.systemBroadcast) {
        if (destinationType != DestinationType::Group ||
            destination != kSystemBroadcastAddress) {
            result.error = Error::ScfPolicyViolation;
            return result;
        }
        control1 = static_cast<std::uint8_t>(control1 & ~0x10U);
    } else {
        control1 = static_cast<std::uint8_t>(control1 | 0x10U);
    }
    if (scf.toolAccess && destinationType == DestinationType::Group) {
        result.error = Error::ScfPolicyViolation;
        return result;
    }
    if (plaintext.empty()) {
        result.error = Error::EmptyPayload;
        return result;
    }
    if (plaintext.size() > 242) {  // 2 TPCI/APCI + 1 SCF + 6 SeqNo + 4 MAC
        result.error = Error::PayloadTooLong;
        return result;
    }

    const Key* key = explicitKey != nullptr
                         ? explicitKey
                         : selectSendKey(scf, destination, destinationType, keySlot);
    if (key == nullptr) {
        result.error = Error::UnknownKey;
        return result;
    }

    const std::uint64_t sequence = nextSendSequence(keySlot);
    if (sequence == 0) {
        result.error = Error::InvalidSequence;
        return result;
    }
    if (sequence > kMaxSequence) {
        result.error = Error::SequenceExhausted;
        return result;
    }

    const std::uint8_t control2 =
        buildControl2(destinationType, hopCount, extendedFrameFormat);
    NonceContext nonce;
    nonce.source = options_.localAddress;
    nonce.destination = destination;
    nonce.control2 = control2;
    nonce.tpci = static_cast<std::uint8_t>(tpci | 0x03U);
    nonce.scf = scf.raw();
    nonce.sequence = sequence;
    nonce.payloadLength = plaintext.size();

    SealedPayload sealed = seal(*key, nonce, plaintext, scf.confidentiality);
    if (sealed.error != Error::Ok) {
        result.error = sealed.error;
        return result;
    }

    SecureApdu apdu;
    apdu.tpci = nonce.tpci;
    apdu.scf = scf;
    apdu.sequence = sequence;
    apdu.body = std::move(sealed.body);
    apdu.mac = sealed.mac;

    ExtendedFrame frame;
    frame.control1 = control1;
    frame.source = options_.localAddress;
    frame.destination = destination;
    frame.control2 = control2;
    frame.apdu = serializeSecureApdu(apdu);

    result.frame = serializeExtendedFrame(frame);
    if (result.frame.empty()) {
        result.error = Error::InternalError;
        return result;
    }

    nextSend_[keySlot] = sequence + 1;
    result.sequence = sequence;
    return result;
}

SecureEndpoint::EncodeResult SecureEndpoint::encodeData(const DataRequest& request) {
    EncodeResult result;
    if (request.scf.service != SecurityService::Data) {
        result.error = Error::InvalidArgument;
        return result;
    }
    return buildSecureFrame(request.destination, request.destinationType,
                            request.scf, request.keySlot, request.control1,
                            request.hopCount, request.extendedFrameFormat,
                            request.tpci, request.plainApdu);
}

SecureEndpoint::DecodeResult SecureEndpoint::receiveFrame(
    const std::vector<std::uint8_t>& frame, std::uint8_t keySlot) {
    DecodeResult result;
    ExtendedFrame parsed;
    const Error parseError =
        parseExtendedFrame(frame.data(), frame.size(), parsed);
    if (parseError != Error::Ok) {
        result.error = parseError;
        result.service = SecurityService::Data;
        return result;
    }
    return receiveExtendedFrame(parsed, keySlot);
}

SecureEndpoint::DecodeResult SecureEndpoint::receiveExtendedFrame(
    const ExtendedFrame& frame, std::uint8_t keySlot) {
    DecodeResult result;
    result.source = frame.source;
    result.destination = frame.destination;
    result.destinationType = frame.destinationType();

    SecureApdu apdu;
    const Error apduError =
        parseSecureApdu(frame.apdu.data(), frame.apdu.size(), apdu);
    if (apduError != Error::Ok) {
        result.error = apduError;
        return result;
    }
    result.service = apdu.scf.service;
    result.scf = apdu.scf;
    result.control1 = frame.control1;
    result.control2 = frame.control2;
    result.tpci = apdu.tpci;
    result.sequence = apdu.sequence;

    if (apdu.sequence == 0 || apdu.sequence > kMaxSequence) {
        result.error = Error::InvalidSequence;
        return result;
    }

    const bool control1SystemBroadcast = (frame.control1 & 0x10U) == 0U;
    if (control1SystemBroadcast != apdu.scf.systemBroadcast) {
        result.error = Error::ScfPolicyViolation;
        return result;
    }
    if (apdu.scf.systemBroadcast) {
        if (result.destinationType != DestinationType::Group ||
            frame.destination != kSystemBroadcastAddress) {
            result.error = Error::ScfPolicyViolation;
            return result;
        }
    }
    if (apdu.scf.toolAccess) {
        if (result.destinationType != DestinationType::Individual ||
            frame.destination != options_.localAddress) {
            result.error = Error::ScfPolicyViolation;
            return result;
        }
    } else if (result.destinationType == DestinationType::Individual &&
               frame.destination != options_.localAddress) {
        result.error = Error::WrongDestination;
        return result;
    }

    const Key* key = selectReceiveKey(apdu.scf, frame.source, frame.destination,
                                      result.destinationType, keySlot);
    if (key == nullptr) {
        result.error = Error::UnknownKey;
        return result;
    }

    if (apdu.scf.service != SecurityService::Data &&
        apdu.scf.service != SecurityService::SyncRequest &&
        apdu.scf.service != SecurityService::SyncResponse) {
        result.error = Error::UnsupportedService;
        return result;
    }
    if (apdu.body.empty()) {
        result.error = Error::EmptyPayload;
        return result;
    }
    if (apdu.body.size() > 242) {
        result.error = Error::PayloadTooLong;
        return result;
    }

    NonceContext nonce;
    nonce.source = frame.source;
    nonce.destination = frame.destination;
    nonce.control2 = frame.control2;
    nonce.tpci = apdu.tpci;
    nonce.scf = apdu.scf.raw();
    nonce.sequence = apdu.sequence;
    nonce.payloadLength = apdu.body.size();

    std::vector<std::uint8_t> plaintext;
    const Error cryptoError =
        unseal(*key, nonce, apdu.body, apdu.mac, apdu.scf.confidentiality,
               plaintext);
    if (cryptoError != Error::Ok) {
        result.error = cryptoError;
        return result;
    }

    switch (apdu.scf.service) {
    case SecurityService::Data:
        return receiveData(frame, apdu, *key, keySlot, std::move(plaintext));
    case SecurityService::SyncRequest:
        return receiveSyncRequest(frame, apdu, *key, keySlot,
                                   std::move(plaintext));
    case SecurityService::SyncResponse:
        return receiveSyncResponse(frame, apdu, *key, keySlot,
                                   std::move(plaintext));
    }
    result.error = Error::UnsupportedService;
    return result;
}

SecureEndpoint::DecodeResult SecureEndpoint::receiveData(
    const ExtendedFrame& frame, const SecureApdu& apdu, const Key& /*key*/,
    std::uint8_t keySlot, std::vector<std::uint8_t>&& plaintext) {
    DecodeResult result;
    result.service = SecurityService::Data;
    result.scf = apdu.scf;
    result.source = frame.source;
    result.destination = frame.destination;
    result.destinationType = frame.destinationType();
    result.control1 = frame.control1;
    result.control2 = frame.control2;
    result.tpci = apdu.tpci;
    result.sequence = apdu.sequence;
    result.plaintext = std::move(plaintext);

    if (result.plaintext.empty()) {
        result.error = Error::EmptyPayload;
        return result;
    }

    const auto stateKey = std::make_pair(frame.source, keySlot);
    auto stateIt = receiveState_.find(stateKey);
    if (stateIt == receiveState_.end()) {
        ReceiveState state;
        state.expected = options_.initialReceiveSequence;
        stateIt = receiveState_.emplace(stateKey, state).first;
    }
    ReceiveState& state = stateIt->second;

    if (apdu.sequence < state.expected) {
        result.plaintext.clear();
        if (state.hasLastAccepted && apdu.sequence == state.lastAccepted) {
            result.error = Error::ReplayDetected;
        } else {
            result.error = Error::SequenceRollback;
        }

        if (options_.autoSyncOnRollback) {
            const std::uint16_t syncDestination =
                result.destinationType == DestinationType::Group
                    ? frame.destination
                    : frame.source;
            const DestinationType syncType =
                result.destinationType == DestinationType::Group
                    ? DestinationType::Group
                    : DestinationType::Individual;
            SyncRequestResult sync = requestSync(syncDestination, syncType,
                                                keySlot, apdu.scf.toolAccess);
            if (sync.error == Error::Ok) {
                result.reply = sync.frame;
            }
        }
        return result;
    }

    state.expected = apdu.sequence + 1;
    state.lastAccepted = apdu.sequence;
    state.hasLastAccepted = true;
    result.sequenceAdvanced = true;
    result.error = Error::Ok;
    return result;
}

SecureEndpoint::DecodeResult SecureEndpoint::receiveSyncRequest(
    const ExtendedFrame& frame, const SecureApdu& apdu, const Key& /*key*/,
    std::uint8_t keySlot, std::vector<std::uint8_t>&& plaintext) {
    DecodeResult result;
    result.service = SecurityService::SyncRequest;
    result.scf = apdu.scf;
    result.source = frame.source;
    result.destination = frame.destination;
    result.destinationType = frame.destinationType();
    result.control1 = frame.control1;
    result.control2 = frame.control2;
    result.tpci = apdu.tpci;
    result.sequence = apdu.sequence;

    if (plaintext.size() != kSequenceBytes) {
        result.error = Error::MalformedFrame;
        return result;
    }

    std::array<std::uint8_t, kSequenceBytes> challenge{};
    std::memcpy(challenge.data(), plaintext.data(), challenge.size());

    const SyncKey key{frame.source, frame.destination,
                      result.destinationType, keySlot, false};
    const auto now = Clock::now();
    auto existing = incomingChallenges_.find(key);
    if (existing != incomingChallenges_.end() && existing->second.expires > now) {
        if (challengeEqual(existing->second.challenge, challenge)) {
            result.error = Error::SyncRequestReplay;
            return result;
        }
        if (!existing->second.used) {
            result.error = Error::SyncRequestPending;
            return result;
        }
        // A previously answered request has expired logically; a genuinely
        // new challenge may replace it.
    }

    ChallengeState state;
    state.challenge = challenge;
    state.expires = now + options_.syncChallengeTtl;
    state.used = false;
    state.hasValue = true;
    incomingChallenges_[key] = state;

    const std::uint64_t currentSequence = nextSendSequence(keySlot);
    if (currentSequence == 0 || currentSequence >= kMaxSequence) {
        result.error = Error::SequenceExhausted;
        return result;
    }
    const std::uint64_t newNextSequence = currentSequence + 1;

    std::array<std::uint8_t, kSequenceBytes> masked{};
    writeSequence(newNextSequence, masked.data());
    for (std::size_t i = 0; i < kSequenceBytes; ++i) {
        masked[i] = static_cast<std::uint8_t>(masked[i] ^ challenge[i]);
    }

    std::vector<std::uint8_t> responsePayload;
    responsePayload.reserve(2 * kSequenceBytes);
    responsePayload.insert(responsePayload.end(), masked.begin(), masked.end());
    responsePayload.insert(responsePayload.end(), challenge.begin(), challenge.end());

    SecurityControlField responseScf = apdu.scf;
    responseScf.service = SecurityService::SyncResponse;

    const std::uint16_t responseDestination =
        result.destinationType == DestinationType::Group
            ? frame.destination
            : frame.source;
    const Key* responseKey = nullptr;
    if (responseScf.toolAccess) {
        responseKey = keys_.toolKey(options_.localAddress);
        if (responseKey == nullptr) {
            incomingChallenges_.erase(key);
            result.error = Error::UnknownKey;
            return result;
        }
    }
    EncodeResult encoded = buildSecureFrame(
        responseDestination, result.destinationType, responseScf, keySlot,
        frame.control1, frame.hopCount(), frame.extendedFrameFormat(),
        apdu.tpci, responsePayload, responseKey);
    if (encoded.error != Error::Ok) {
        incomingChallenges_.erase(key);
        result.error = encoded.error;
        return result;
    }

    // buildSecureFrame consumed currentSequence and left currentSequence+1 as
    // the next outgoing sequence, matching the value masked above.
    auto stateIt = incomingChallenges_.find(key);
    if (stateIt != incomingChallenges_.end()) {
        stateIt->second.used = true;
        stateIt->second.expires = now + options_.syncChallengeTtl;
    }

    result.reply = std::move(encoded.frame);
    result.error = Error::Ok;
    return result;
}

SecureEndpoint::DecodeResult SecureEndpoint::receiveSyncResponse(
    const ExtendedFrame& frame, const SecureApdu& apdu, const Key& /*key*/,
    std::uint8_t keySlot, std::vector<std::uint8_t>&& plaintext) {
    DecodeResult result;
    result.service = SecurityService::SyncResponse;
    result.scf = apdu.scf;
    result.source = frame.source;
    result.destination = frame.destination;
    result.destinationType = frame.destinationType();
    result.control1 = frame.control1;
    result.control2 = frame.control2;
    result.tpci = apdu.tpci;
    result.sequence = apdu.sequence;

    if (plaintext.size() != 2 * kSequenceBytes) {
        result.error = Error::MalformedFrame;
        return result;
    }

    std::array<std::uint8_t, kSequenceBytes> echoed{};
    std::memcpy(echoed.data(), plaintext.data() + kSequenceBytes, echoed.size());

    const SyncKey exact{frame.source, frame.destination,
                        result.destinationType, keySlot, false};
    const auto exactIt = outgoingChallenges_.find(exact);
    const SyncKey wildcard{0, frame.destination, result.destinationType,
                           keySlot, true};
    auto pendingIt = exactIt;
    if (pendingIt == outgoingChallenges_.end() &&
        result.destinationType == DestinationType::Group) {
        pendingIt = outgoingChallenges_.find(wildcard);
    }
    if (pendingIt == outgoingChallenges_.end() || !pendingIt->second.hasValue) {
        result.error = Error::SyncNotPending;
        return result;
    }
    if (pendingIt->second.expires <= Clock::now()) {
        outgoingChallenges_.erase(pendingIt);
        result.error = Error::SyncChallengeExpired;
        return result;
    }
    if (!challengeEqual(pendingIt->second.challenge, echoed)) {
        result.error = Error::SyncChallengeMismatch;
        return result;
    }

    std::uint8_t maskedBytes[kSequenceBytes]{};
    std::memcpy(maskedBytes, plaintext.data(), sizeof(maskedBytes));
    for (std::size_t i = 0; i < kSequenceBytes; ++i) {
        maskedBytes[i] = static_cast<std::uint8_t>(
            maskedBytes[i] ^ pendingIt->second.challenge[i]);
    }
    const std::uint64_t newSequence = readSequence(maskedBytes);
    if (newSequence == 0 || newSequence > kMaxSequence) {
        result.error = Error::InvalidSequence;
        return result;
    }

    outgoingChallenges_.erase(pendingIt);

    ReceiveState state;
    state.expected = newSequence;
    state.lastAccepted = newSequence - 1;
    state.hasLastAccepted = newSequence > 1;
    receiveState_[std::make_pair(frame.source, keySlot)] = state;

    result.resynchronized = true;
    result.error = Error::Ok;
    return result;
}

SecureEndpoint::SyncRequestResult SecureEndpoint::requestSync(
    std::uint16_t destination, DestinationType destinationType,
    std::uint8_t keySlot, bool toolAccess) {
    SyncRequestResult result;

    std::array<std::uint8_t, kSequenceBytes> challenge{};
    for (std::uint8_t attempt = 0; attempt < 8; ++attempt) {
        fillRandom(challenge.data(), challenge.size());
        bool nonzero = false;
        for (std::uint8_t byte : challenge) {
            nonzero = nonzero || byte != 0;
        }
        if (nonzero) {
            break;
        }
    }

    SecurityControlField scf;
    scf.toolAccess = toolAccess;
    scf.confidentiality = true;
    scf.systemBroadcast =
        destinationType == DestinationType::Group &&
        destination == kSystemBroadcastAddress;
    scf.service = SecurityService::SyncRequest;

    std::vector<std::uint8_t> payload(challenge.begin(), challenge.end());
    EncodeResult encoded =
        buildSecureFrame(destination, destinationType, scf, keySlot, 0x34, 6,
                         0, 0x03, payload);
    if (encoded.error != Error::Ok) {
        result.error = encoded.error;
        return result;
    }

    const SyncKey key =
        destinationType == DestinationType::Group
            ? SyncKey{0, destination, destinationType, keySlot, true}
            : SyncKey{destination, options_.localAddress, destinationType,
                      keySlot, false};
    ChallengeState state;
    state.challenge = challenge;
    state.expires = Clock::now() + options_.syncChallengeTtl;
    state.used = false;
    state.hasValue = true;
    outgoingChallenges_[key] = state;

    result.frame = std::move(encoded.frame);
    result.challenge = readSequence(challenge.data());
    result.sequence = encoded.sequence;
    return result;
}

bool SecureEndpoint::challengeEqual(
    const std::array<std::uint8_t, kSequenceBytes>& a,
    const std::array<std::uint8_t, kSequenceBytes>& b) {
    return constantTimeEqual(a.data(), b.data(), a.size());
}

}  // namespace knxsecure
