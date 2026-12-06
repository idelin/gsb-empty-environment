#include "scp03/scp03.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace {

bool isSecurityLevelShapeValid(std::uint8_t level) noexcept {
    return (level & static_cast<std::uint8_t>(~scp03::kSecurityMask)) == 0U &&
           (level & scp03::kSecurityCmac) != 0U;
}

bool counterGreaterThan(
    const std::array<std::uint8_t, scp03::kSequenceCounterSize>& lhs,
    const std::array<std::uint8_t, scp03::kSequenceCounterSize>& rhs) noexcept {
    for (std::size_t index = 0; index < lhs.size(); ++index) {
        if (lhs[index] != rhs[index]) {
            return lhs[index] > rhs[index];
        }
    }
    return false;
}

bool parseShortCommand(const scp03::Bytes& apdu,
                       std::array<std::uint8_t, 4>& header,
                       scp03::Bytes& data,
                       bool& hasLe,
                       std::uint8_t& le) {
    if (apdu.size() < 4U) {
        return false;
    }
    std::copy_n(apdu.begin(), 4, header.begin());
    data.clear();
    hasLe = false;
    le = 0;

    if (apdu.size() == 4U) {
        return true;
    }
    if (apdu.size() == 5U) {
        hasLe = true;
        le = apdu[4];
        return true;
    }

    const std::uint8_t lc = apdu[4];
    if (lc == 0U || apdu.size() < 5U + lc) {
        return false;
    }
    if (apdu.size() > 6U + lc) {
        return false;
    }

    data.assign(apdu.begin() + 5, apdu.begin() + 5 + lc);
    if (apdu.size() == 6U + lc) {
        hasLe = true;
        le = apdu[5 + lc];
    }
    return true;
}

scp03::Block makeEncryptionIcv(const scp03::Block& sEnc, std::uint64_t counter) {
    scp03::Block counterBlock{};
    for (std::size_t index = 0; index < 8U; ++index) {
        counterBlock[15U - index] =
            static_cast<std::uint8_t>((counter >> (index * 8U)) & 0xFFU);
    }
    return scp03::aes128EncryptBlock(sEnc, counterBlock);
}

scp03::Bytes aesCbcEncrypt(const scp03::Block& key,
                           const scp03::Block& icv,
                           const scp03::Bytes& plaintext) {
    scp03::Bytes ciphertext;
    ciphertext.reserve(plaintext.size());
    scp03::Block chaining = icv;

    for (std::size_t offset = 0; offset < plaintext.size(); offset += scp03::kAesBlockSize) {
        scp03::Block block{};
        std::memcpy(block.data(), plaintext.data() + offset, scp03::kAesBlockSize);
        for (std::size_t index = 0; index < scp03::kAesBlockSize; ++index) {
            block[index] = static_cast<std::uint8_t>(block[index] ^ chaining[index]);
        }
        chaining = scp03::aes128EncryptBlock(key, block);
        ciphertext.insert(ciphertext.end(), chaining.begin(), chaining.end());
    }
    return ciphertext;
}

scp03::Bytes padIso9797Method2(const scp03::Bytes& data) {
    scp03::Bytes padded = data;
    padded.push_back(0x80U);
    while (padded.size() % scp03::kAesBlockSize != 0U) {
        padded.push_back(0x00U);
    }
    return padded;
}

} // namespace

