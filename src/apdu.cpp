#include "scp03/scp03.hpp"

#include <algorithm>
#include <cstring>

namespace {

bool successStatus(std::uint16_t statusWord) noexcept {
    return statusWord == 0x9000U;
}

std::uint16_t readStatusWord(const scp03::Bytes& apdu) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(apdu[apdu.size() - 2U]) << 8U) |
        static_cast<std::uint16_t>(apdu[apdu.size() - 1U]));
}

} // namespace

namespace scp03 {

Bytes encodeInitializeUpdateCommand(
    std::uint8_t keyVersion,
    const std::array<std::uint8_t, kChallengeSize>& hostChallenge) {
    Bytes command;
    command.reserve(13U);
    command.push_back(0x80U);
    command.push_back(0x50U);
    command.push_back(keyVersion);
    command.push_back(0x00U);
    command.push_back(static_cast<std::uint8_t>(kChallengeSize));
    command.insert(command.end(), hostChallenge.begin(), hostChallenge.end());
    return command;
}

Status decodeInitializeUpdateResponse(const Bytes& responseApdu,
                                      InitializeUpdateResponse& response) {
    std::size_t dataLength = 0;

    if (responseApdu.size() == kInitializeUpdateDataSize ||
        responseApdu.size() == kInitializeUpdateWithCounterDataSize) {
        dataLength = responseApdu.size();
    } else if (responseApdu.size() == kInitializeUpdateDataSize + 2U ||
               responseApdu.size() == kInitializeUpdateWithCounterDataSize + 2U) {
        if (!successStatus(readStatusWord(responseApdu))) {
            return Status::failure(ErrorCode::UnexpectedStatusWord,
                                    "INITIALIZE UPDATE returned a non-9000 status word");
        }
        dataLength = responseApdu.size() - 2U;
    } else if (responseApdu.size() >= 2U &&
               (responseApdu.size() - 2U == kInitializeUpdateDataSize ||
                responseApdu.size() - 2U == kInitializeUpdateWithCounterDataSize)) {
        return Status::failure(ErrorCode::UnexpectedStatusWord,
                                "INITIALIZE UPDATE returned a non-9000 status word");
    } else {
        return Status::failure(
            ErrorCode::InvalidResponseLength,
            "INITIALIZE UPDATE response must contain exactly 29 or 32 data bytes");
    }

    InitializeUpdateResponse parsed{};
    std::copy_n(responseApdu.begin(), kKeyDiversificationDataSize,
                parsed.keyDiversificationData.begin());
    parsed.keyVersion = responseApdu[10];
    parsed.scpIdentifier = responseApdu[11];
    parsed.scpParameterI = responseApdu[12];
    std::copy_n(responseApdu.begin() + 13, kChallengeSize, parsed.cardChallenge.begin());
    std::copy_n(responseApdu.begin() + 21, kCryptogramSize, parsed.cardCryptogram.begin());

    if (dataLength == kInitializeUpdateWithCounterDataSize) {
        parsed.hasSequenceCounter = true;
        std::copy_n(responseApdu.begin() + 29, kSequenceCounterSize,
                    parsed.sequenceCounter.begin());
    }

    response = parsed;
    return Status::success();
}

Bytes encodeExternalAuthenticateCommand(const ExternalAuthenticateCommand& command) {
    Bytes apdu;
    apdu.reserve(21U);
    apdu.push_back(0x84U);
    apdu.push_back(0x82U);
    apdu.push_back(command.securityLevel);
    apdu.push_back(0x00U);
    apdu.push_back(0x10U);
    apdu.insert(apdu.end(), command.hostCryptogram.begin(), command.hostCryptogram.end());
    apdu.insert(apdu.end(), command.commandMac.begin(), command.commandMac.end());
    return apdu;
}

Status decodeExternalAuthenticateCommand(const Bytes& commandApdu,
                                         ExternalAuthenticateCommand& command) {
    if (commandApdu.size() != 21U) {
        return Status::failure(ErrorCode::InvalidApdu,
                                "EXTERNAL AUTHENTICATE APDU must be exactly 21 bytes");
    }
    if (commandApdu[0] != 0x84U || commandApdu[1] != 0x82U ||
        commandApdu[3] != 0x00U || commandApdu[4] != 0x10U) {
        return Status::failure(ErrorCode::InvalidApdu,
                                "malformed EXTERNAL AUTHENTICATE APDU header");
    }

    ExternalAuthenticateCommand parsed{};
    parsed.securityLevel = commandApdu[2];
    std::copy_n(commandApdu.begin() + 5, kCryptogramSize, parsed.hostCryptogram.begin());
    std::copy_n(commandApdu.begin() + 13, kCmacSize, parsed.commandMac.begin());
    command = parsed;
    return Status::success();
}

Status computeCommandMac(const Block& sMac,
                         const Block& chainingValue,
                         const std::uint8_t header[4],
                         std::uint8_t lc,
                         const Bytes& dataWithoutMac,
                         Cmac& commandMac,
                         Block& nextChainingValue) {
    if (lc != dataWithoutMac.size() + kCmacSize ||
        dataWithoutMac.size() + kCmacSize > 0xFFU) {
        return Status::failure(ErrorCode::InvalidApdu,
                                "C-MAC Lc must include the eight-byte C-MAC");
    }

    Bytes macInput;
    macInput.reserve(kAesBlockSize + 5U + dataWithoutMac.size());
    macInput.insert(macInput.end(), chainingValue.begin(), chainingValue.end());
    macInput.insert(macInput.end(), header, header + 4);
    macInput.push_back(lc);
    macInput.insert(macInput.end(), dataWithoutMac.begin(), dataWithoutMac.end());

    const Block fullMac = aesCmac(sMac, macInput);
    std::copy_n(fullMac.begin(), kCmacSize, commandMac.begin());
    nextChainingValue = fullMac;
    return Status::success();
}

Status verifyCommandMac(const Block& sMac,
                        const Block& chainingValue,
                        const std::uint8_t header[4],
                        std::uint8_t lc,
                        const Bytes& dataWithoutMac,
                        const Cmac& receivedMac,
                        Block& nextChainingValue) {
    Cmac expectedMac{};
    Block expectedChaining{};
    Status status = computeCommandMac(sMac, chainingValue, header, lc,
                                      dataWithoutMac, expectedMac, expectedChaining);
    if (!status) {
        return status;
    }

    if (!constantTimeEqual(expectedMac.data(), receivedMac.data(), kCmacSize)) {
        return Status::failure(ErrorCode::InvalidCommandMac,
                                "C-MAC verification failed");
    }

    nextChainingValue = expectedChaining;
    return Status::success();
}

} // namespace scp03
