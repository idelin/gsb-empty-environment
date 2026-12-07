#include "rfid/protocol.hpp"

#include <cstring>
#include <utility>

namespace rfid::auth {

namespace {

bool challengeIsNonZero(const Challenge80& challenge) {
    for (std::uint8_t byte : challenge) {
        if (byte != 0) {
            return true;
        }
    }
    return false;
}

int protocolRank(Profile profile) {
    switch (profile) {
        case Profile::Tam1: return 0;
        case Profile::Tam2: return 1;
        case Profile::Mam1: return 2;
        case Profile::Mam2: return 3;
    }
    return -1;
}

bool isKnownDomainConstant(std::uint16_t constant) {
    return constant == kCTam || constant == kCMam1 || constant == kCMam2;
}

Status validateDomainToken(const Key128& key, const Block128& token,
                           Profile expectedProfile, TokenRole expectedRole,
                           const Challenge80& expectedChallenge,
                           std::uint8_t expectedKeyId,
                           std::uint16_t& trndOut) {
    TokenClaim claim;
    inspectDomainToken(key, token, claim);

    const std::uint16_t expectedConstant = constantForProfile(expectedProfile);
    const std::uint8_t expectedContext = domainContext(expectedProfile, expectedRole);
    const bool bindsExpectedDomain =
        claim.constant == expectedConstant && claim.context == expectedContext &&
        claim.keyId == expectedKeyId && claim.challenge == expectedChallenge;

    if (bindsExpectedDomain) {
        trndOut = claim.trnd;
        return Status{};
    }

    if (isKnownDomainConstant(claim.constant)) {
        return makeStatus(
            Error::CrossProfileReflection,
            "authenticator reflects a known constant/context from another "
            "TAM/MAM profile or protocol role");
    }
    return makeStatus(Error::TokenInvalid,
                      "AES domain token failed profile/challenge binding");
}

}  // namespace

ReaderAuthEngine::ReaderAuthEngine(EngineConfig config, RandomSource& random,
                                   Clock& clock)
    : config_(config),
      random_(random),
      clock_(clock),
      failures_(config.maxConsecutiveFailures, config.keyLockoutMs) {}

Status ReaderAuthEngine::failAuthentication(AuthSession& session, Error code,
                                            const std::string& message) {
    session.phase = SessionPhase::Failed;
    failures_.recordFailure(session.keyId, clock_.nowMs());
    return makeStatus(code, message);
}

Status ReaderAuthEngine::checkTiming(const AuthSession& session) const {
    const std::uint64_t nowMs = clock_.nowMs();
    if (nowMs >= session.issuedAtMs &&
        nowMs - session.issuedAtMs > config_.responseTimeoutMs) {
        return makeStatus(
            Error::RelayDelay,
            "challenge-response latency exceeds the relay-detection threshold");
    }
    return Status{};
}

Status ReaderAuthEngine::startSession(AuthSession& session, Bytes& commandWire,
                                      Profile profile, std::uint8_t keyId,
                                      const MemoryDescriptor& memory,
                                      const Challenge80* forcedChallenge) {
    if (profile == Profile::Mam2) {
        return makeStatus(Error::StateConflict,
                          "MAM2 is the second stage and must be built from a "
                          "verified MAM1 session");
    }
    if (memory.blockCount > config_.maxMemoryBlocks) {
        return makeStatus(Error::FrameTooLarge,
                          "memory block count exceeds engine limit");
    }
    if (profile == Profile::Tam2 && memory.blockCount == 0) {
        return makeStatus(Error::InvalidArgument,
                          "TAM2 requires at least one protected memory block");
    }
    const std::uint32_t rangeEnd =
        static_cast<std::uint32_t>(memory.offsetBlocks) + memory.blockCount;
    if (rangeEnd > 65536U) {
        return makeStatus(Error::MemoryOutOfRange,
                          "memory offset plus block count exceeds 128-bit block "
                          "address space");
    }

    const std::uint64_t nowMs = clock_.nowMs();
    if (failures_.isLocked(keyId, nowMs)) {
        return makeStatus(Error::KeyLocked,
                          "KeyID is locked after consecutive authentication "
                          "failures");
    }

    Key128 key{};
    if (!keyStore_.findKey(keyId, key)) {
        return makeStatus(Error::UnknownKeyId,
                          "no AES-128 key configured for KeyID");
    }

    Challenge80 challenge{};
    if (forcedChallenge != nullptr) {
        challenge = *forcedChallenge;
    } else {
        challenge = random_.nextChallenge80();
    }
    if (!replay_.noteIssued(challenge)) {
        return makeStatus(Error::ReplayDetected,
                          "IChallenge was already issued or consumed");
    }

    session = AuthSession{};
    session.phase = SessionPhase::AwaitFirstResponse;
    session.profile = profile;
    session.keyId = keyId;
    session.step = Step::First;
    session.iChallenge = challenge;
    session.memory = memory;
    session.issuedAtMs = nowMs;

    AuthMessage command{};
    command.csi = kCsiAes128;
    command.step = Step::First;
    command.profile = profile;
    command.keyId = keyId;
    command.iChallenge = challenge;
    command.protection =
        (profile == Profile::Tam2) ? ProtectionMode::AesCbc
                                   : ProtectionMode::Plain;
    command.memory = memory;
    commandWire = encodeAuthenticateCommand(command);
    return Status{};
}

Status ReaderAuthEngine::handleResponseWire(AuthSession& session,
                                            const Bytes& responseWire,
                                            VerificationReport& report) {
    CryptoResponse response;
    Status decodeStatus = decodeCryptoResponse(responseWire, response);
    if (!decodeStatus.ok()) {
        return decodeStatus;
    }
    return handleResponse(session, response, report);
}

Status ReaderAuthEngine::handleResponse(AuthSession& session,
                                       const CryptoResponse& response,
                                       VerificationReport& report) {
    if (failures_.isLocked(session.keyId, clock_.nowMs())) {
        return makeStatus(Error::KeyLocked,
                          "KeyID is locked after consecutive authentication "
                          "failures");
    }
    if (replay_.isConsumed(response.iChallenge)) {
        return makeStatus(Error::ReplayDetected,
                          "replayed Crypto-Response with a consumed IChallenge");
    }

    const Profile expectedProfile =
        (session.phase == SessionPhase::AwaitSecondResponse)
            ? Profile::Mam2
            : session.profile;
    const Step expectedStep =
        (session.phase == SessionPhase::AwaitSecondResponse) ? Step::Second
                                                              : Step::First;

    if (session.phase == SessionPhase::New ||
        session.phase == SessionPhase::Complete ||
        session.phase == SessionPhase::Failed) {
        return makeStatus(Error::StateConflict,
                          "session is not awaiting a Crypto-Response");
    }
    if (response.keyId != session.keyId) {
        return failAuthentication(
            session, Error::ChallengeMismatch,
            "response KeyID does not match the pending Authenticate command");
    }
    if (response.iChallenge != session.iChallenge) {
        return failAuthentication(session, Error::ChallengeMismatch,
                                  "response IChallenge does not match the pending "
                                  "reader challenge");
    }

    Status timing = checkTiming(session);
    if (!timing.ok()) {
        return failAuthentication(session, timing.code, timing.message);
    }

    if (session.phase == SessionPhase::Mam1Verified) {
        if (response.profile == Profile::Tam1 ||
            response.profile == Profile::Tam2) {
            return failAuthentication(
                session, Error::ProfileDowngrade,
                "MAM session attempted to fall back to a TAM profile before "
                "MAM2");
        }
        return makeStatus(Error::StateConflict,
                          "MAM1 is verified; build and send the MAM2 command "
                          "before processing another response");
    }

    if (response.step != expectedStep) {
        return failAuthentication(session, Error::InvalidStep,
                                  "Crypto-Response Step does not match the "
                                  "current authentication stage");
    }
    if (response.profile != expectedProfile) {
        if (protocolRank(response.profile) < protocolRank(expectedProfile)) {
            return failAuthentication(
                session, Error::ProfileDowngrade,
                "authentication profile was downgraded from the active MAM/TAM "
                "session to an earlier profile");
        }
        return failAuthentication(session, Error::StateConflict,
                                  "Crypto-Response profile is not the expected "
                                  "authentication stage");
    }

    Key128 key{};
    if (!keyStore_.findKey(session.keyId, key)) {
        return failAuthentication(session, Error::UnknownKeyId,
                                  "configured KeyID disappeared during session");
    }

    if (session.phase == SessionPhase::AwaitFirstResponse) {
        return verifyFirstResponse(session, response, report);
    }
    return verifyMutualSecondResponse(session, response, report);
}

Status ReaderAuthEngine::verifyFirstResponse(AuthSession& session,
                                             const CryptoResponse& response,
                                             VerificationReport& report) {
    Key128 key{};
    keyStore_.findKey(session.keyId, key);

    std::uint16_t tagTrnd = 0;
    Status tokenStatus = validateDomainToken(
        key, response.authenticator, session.profile, TokenRole::TagProof,
        session.iChallenge, session.keyId, tagTrnd);
    if (!tokenStatus.ok()) {
        return failAuthentication(session, tokenStatus.code,
                                  tokenStatus.message);
    }

    session.tagTrnd = tagTrnd;
    report.tagTrnd = tagTrnd;

    if (session.profile == Profile::Tam1) {
        report.tagAuthenticated = true;
        session.phase = SessionPhase::Complete;
        replay_.markConsumed(session.iChallenge);
        failures_.recordSuccess(session.keyId);
        return Status{};
    }

    if (session.profile == Profile::Tam2) {
        return verifyTam2Memory(session, response, tagTrnd, report);
    }

    if (!challengeIsNonZero(response.tChallenge)) {
        return failAuthentication(session, Error::ChallengeMismatch,
                                  "MAM1 tag challenge TChallenge is empty");
    }
    session.tChallenge = response.tChallenge;
    report.tagAuthenticated = true;
    session.phase = SessionPhase::Mam1Verified;
    failures_.recordSuccess(session.keyId);
    return Status{};
}

Status ReaderAuthEngine::verifyTam2Memory(AuthSession& session,
                                          const CryptoResponse& response,
                                          std::uint16_t trnd,
                                          VerificationReport& report) {
    if (response.protection != ProtectionMode::AesCbc) {
        return failAuthentication(
            session, Error::ProtectionDowngrade,
            "TAM2 protected memory refused ProtMode=plaintext; ProtMode=01 "
            "AES-CBC is required");
    }
    if (!(response.memory == session.memory)) {
        return failAuthentication(session, Error::MemoryDescriptorMismatch,
                                  "response memory area/offset/count differs "
                                  "from the TAM2 request");
    }
    const std::size_t expectedBytes =
        static_cast<std::size_t>(session.memory.blockCount) * kBlockBytes;
    if (response.protectedData.size() != expectedBytes) {
        return failAuthentication(session, Error::MemoryVerificationFailed,
                                  "protected memory length does not match block "
                                  "count");
    }

    Key128 key{};
    keyStore_.findKey(session.keyId, key);
    Bytes plaintext;
    Status decryptStatus = customCbcDecrypt(
        key, response.protectedData, Profile::Tam2, trnd,
        session.iChallenge, session.keyId, plaintext);
    if (!decryptStatus.ok()) {
        return failAuthentication(session, decryptStatus.code,
                                  decryptStatus.message);
    }

    const std::map<std::uint16_t, Block128>* expectedBlocks =
        keyStore_.protectedBlocks(session.keyId);
    if (expectedBlocks == nullptr) {
        return failAuthentication(session, Error::MemoryVerificationFailed,
                                  "reader has no provisioned protected memory "
                                  "image for KeyID");
    }

    for (std::uint8_t index = 0; index < session.memory.blockCount; ++index) {
        const std::uint16_t offset = static_cast<std::uint16_t>(
            session.memory.offsetBlocks + index);
        const auto found = expectedBlocks->find(offset);
        if (found == expectedBlocks->end()) {
            return failAuthentication(session, Error::MemoryOutOfRange,
                                      "requested protected block is not "
                                      "provisioned in the reader memory image");
        }
        Block128 decryptedBlock{};
        std::memcpy(decryptedBlock.data(),
                    plaintext.data() + static_cast<std::size_t>(index) * 16U,
                    kBlockBytes);
        if (!rfid::aes::Aes128::constantTimeEqual(decryptedBlock,
                                                   found->second)) {
            return failAuthentication(session, Error::MemoryVerificationFailed,
                                      "decrypted TAM2 memory block does not "
                                      "match the authentic asset image");
        }
    }

    session.decryptedMemory = plaintext;
    report.protectedMemory = std::move(plaintext);
    report.tagAuthenticated = true;
    session.phase = SessionPhase::Complete;
    replay_.markConsumed(session.iChallenge);
    failures_.recordSuccess(session.keyId);
    return Status{};
}

Status ReaderAuthEngine::buildMutualSecondCommand(AuthSession& session,
                                                  Bytes& commandWire) {
    if (session.phase != SessionPhase::Mam1Verified) {
        return makeStatus(Error::StateConflict,
                          "MAM2 command requires a verified MAM1 response");
    }
    if (failures_.isLocked(session.keyId, clock_.nowMs())) {
        return makeStatus(Error::KeyLocked,
                          "KeyID is locked after consecutive failures");
    }
    Key128 key{};
    if (!keyStore_.findKey(session.keyId, key)) {
        return makeStatus(Error::UnknownKeyId, "no key for MAM2 KeyID");
    }

    const std::uint16_t readerTrnd = random_.nextTrnd16();
    Block128 readerToken{};
    Status tokenStatus = sealDomainToken(
        key, Profile::Mam2, readerTrnd, session.tChallenge, session.keyId,
        TokenRole::InterrogatorProof, readerToken);
    if (!tokenStatus.ok()) {
        return tokenStatus;
    }

    AuthMessage command{};
    command.csi = kCsiAes128;
    command.step = Step::Second;
    command.profile = Profile::Mam2;
    command.keyId = session.keyId;
    command.iChallenge = session.iChallenge;
    command.tChallenge = session.tChallenge;
    command.protection = ProtectionMode::Plain;
    command.trnd = readerTrnd;
    command.authenticator = readerToken;
    commandWire = encodeAuthenticateCommand(command);

    session.readerTrnd = readerTrnd;
    session.step = Step::Second;
    session.phase = SessionPhase::AwaitSecondResponse;
    session.issuedAtMs = clock_.nowMs();
    return Status{};
}

Status ReaderAuthEngine::verifyMutualSecondResponse(
    AuthSession& session, const CryptoResponse& response,
    VerificationReport& report) {
    if (response.tChallenge != session.tChallenge) {
        return failAuthentication(session, Error::ChallengeMismatch,
                                  "MAM2 response TChallenge does not match MAM1");
    }

    Key128 key{};
    keyStore_.findKey(session.keyId, key);
    std::uint16_t tagAckTrnd = 0;
    Status tokenStatus = validateDomainToken(
        key, response.authenticator, Profile::Mam2,
        TokenRole::TagAcknowledgement, session.iChallenge, session.keyId,
        tagAckTrnd);
    if (!tokenStatus.ok()) {
        return failAuthentication(session, tokenStatus.code,
                                  tokenStatus.message);
    }

    session.tagTrnd = tagAckTrnd;
    report.tagTrnd = tagAckTrnd;
    report.tagAuthenticated = true;
    report.interrogatorAuthenticated = true;
    report.mutualAuthenticated = true;
    session.phase = SessionPhase::Complete;
    replay_.markConsumed(session.iChallenge);
    failures_.recordSuccess(session.keyId);
    return Status{};
}

void ReaderAuthEngine::resetKeyFailures(std::uint8_t keyId) {
    failures_.resetKey(keyId);
}

}  // namespace rfid::auth