namespace scp03 {

SecureChannel::SecureChannel(ChannelConfig config)
    : config_(config),
      staticEncKey_(config.staticEncKey),
      staticMacKey_(config.staticMacKey) {}

const ChannelConfig& SecureChannel::config() const noexcept {
    return config_;
}

Status SecureChannel::setConfig(const ChannelConfig& config) {
    clearSessionState();
    config_ = config;
    staticEncKey_ = config.staticEncKey;
    staticMacKey_ = config.staticMacKey;
    return validateSecurityLevel(config.securityLevel);
}

Status SecureChannel::beginSession(
    const std::array<std::uint8_t, kChallengeSize>& hostChallenge,
    Bytes& initializeUpdateCommand) {
    clearSessionState();

    Status status = validateSecurityLevel(config_.securityLevel);
    if (!status) {
        return status;
    }

    hostChallenge_ = hostChallenge;
    state_ = State::AwaitingInitializeUpdateResponse;
    initializeUpdateCommand =
        encodeInitializeUpdateCommand(config_.expectedKeyVersion, hostChallenge_);
    return Status::success();
}

Status SecureChannel::processInitializeUpdateResponse(
    const Bytes& responseApdu,
    Bytes& externalAuthenticateCommand) {
    if (state_ != State::AwaitingInitializeUpdateResponse) {
        return fail(ErrorCode::NotAwaitingInitializeUpdate,
                    "INITIALIZE UPDATE response is not expected in the current state");
    }

    InitializeUpdateResponse response{};
    Status status = decodeInitializeUpdateResponse(responseApdu, response);
    if (!status) {
        return fail(status.code(), status.message());
    }

    if (response.keyVersion != config_.expectedKeyVersion) {
        return fail(ErrorCode::KeyVersionMismatch,
                    "card reported a key version different from the configured key set");
    }
    if (response.scpIdentifier != kScp03Identifier) {
        return fail(ErrorCode::UnsupportedScp,
                    "card did not report SCP03 in the key information field");
    }
    if (response.scpParameterI > 1U) {
        return fail(ErrorCode::InvalidKeyInformation,
                    "card reported an unsupported SCP03 parameter i");
    }
    if (config_.requireSequenceCounter && !response.hasSequenceCounter) {
        return fail(ErrorCode::SequenceCounterMissing,
                    "card response omitted the sequence counter required by policy");
    }

    cardChallenge_ = response.cardChallenge;
    status = deriveSessionKeys(staticEncKey_, staticMacKey_, hostChallenge_,
                               cardChallenge_, sEnc_, sMac_, sRmac_);
    if (!status) {
        return fail(ErrorCode::KdfFailure, status.message());
    }

    Cmac expectedCardCryptogram{};
    status = deriveCardCryptogram(sMac_, hostChallenge_, cardChallenge_,
                                  expectedCardCryptogram);
    if (!status) {
        return fail(ErrorCode::KdfFailure, status.message());
    }

    if (!constantTimeEqual(expectedCardCryptogram.data(), response.cardCryptogram.data(),
                           kCryptogramSize)) {
        return fail(ErrorCode::CardCryptogramMismatch,
                    "constant-time card cryptogram comparison failed");
    }

    if (response.hasSequenceCounter) {
        if (hasLastSequenceCounter_ &&
            !counterGreaterThan(response.sequenceCounter, lastSequenceCounter_)) {
            return fail(ErrorCode::ReplayDetected,
                        "INITIALIZE UPDATE sequence counter did not advance");
        }
        pendingSequenceCounter_ = response.sequenceCounter;
        havePendingSequenceCounter_ = true;
    }

    status = deriveHostCryptogram(sMac_, hostChallenge_, cardChallenge_,
                                  hostCryptogram_);
    if (!status) {
        return fail(ErrorCode::KdfFailure, status.message());
    }

    status = validateSecurityLevel(config_.securityLevel);
    if (!status) {
        return fail(status.code(), status.message());
    }

    ExternalAuthenticateCommand command{};
    command.securityLevel = config_.securityLevel;
    command.hostCryptogram = hostCryptogram_;

    const std::uint8_t header[4] = {0x84U, 0x82U, command.securityLevel, 0x00U};
    status = computeCommandMac(sMac_, commandMacChain_, header, 0x10U,
                               Bytes(command.hostCryptogram.begin(),
                                     command.hostCryptogram.end()),
                               command.commandMac, commandMacChain_);
    if (!status) {
        return fail(status.code(), status.message());
    }

    externalAuthenticate_ = command;
    lastCommandMac_ = command.commandMac;
    negotiatedSecurityLevel_ = command.securityLevel;
    state_ = State::AwaitingExternalAuthenticateResponse;
    externalAuthenticateCommand = encodeExternalAuthenticateCommand(command);
    return Status::success();
}

Status SecureChannel::confirmExternalAuthenticate(const Bytes& responseApdu) {
    if (state_ != State::AwaitingExternalAuthenticateResponse) {
        return fail(ErrorCode::NotAwaitingExternalAuthenticate,
                    "EXTERNAL AUTHENTICATE response is not expected in the current state");
    }

    if (responseApdu.size() != 2U) {
        return fail(ErrorCode::InvalidResponseLength,
                    "EXTERNAL AUTHENTICATE response must contain only a status word");
    }
    if (responseApdu[0] != 0x90U || responseApdu[1] != 0x00U) {
        return fail(ErrorCode::ExternalAuthenticateFailed,
                    "card rejected EXTERNAL AUTHENTICATE");
    }

    if (havePendingSequenceCounter_) {
        lastSequenceCounter_ = pendingSequenceCounter_;
        hasLastSequenceCounter_ = true;
    }
    havePendingSequenceCounter_ = false;
    commandEncryptionCounter_ = 1U;
    state_ = State::Authenticated;
    return Status::success();
}

Status SecureChannel::wrapCommand(const Bytes& commandApdu, Bytes& protectedCommandApdu) {
    if (state_ != State::Authenticated) {
        return fail(ErrorCode::NotAuthenticated,
                    "protected command requested before authentication completed");
    }

    std::array<std::uint8_t, 4> header{};
    Bytes data;
    bool hasLe = false;
    std::uint8_t le = 0;
    if (!parseShortCommand(commandApdu, header, data, hasLe, le)) {
        return fail(ErrorCode::InvalidApdu,
                    "command APDU is truncated or uses unsupported extended length");
    }

    Bytes protectedData = data;
    if ((negotiatedSecurityLevel_ & kSecurityCDec) != 0U && !data.empty()) {
        protectedData = aesCbcEncrypt(
            sEnc_, makeEncryptionIcv(sEnc_, commandEncryptionCounter_),
            padIso9797Method2(data));
        ++commandEncryptionCounter_;
    }

    if (protectedData.size() + kCmacSize > 0xFFU) {
        return fail(ErrorCode::InvalidApdu,
                    "protected command data exceeds SCP03 short APDU capacity");
    }
    const std::uint8_t lc =
        static_cast<std::uint8_t>(protectedData.size() + kCmacSize);

    Cmac commandMac{};
    Block nextChaining{};
    Status status = computeCommandMac(sMac_, commandMacChain_, header.data(), lc,
                                      protectedData, commandMac, nextChaining);
    if (!status) {
        return fail(status.code(), status.message());
    }

    protectedCommandApdu.clear();
    protectedCommandApdu.reserve(5U + protectedData.size() + kCmacSize + (hasLe ? 1U : 0U));
    protectedCommandApdu.insert(protectedCommandApdu.end(), header.begin(), header.end());
    protectedCommandApdu.push_back(lc);
    protectedCommandApdu.insert(protectedCommandApdu.end(),
                                protectedData.begin(), protectedData.end());
    protectedCommandApdu.insert(protectedCommandApdu.end(),
                                commandMac.begin(), commandMac.end());
    if (hasLe) {
        protectedCommandApdu.push_back(le);
    }

    commandMacChain_ = nextChaining;
    lastCommandMac_ = commandMac;
    return Status::success();
}

bool SecureChannel::isAuthenticated() const noexcept {
    return state_ == State::Authenticated;
}

void SecureChannel::reset() noexcept {
    clearSessionState();
}

Status SecureChannel::setLastSequenceCounter(
    const std::array<std::uint8_t, kSequenceCounterSize>& counter) noexcept {
    if (state_ != State::Idle) {
        return Status::failure(ErrorCode::InvalidArgument,
                                "replay counter can only be changed while the channel is idle");
    }
    lastSequenceCounter_ = counter;
    hasLastSequenceCounter_ = true;
    return Status::success();
}

void SecureChannel::clearLastSequenceCounter() noexcept {
    hasLastSequenceCounter_ = false;
    lastSequenceCounter_.fill(0U);
}

bool SecureChannel::hasLastSequenceCounter() const noexcept {
    return hasLastSequenceCounter_;
}

const std::array<std::uint8_t, kSequenceCounterSize>&
SecureChannel::lastSequenceCounter() const noexcept {
    return lastSequenceCounter_;
}

const Block& SecureChannel::sEnc() const noexcept {
    return sEnc_;
}

const Block& SecureChannel::sMac() const noexcept {
    return sMac_;
}

const Block& SecureChannel::sRmac() const noexcept {
    return sRmac_;
}

const Cmac& SecureChannel::lastCommandMac() const noexcept {
    return lastCommandMac_;
}

const Block& SecureChannel::commandMacChainingValue() const noexcept {
    return commandMacChain_;
}

std::uint8_t SecureChannel::negotiatedSecurityLevel() const noexcept {
    return negotiatedSecurityLevel_;
}

Status SecureChannel::fail(ErrorCode code, std::string message) {
    clearSessionState();
    return Status::failure(code, std::move(message));
}

void SecureChannel::clearSessionState() noexcept {
    state_ = State::Idle;
    hostChallenge_.fill(0U);
    cardChallenge_.fill(0U);
    sEnc_.fill(0U);
    sMac_.fill(0U);
    sRmac_.fill(0U);
    hostCryptogram_.fill(0U);
    externalAuthenticate_ = ExternalAuthenticateCommand{};
    commandMacChain_.fill(0U);
    lastCommandMac_.fill(0U);
    commandEncryptionCounter_ = 1U;
    negotiatedSecurityLevel_ = 0;
    pendingSequenceCounter_.fill(0U);
    havePendingSequenceCounter_ = false;
}

Status SecureChannel::validateSecurityLevel(std::uint8_t level) const {
    if (!isSecurityLevelShapeValid(level)) {
        return Status::failure(ErrorCode::SecurityLevelInvalid,
                                "security level has reserved bits or omits C-MAC");
    }
    if (!isSecurityLevelShapeValid(config_.minimumSecurityLevel)) {
        return Status::failure(ErrorCode::SecurityLevelInvalid,
                                "configured minimum security level is malformed");
    }
    if ((level & config_.minimumSecurityLevel) != config_.minimumSecurityLevel) {
        return Status::failure(ErrorCode::SecurityLevelDowngrade,
                                "security level is below the configured policy floor");
    }
    return Status::success();
}

} // namespace scp03
