#include "scp03/scp03.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace scp03 {

Status::Status(ErrorCode code, std::string message)
    : code_(code), message_(std::move(message)) {}

bool Status::ok() const noexcept {
    return code_ == ErrorCode::None;
}

Status::operator bool() const noexcept {
    return ok();
}

ErrorCode Status::code() const noexcept {
    return code_;
}

const std::string& Status::message() const noexcept {
    return message_;
}

Status Status::success() noexcept {
    return {};
}

Status Status::failure(ErrorCode code, std::string message) {
    return Status(code, std::move(message));
}

const char* errorCodeName(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::None:
        return "none";
    case ErrorCode::InvalidArgument:
        return "invalid_argument";
    case ErrorCode::InvalidResponseLength:
        return "invalid_response_length";
    case ErrorCode::UnexpectedStatusWord:
        return "unexpected_status_word";
    case ErrorCode::InvalidApdu:
        return "invalid_apdu";
    case ErrorCode::UnsupportedScp:
        return "unsupported_scp";
    case ErrorCode::InvalidKeyInformation:
        return "invalid_key_information";
    case ErrorCode::KeyVersionMismatch:
        return "key_version_mismatch";
    case ErrorCode::CardCryptogramMismatch:
        return "card_cryptogram_mismatch";
    case ErrorCode::SecurityLevelInvalid:
        return "security_level_invalid";
    case ErrorCode::SecurityLevelDowngrade:
        return "security_level_downgrade";
    case ErrorCode::SequenceCounterMissing:
        return "sequence_counter_missing";
    case ErrorCode::ReplayDetected:
        return "replay_detected";
    case ErrorCode::NotAuthenticated:
        return "not_authenticated";
    case ErrorCode::InvalidCommandMac:
        return "invalid_command_mac";
    case ErrorCode::NotAwaitingInitializeUpdate:
        return "not_awaiting_initialize_update";
    case ErrorCode::NotAwaitingExternalAuthenticate:
        return "not_awaiting_external_authenticate";
    case ErrorCode::ExternalAuthenticateFailed:
        return "external_authenticate_failed";
    case ErrorCode::KdfFailure:
        return "kdf_failure";
    }
    return "unknown";
}

bool constantTimeEqual(const std::uint8_t* lhs,
                       const std::uint8_t* rhs,
                       std::size_t size) noexcept {
    if (lhs == nullptr || rhs == nullptr) {
        return false;
    }

    volatile std::uint8_t difference = 0;
    for (std::size_t index = 0; index < size; ++index) {
        difference = static_cast<std::uint8_t>(difference | (lhs[index] ^ rhs[index]));
    }
    return difference == 0;
}

Status scp03Kdf(const Block& key,
                std::uint8_t label,
                const Bytes& context,
                std::size_t outputBits,
                Bytes& output) {
    if (outputBits == 0U || outputBits % 8U != 0U || outputBits > 0xFFFFU) {
        return Status::failure(ErrorCode::InvalidArgument,
                                "KDF output length must be a non-zero byte multiple <= 65535 bits");
    }

    const std::size_t outputBytes = outputBits / 8U;
    const std::size_t blockCount = (outputBytes + kAesBlockSize - 1U) / kAesBlockSize;
    if (blockCount > 255U) {
        return Status::failure(ErrorCode::InvalidArgument, "KDF output requires too many blocks");
    }

    Bytes derived;
    derived.reserve(blockCount * kAesBlockSize);

    for (std::size_t counter = 1; counter <= blockCount; ++counter) {
        Bytes input;
        input.reserve(3U + context.size() + 2U);
        input.push_back(static_cast<std::uint8_t>(counter));
        input.push_back(label);
        input.push_back(0x00U);
        input.insert(input.end(), context.begin(), context.end());
        input.push_back(static_cast<std::uint8_t>((outputBits >> 8U) & 0xFFU));
        input.push_back(static_cast<std::uint8_t>(outputBits & 0xFFU));

        const Block mac = aesCmac(key, input);
        derived.insert(derived.end(), mac.begin(), mac.end());
    }

    derived.resize(outputBytes);
    output.assign(derived.begin(), derived.end());
    return Status::success();
}

Status deriveSessionKeys(const Block& staticEncKey,
                         const Block& staticMacKey,
                         const std::array<std::uint8_t, kChallengeSize>& hostChallenge,
                         const std::array<std::uint8_t, kChallengeSize>& cardChallenge,
                         Block& sEnc,
                         Block& sMac,
                         Block& sRmac) {
    Bytes context;
    context.reserve(2U * kChallengeSize);
    context.insert(context.end(), hostChallenge.begin(), hostChallenge.end());
    context.insert(context.end(), cardChallenge.begin(), cardChallenge.end());

    Bytes output;
    Status status = scp03Kdf(staticEncKey, kKdfSEnc, context, 128U, output);
    if (!status) {
        return status;
    }
    std::copy(output.begin(), output.end(), sEnc.begin());

    status = scp03Kdf(staticMacKey, kKdfSMac, context, 128U, output);
    if (!status) {
        return status;
    }
    std::copy(output.begin(), output.end(), sMac.begin());

    status = scp03Kdf(staticMacKey, kKdfSRmac, context, 128U, output);
    if (!status) {
        return status;
    }
    std::copy(output.begin(), output.end(), sRmac.begin());
    return Status::success();
}

Status deriveCryptogram(const Block& sMac,
                        std::uint8_t label,
                        const std::array<std::uint8_t, kChallengeSize>& hostChallenge,
                        const std::array<std::uint8_t, kChallengeSize>& cardChallenge,
                        Cmac& cryptogram) {
    Bytes context;
    context.reserve(2U * kChallengeSize);
    context.insert(context.end(), hostChallenge.begin(), hostChallenge.end());
    context.insert(context.end(), cardChallenge.begin(), cardChallenge.end());

    Bytes output;
    Status status = scp03Kdf(sMac, label, context, 64U, output);
    if (!status) {
        return status;
    }
    std::copy(output.begin(), output.end(), cryptogram.begin());
    return Status::success();
}

Status deriveCardCryptogram(const Block& sMac,
                            const std::array<std::uint8_t, kChallengeSize>& hostChallenge,
                            const std::array<std::uint8_t, kChallengeSize>& cardChallenge,
                            Cmac& cryptogram) {
    return deriveCryptogram(sMac, kKdfCardCryptogram, hostChallenge, cardChallenge, cryptogram);
}

Status deriveHostCryptogram(const Block& sMac,
                            const std::array<std::uint8_t, kChallengeSize>& hostChallenge,
                            const std::array<std::uint8_t, kChallengeSize>& cardChallenge,
                            Cmac& cryptogram) {
    return deriveCryptogram(sMac, kKdfHostCryptogram, hostChallenge, cardChallenge, cryptogram);
}

} // namespace scp03
