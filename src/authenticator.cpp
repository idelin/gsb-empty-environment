#include "ldacs/authenticator.hpp"

#include <cstring>
#include <utility>

#include "ldacs/gcm128.hpp"
#include "ldacs/hmac_sha256.hpp"
#include "ldacs/nonce.hpp"

namespace ldacs {

LdacsAuthenticator::LdacsAuthenticator(Role role, uint16_t localGsId)
    : role_(role), localGsId_(localGsId) {}

void LdacsAuthenticator::addAircraft(const AircraftProfile& profile) {
    sessions_[profile.icaoAddress] = std::make_unique<AircraftSession>(profile);
}

bool LdacsAuthenticator::hasAircraft(uint32_t icaoAddress) const {
    return sessions_.find(icaoAddress) != sessions_.end();
}

size_t LdacsAuthenticator::aircraftCount() const {
    return sessions_.size();
}

AircraftSession* LdacsAuthenticator::session(uint32_t icaoAddress) {
    return findSession(icaoAddress);
}

const AircraftSession* LdacsAuthenticator::session(uint32_t icaoAddress) const {
    return findSession(icaoAddress);
}

AircraftSession* LdacsAuthenticator::findSession(uint32_t icaoAddress) {
    auto it = sessions_.find(icaoAddress);
    return it == sessions_.end() ? nullptr : it->second.get();
}

const AircraftSession* LdacsAuthenticator::findSession(uint32_t icaoAddress) const {
    auto it = sessions_.find(icaoAddress);
    return it == sessions_.end() ? nullptr : it->second.get();
}

SealResult LdacsAuthenticator::sealControl(FrameHeader header,
                                          const Bytes& payload) const {
    SealResult result;
    if (payload.size() > MAX_PAYLOAD_SIZE) {
        result.error = AuthError::InvalidArgument;
        return result;
    }
    if (header.type == FrameType::DCH) {
        result.error = AuthError::InvalidArgument;
        return result;
    }

    const AircraftSession* session = findSession(header.icaoAddress);
    if (session == nullptr) {
        result.error = AuthError::UnknownAircraft;
        return result;
    }

    header.version = PROTOCOL_VERSION;
    header.authPresent = true;
    header.encrypted = false;
    header.payloadLength = static_cast<uint16_t>(payload.size());

    uint8_t headerBytes[FRAME_HEADER_SIZE] = {};
    AuthError headerError = FrameCodec::encodeHeader(header, headerBytes);
    if (headerError != AuthError::Ok) {
        result.error = headerError;
        return result;
    }

    Key32 macKey = session->controlMacKey(header.direction, header.gsId,
                                         header.channelId);

    Bytes signedRegion;
    signedRegion.resize(FRAME_HEADER_SIZE + payload.size());
    std::memcpy(signedRegion.data(), headerBytes, FRAME_HEADER_SIZE);
    if (!payload.empty()) {
        std::memcpy(signedRegion.data() + FRAME_HEADER_SIZE, payload.data(),
                    payload.size());
    }

    MacTag tag{};
    hmacSha256(macKey.data(), macKey.size(),
               signedRegion.data(), signedRegion.size(), tag.data());

    result.frame = FrameCodec::assemble(
        headerBytes, payload, Bytes(tag.begin(), tag.end()));
    return result;
}

SealResult LdacsAuthenticator::sealData(FrameHeader header,
                                       const Bytes& plaintext) const {
    SealResult result;
    if (plaintext.size() > MAX_PAYLOAD_SIZE) {
        result.error = AuthError::InvalidArgument;
        return result;
    }

    const AircraftSession* session = findSession(header.icaoAddress);
    if (session == nullptr) {
        result.error = AuthError::UnknownAircraft;
        return result;
    }

    header.type = FrameType::DCH;
    header.version = PROTOCOL_VERSION;
    header.authPresent = true;
    header.encrypted = true;
    header.payloadLength = static_cast<uint16_t>(plaintext.size());

    uint8_t headerBytes[FRAME_HEADER_SIZE] = {};
    AuthError headerError = FrameCodec::encodeHeader(header, headerBytes);
    if (headerError != AuthError::Ok) {
        result.error = headerError;
        return result;
    }

    Key16 dataKey = session->dataAesKey(header.direction, header.gsId,
                                       header.channelId);
    Nonce nonce = buildNonce(header);

    Bytes ciphertext;
    GcmTag tag{};
    bool sealed = aesGcmSeal(
        dataKey, nonce.data(), headerBytes, FRAME_HEADER_SIZE,
        plaintext.empty() ? nullptr : plaintext.data(), plaintext.size(),
        ciphertext, tag);
    if (!sealed) {
        result.error = AuthError::CryptoFailure;
        return result;
    }

    result.frame = FrameCodec::assemble(
        headerBytes, ciphertext, Bytes(tag.begin(), tag.end()));
    return result;
}

SealResult LdacsAuthenticator::sealHandoverCommand(FrameHeader header,
                                                 const HandoverCommand& command) const {
    if (header.type != FrameType::BCCH && header.type != FrameType::DCCH) {
        SealResult result;
        result.error = AuthError::InvalidArgument;
        return result;
    }
    if (header.direction != Direction::Downlink) {
        SealResult result;
        result.error = AuthError::InvalidArgument;
        return result;
    }
    header.handover = true;
    return sealControl(header, encodeHandoverCommand(command));
}

VerifyOutcome LdacsAuthenticator::verify(const Bytes& rawFrame) {
    FrameParseResult parsed = FrameCodec::parse(rawFrame);
    if (!parsed.ok()) {
        VerifyOutcome outcome;
        outcome.error = parsed.error;
        return outcome;
    }
    return verifyAuthenticated(std::move(parsed.frame));
}

VerifyOutcome LdacsAuthenticator::verifyAuthenticated(ParsedFrame parsed) {
    VerifyOutcome outcome;
    outcome.frame = std::move(parsed);

    const FrameHeader& header = outcome.frame.header;
    AircraftSession* session = findSession(header.icaoAddress);
    if (session == nullptr) {
        outcome.error = AuthError::UnknownAircraft;
        return outcome;
    }
    const AircraftProfile& profile = session->profile();

    // Protocol direction/type policy: broadcast/common control is downlink.
    if ((header.type == FrameType::BCCH || header.type == FrameType::CCCH) &&
        header.direction != Direction::Downlink) {
        outcome.error = AuthError::DirectionTypeMismatch;
        return outcome;
    }

    // Roster policy: only provisioned ground stations may talk to this AC.
    if (!profile.authorizedGs.empty() &&
        profile.authorizedGs.find(header.gsId) == profile.authorizedGs.end()) {
        outcome.error = AuthError::GsNotAuthorized;
        return outcome;
    }

    // Slot/channel policy for user-plane DCH traffic.
    if (header.type == FrameType::DCH &&
        !profile.authorizedDataChannels.empty() &&
        profile.authorizedDataChannels.find(header.channelId) ==
            profile.authorizedDataChannels.end()) {
        outcome.error = AuthError::ChannelNotAuthorized;
        return outcome;
    }

    if (header.type == FrameType::DCH) {
        if (!header.authPresent || !header.encrypted ||
            outcome.frame.tag.size() != GCM_TAG_SIZE) {
            outcome.error = AuthError::MalformedFrame;
            return outcome;
        }

        Key16 dataKey = session->dataAesKey(header.direction, header.gsId,
                                           header.channelId);
        Nonce nonce = buildNonce(header);

        Bytes opened;
        bool authenticated = aesGcmOpen(
            dataKey, nonce.data(),
            outcome.frame.raw.data(), FRAME_HEADER_SIZE,
            outcome.frame.payload.empty() ? nullptr : outcome.frame.payload.data(),
            outcome.frame.payload.size(),
            outcome.frame.tag.data(), opened);
        if (!authenticated) {
            outcome.error = AuthError::GcmAuthFailed;
            return outcome;
        }
        outcome.plaintext = std::move(opened);
    } else {
        if (!header.authPresent) {
            outcome.error = AuthError::MacMissing;
            return outcome;
        }
        if (header.encrypted || outcome.frame.tag.size() != HMAC_TAG_SIZE) {
            outcome.error = AuthError::MalformedFrame;
            return outcome;
        }

        Key32 macKey = session->controlMacKey(header.direction, header.gsId,
                                             header.channelId);
        size_t signedLength = FRAME_HEADER_SIZE + outcome.frame.payload.size();
        bool authenticated = hmacSha256Verify(
            macKey.data(), macKey.size(),
            outcome.frame.raw.data(), signedLength,
            outcome.frame.tag.data(), outcome.frame.tag.size());
        if (!authenticated) {
            outcome.error = AuthError::MacMismatch;
            return outcome;
        }
        outcome.plaintext = outcome.frame.payload;
    }

    // Anti-replay sliding window: only reached after the tag is valid, so
    // unauthenticated traffic can never perturb window state.
    uint64_t sequence = frameSequence(header);
    ReplayDecision replay = session->replay().checkAndRecord(
        header.icaoAddress, header.gsId, header.channelId,
        header.direction, channelClassOf(header.type), sequence);
    if (replay == ReplayDecision::Duplicate) {
        outcome.error = AuthError::ReplayDetected;
        return outcome;
    }
    if (replay == ReplayDecision::TooOld) {
        outcome.error = AuthError::CounterRollback;
        return outcome;
    }

    // Handover command policy and state transition.
    if (header.handover) {
        if (header.type != FrameType::BCCH && header.type != FrameType::DCCH) {
            outcome.error = AuthError::HoPayloadInvalid;
            return outcome;
        }
        HandoverCommand command;
        if (!decodeHandoverCommand(outcome.plaintext, command)) {
            outcome.error = AuthError::HoPayloadInvalid;
            return outcome;
        }
        AuthError hoError = session->handover().acceptCommand(
            command, header.gsId, profile.authorizedGs);
        if (hoError != AuthError::Ok) {
            outcome.error = hoError;
            return outcome;
        }
        outcome.handoverCommand = true;
        outcome.handover = command;
    }

    outcome.error = AuthError::Ok;
    return outcome;
}

AuthError LdacsAuthenticator::completeHandover(uint32_t icaoAddress,
                                             uint16_t targetGsId,
                                             uint8_t targetChannelId) {
    AircraftSession* session = findSession(icaoAddress);
    if (session == nullptr) {
        return AuthError::UnknownAircraft;
    }
    return session->handover().complete(targetGsId, targetChannelId);
}

AuthError LdacsAuthenticator::cancelHandover(uint32_t icaoAddress) {
    AircraftSession* session = findSession(icaoAddress);
    if (session == nullptr) {
        return AuthError::UnknownAircraft;
    }
    session->handover().cancel();
    return AuthError::Ok;
}

} // namespace ldacs
