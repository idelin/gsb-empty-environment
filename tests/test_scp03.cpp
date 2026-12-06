#include "scp03/scp03.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
        ++g_failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

std::string hex(const std::uint8_t* data, std::size_t size) {
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (std::size_t index = 0; index < size; ++index) {
        output << std::setw(2) << static_cast<unsigned int>(data[index]);
    }
    return output.str();
}

std::string hex(const scp03::Bytes& data) {
    return hex(data.data(), data.size());
}

template <typename Container>
std::string hex(const Container& data) {
    return hex(data.data(), data.size());
}

std::vector<std::uint8_t> bytes(const std::string& value) {
    std::vector<std::uint8_t> output(value.size() / 2U);
    for (std::size_t index = 0; index < output.size(); ++index) {
        output[index] = static_cast<std::uint8_t>(
            std::stoul(value.substr(index * 2U, 2U), nullptr, 16));
    }
    return output;
}

template <std::size_t N>
std::array<std::uint8_t, N> array(const std::string& value) {
    const auto parsed = bytes(value);
    if (parsed.size() != N) {
        std::abort();
    }
    std::array<std::uint8_t, N> output{};
    std::memcpy(output.data(), parsed.data(), N);
    return output;
}

void checkBytes(const std::uint8_t* actual,
                const std::uint8_t* expected,
                std::size_t size,
                int line) {
    if (!scp03::constantTimeEqual(actual, expected, size)) {
        std::cerr << "FAIL line " << line << ": expected " << hex(expected, size)
                  << " actual " << hex(actual, size) << '\n';
        ++g_failures;
    }
}

#define CHECK_BYTES(actual, expected) \
    checkBytes((actual).data(), (expected).data(), (expected).size(), __LINE__)

const std::string kStaticKeyHex = "404142434445464748494A4B4C4D4E4F";

scp03::ChannelConfig strongConfig() {
    scp03::ChannelConfig config{};
    config.staticEncKey = array<16>(kStaticKeyHex);
    config.staticMacKey = array<16>(kStaticKeyHex);
    config.expectedKeyVersion = 0x01;
    config.securityLevel = scp03::kSecurityCmac | scp03::kSecurityCDec |
                           scp03::kSecurityRmac | scp03::kSecurityRenc;
    config.minimumSecurityLevel = config.securityLevel;
    config.requireSequenceCounter = true;
    return config;
}

scp03::Bytes initializeUpdateResponse(std::uint8_t keyVersion = 0x01,
                                      std::uint8_t scp = 0x03,
                                      std::uint8_t parameterI = 0x00,
                                      bool withCounter = true) {
    scp03::Bytes response = bytes(
        "00010203040506070809"
        "010300"
        "5051525354555657"
        "2DCD796410535BB1");
    response[10] = keyVersion;
    response[11] = scp;
    response[12] = parameterI;
    if (withCounter) {
        const auto counter = bytes("000001");
        response.insert(response.end(), counter.begin(), counter.end());
    }
    response.push_back(0x90U);
    response.push_back(0x00U);
    return response;
}

std::array<std::uint8_t, 8> hostChallenge() {
    return array<8>("4041424344454647");
}

bool completeHandshake(scp03::SecureChannel& channel,
                       std::array<std::uint8_t, 8> host,
                       scp03::Bytes response,
                       scp03::Bytes* externalAuthenticate = nullptr) {
    scp03::Bytes initializeUpdate;
    if (!channel.beginSession(host, initializeUpdate)) {
        return false;
    }

    scp03::Bytes externalAuthenticateCommand;
    if (!channel.processInitializeUpdateResponse(response, externalAuthenticateCommand)) {
        return false;
    }
    if (externalAuthenticate != nullptr) {
        *externalAuthenticate = externalAuthenticateCommand;
    }

    const scp03::Bytes success = bytes("9000");
    return channel.confirmExternalAuthenticate(success).ok();
}

scp03::Bytes cardCryptogramReference() {
    return bytes("2DCD796410535BB1");
}

void testAes128Fips197Vector() {
    const auto key = array<16>("000102030405060708090A0B0C0D0E0F");
    const auto plaintext = array<16>("00112233445566778899AABBCCDDEEFF");
    const auto expected = array<16>("69C4E0D86A7B0430D8CDB78070B4C55A");
    const auto ciphertext = scp03::aes128EncryptBlock(key, plaintext);
    CHECK_BYTES(ciphertext, expected);
}

void testAesCmacRfc4493Vectors() {
    const auto key = array<16>("2B7E151628AED2A6ABF7158809CF4F3C");
    CHECK_BYTES(scp03::aesCmac(key, bytes("")),
                array<16>("BB1D6929E95937287FA37D129B756746"));
    CHECK_BYTES(scp03::aesCmac(
                    key, bytes("6BC1BEE22E409F96E93D7E117393172A")),
                array<16>("070A16B46B4D4144F79BDD9DD04A287C"));
    CHECK_BYTES(scp03::aesCmac(
                    key,
                    bytes("6BC1BEE22E409F96E93D7E117393172A"
                          "AE2D8A571E03AC9C9EB76FAC45AF8E51"
                          "30C81C46A35CE411")),
                array<16>("DFA66747DE9AE63030CA32611497C827"));
    CHECK_BYTES(scp03::aesCmac(
                    key,
                    bytes("6BC1BEE22E409F96E93D7E117393172A"
                          "AE2D8A571E03AC9C9EB76FAC45AF8E51"
                          "30C81C46A35CE411E5FBC1191A0A52EF"
                          "F69F2445DF4F9B17AD2B417BE66C3710")),
                array<16>("51F0BEBF7E3B9D92FC49741779363CFE"));
}

void testScp03KdfReferenceVector() {
    const auto key = array<16>(kStaticKeyHex);
    const auto host = hostChallenge();
    scp03::Block sEnc{};
    scp03::Block sMac{};
    scp03::Block sRmac{};
    CHECK(scp03::deriveSessionKeys(key, key, host, array<8>("5051525354555657"),
                                   sEnc, sMac, sRmac).ok());
    CHECK_BYTES(sEnc, array<16>("90B3BFE7720483083192C3976EEE14D7"));
    CHECK_BYTES(sMac, array<16>("16F6E8C7EF8B54CD8702617CAA216BD3"));
    CHECK_BYTES(sRmac, array<16>("E3A1B078AF06FC1B476DB1EA79FEDAFB"));

    scp03::Cmac cardCryptogram{};
    scp03::Cmac hostCryptogram{};
    CHECK(scp03::deriveCardCryptogram(sMac, host, array<8>("5051525354555657"),
                                      cardCryptogram).ok());
    CHECK(scp03::deriveHostCryptogram(sMac, host, array<8>("5051525354555657"),
                                      hostCryptogram).ok());
    CHECK_BYTES(cardCryptogram, array<8>("2DCD796410535BB1"));
    CHECK_BYTES(hostCryptogram, array<8>("0338FEB4F87225FC"));
}

void testApduCodecAndStandardHandshake() {
    scp03::SecureChannel channel(strongConfig());
    const auto host = hostChallenge();

    scp03::Bytes initializeUpdateCommand;
    CHECK(channel.beginSession(host, initializeUpdateCommand).ok());
    CHECK(hex(initializeUpdateCommand) == "80500100084041424344454647");

    scp03::Bytes externalAuthenticateCommand;
    CHECK(channel.processInitializeUpdateResponse(initializeUpdateResponse(),
                                                   externalAuthenticateCommand).ok());
    CHECK(hex(externalAuthenticateCommand) ==
          "8482330010"
          "0338feb4f87225fc"
          "163662a55149a53c");

    const auto decodedResponse = [&]() {
        scp03::InitializeUpdateResponse parsed{};
        CHECK(scp03::decodeInitializeUpdateResponse(initializeUpdateResponse(), parsed).ok());
        CHECK(parsed.keyVersion == 0x01);
        CHECK(parsed.scpIdentifier == 0x03);
        CHECK(parsed.scpParameterI == 0x00);
        CHECK(parsed.hasSequenceCounter);
        CHECK_BYTES(parsed.cardChallenge, array<8>("5051525354555657"));
        CHECK_BYTES(parsed.cardCryptogram, cardCryptogramReference());
        return parsed;
    }();
    (void)decodedResponse;

    scp03::ExternalAuthenticateCommand parsedCommand{};
    CHECK(scp03::decodeExternalAuthenticateCommand(externalAuthenticateCommand,
                                                   parsedCommand).ok());
    CHECK(parsedCommand.securityLevel == 0x33);
    CHECK_BYTES(parsedCommand.hostCryptogram, array<8>("0338FEB4F87225FC"));
    CHECK_BYTES(parsedCommand.commandMac, array<8>("163662A55149A53C"));

    CHECK(channel.confirmExternalAuthenticate(bytes("9000")).ok());
    CHECK(channel.isAuthenticated());
    CHECK(channel.negotiatedSecurityLevel() == 0x33);
}

void testCommandMacChainingAndEncryption() {
    scp03::SecureChannel channel(strongConfig());
    const auto host = hostChallenge();
    CHECK(completeHandshake(channel, host, initializeUpdateResponse()));

    const scp03::Block chainAfterAuth = channel.commandMacChainingValue();

    scp03::Bytes protectedNoData;
    CHECK(channel.wrapCommand(bytes("80CA0000"), protectedNoData).ok());
    CHECK(protectedNoData.size() == 13U);
    CHECK(protectedNoData[4] == 0x08U);

    const auto header = std::array<std::uint8_t, 4>{
        protectedNoData[0], protectedNoData[1], protectedNoData[2], protectedNoData[3]};
    const auto receivedMac = array<8>(hex(protectedNoData.data() + 5, 8));
    scp03::Block nextChain{};
    CHECK(scp03::verifyCommandMac(channel.sMac(), chainAfterAuth, header.data(),
                                  0x08U, {}, receivedMac, nextChain).ok());
    CHECK_BYTES(nextChain, channel.commandMacChainingValue());

    const scp03::Block secondBefore = channel.commandMacChainingValue();
    scp03::Bytes protectedWithData;
    CHECK(channel.wrapCommand(bytes("80E2000004DEADBEEF"), protectedWithData).ok());
    CHECK(protectedWithData[4] == 0x18U);
    CHECK(protectedWithData.size() == 5U + 0x18U);

    const auto secondHeader = std::array<std::uint8_t, 4>{
        protectedWithData[0], protectedWithData[1],
        protectedWithData[2], protectedWithData[3]};
    const auto ciphertext = scp03::Bytes(protectedWithData.begin() + 5,
                                         protectedWithData.begin() + 5 + 16);
    const auto secondMac = array<8>(hex(protectedWithData.data() + 21, 8));
    scp03::Block secondChain{};
    CHECK(scp03::verifyCommandMac(channel.sMac(), secondBefore, secondHeader.data(),
                                  0x18U, ciphertext, secondMac, secondChain).ok());
    CHECK_BYTES(secondChain, channel.commandMacChainingValue());
}

void testTamperedCommandMacRejected() {
    scp03::SecureChannel channel(strongConfig());
    CHECK(completeHandshake(channel, hostChallenge(), initializeUpdateResponse()));

    const scp03::Block chainBefore = channel.commandMacChainingValue();
    scp03::Bytes protectedCommand;
    CHECK(channel.wrapCommand(bytes("80CA0000"), protectedCommand).ok());

    const std::array<std::uint8_t, 4> header = {
        protectedCommand[0], protectedCommand[1],
        protectedCommand[2], protectedCommand[3]};
    scp03::Cmac forgedMac = array<8>(hex(protectedCommand.data() + 5, 8));
    forgedMac[0] = static_cast<std::uint8_t>(forgedMac[0] ^ 0x80U);
    scp03::Block rejectedChain{};
    const auto status = scp03::verifyCommandMac(
        channel.sMac(), chainBefore, header.data(), 0x08U, {}, forgedMac,
        rejectedChain);
    CHECK(status.code() == scp03::ErrorCode::InvalidCommandMac);
}

void testTamperedCardCryptogram() {
    scp03::SecureChannel channel(strongConfig());
    auto response = initializeUpdateResponse();
    response[28] = static_cast<std::uint8_t>(response[28] ^ 0x01U);

    scp03::Bytes initializeUpdate;
    CHECK(channel.beginSession(hostChallenge(), initializeUpdate).ok());
    scp03::Bytes externalAuthenticate;
    const auto status = channel.processInitializeUpdateResponse(response, externalAuthenticate);
    CHECK(!status.ok());
    CHECK(status.code() == scp03::ErrorCode::CardCryptogramMismatch);
    CHECK(!channel.isAuthenticated());
    CHECK(channel.wrapCommand(bytes("80CA0000"), externalAuthenticate).code() ==
          scp03::ErrorCode::NotAuthenticated);
}

void testKeyVersionMismatch() {
    scp03::SecureChannel channel(strongConfig());
    scp03::Bytes initializeUpdate;
    CHECK(channel.beginSession(hostChallenge(), initializeUpdate).ok());
    scp03::Bytes externalAuthenticate;
    const auto status = channel.processInitializeUpdateResponse(
        initializeUpdateResponse(0x02), externalAuthenticate);
    CHECK(!status.ok());
    CHECK(status.code() == scp03::ErrorCode::KeyVersionMismatch);
    CHECK(!channel.isAuthenticated());
}

void testSecurityLevelDowngrade() {
    const std::uint8_t levels[] = {
        0x01U, 0x03U, 0x11U, 0x13U, 0x31U,
    };

    for (const std::uint8_t level : levels) {
        scp03::ChannelConfig config = strongConfig();
        config.securityLevel = level;
        config.minimumSecurityLevel = 0x33U;
        scp03::SecureChannel channel(config);
        scp03::Bytes initializeUpdate;
        const auto status = channel.beginSession(hostChallenge(), initializeUpdate);
        CHECK(!status.ok());
        CHECK(status.code() == scp03::ErrorCode::SecurityLevelDowngrade);
        CHECK(!channel.isAuthenticated());
    }

    scp03::ChannelConfig invalid = strongConfig();
    invalid.securityLevel = 0x02U;
    scp03::SecureChannel invalidChannel(invalid);
    scp03::Bytes command;
    const auto invalidStatus = invalidChannel.beginSession(hostChallenge(), command);
    CHECK(invalidStatus.code() == scp03::ErrorCode::SecurityLevelInvalid);
}

void testReplayRejected() {
    scp03::SecureChannel channel(strongConfig());
    const auto host = hostChallenge();
    CHECK(completeHandshake(channel, host, initializeUpdateResponse()));
    CHECK(channel.hasLastSequenceCounter());
    CHECK_BYTES(channel.lastSequenceCounter(), array<3>("000001"));

    channel.reset();
    scp03::Bytes initializeUpdate;
    CHECK(channel.beginSession(host, initializeUpdate).ok());
    scp03::Bytes externalAuthenticate;
    const auto status =
        channel.processInitializeUpdateResponse(initializeUpdateResponse(), externalAuthenticate);
    CHECK(!status.ok());
    CHECK(status.code() == scp03::ErrorCode::ReplayDetected);
    CHECK(!channel.isAuthenticated());
}

void testTruncatedAndMalformedApdus() {
    auto response = initializeUpdateResponse();
    response.pop_back();
    scp03::InitializeUpdateResponse parsed{};
    const auto status = scp03::decodeInitializeUpdateResponse(response, parsed);
    CHECK(status.code() == scp03::ErrorCode::InvalidResponseLength);

    auto badStatus = initializeUpdateResponse();
    badStatus[badStatus.size() - 2U] = 0x6AU;
    badStatus[badStatus.size() - 1U] = 0x80U;
    CHECK(scp03::decodeInitializeUpdateResponse(badStatus, parsed).code() ==
          scp03::ErrorCode::UnexpectedStatusWord);

    scp03::ExternalAuthenticateCommand command{};
    auto truncatedCommand = bytes("84823300100338FEB4F87225FC163662A5");
    CHECK(scp03::decodeExternalAuthenticateCommand(truncatedCommand, command).code() ==
          scp03::ErrorCode::InvalidApdu);

    scp03::SecureChannel channel(strongConfig());
    scp03::Bytes initializeUpdate;
    CHECK(channel.beginSession(hostChallenge(), initializeUpdate).ok());
    scp03::Bytes externalAuthenticate;
    CHECK(channel.processInitializeUpdateResponse(initializeUpdateResponse(),
                                                  externalAuthenticate).ok());
    CHECK(channel.confirmExternalAuthenticate(bytes("90")).code() ==
          scp03::ErrorCode::InvalidResponseLength);
    CHECK(!channel.isAuthenticated());

    scp03::SecureChannel rejectedChannel(strongConfig());
    CHECK(rejectedChannel.beginSession(hostChallenge(), initializeUpdate).ok());
    CHECK(rejectedChannel.processInitializeUpdateResponse(initializeUpdateResponse(),
                                                          externalAuthenticate).ok());
    CHECK(rejectedChannel.confirmExternalAuthenticate(bytes("6A80")).code() ==
          scp03::ErrorCode::ExternalAuthenticateFailed);
    CHECK(!rejectedChannel.isAuthenticated());
    CHECK(rejectedChannel.confirmExternalAuthenticate(bytes("9000")).code() ==
          scp03::ErrorCode::NotAwaitingExternalAuthenticate);
}

void testUnauthenticatedProtectedCommandRejected() {
    scp03::SecureChannel channel(strongConfig());
    scp03::Bytes initializeUpdate;
    CHECK(channel.beginSession(hostChallenge(), initializeUpdate).ok());
    scp03::Bytes protectedCommand;
    const auto status = channel.wrapCommand(bytes("80CA0000"), protectedCommand);
    CHECK(status.code() == scp03::ErrorCode::NotAuthenticated);
    CHECK(!channel.isAuthenticated());
}

void testTruncatedProtectedCommandRejected() {
    scp03::SecureChannel channel(strongConfig());
    CHECK(completeHandshake(channel, hostChallenge(), initializeUpdateResponse()));

    scp03::Bytes protectedCommand;
    const auto status = channel.wrapCommand(bytes("80E2000005DEAD"), protectedCommand);
    CHECK(status.code() == scp03::ErrorCode::InvalidApdu);
    CHECK(!channel.isAuthenticated());
    CHECK(channel.wrapCommand(bytes("80CA0000"), protectedCommand).code() ==
          scp03::ErrorCode::NotAuthenticated);
}

void testOptionalSequenceCounterAndPolicy() {
    scp03::ChannelConfig config = strongConfig();
    config.requireSequenceCounter = false;
    scp03::SecureChannel channel(config);
    const auto host = hostChallenge();

    scp03::Bytes initializeUpdate;
    CHECK(channel.beginSession(host, initializeUpdate).ok());
    scp03::Bytes externalAuthenticate;
    CHECK(channel.processInitializeUpdateResponse(
        initializeUpdateResponse(0x01, 0x03, 0x00, false), externalAuthenticate).ok());
    CHECK(channel.confirmExternalAuthenticate(bytes("9000")).ok());
    CHECK(!channel.hasLastSequenceCounter());
}

} // namespace

int main() {
    testAes128Fips197Vector();
    testAesCmacRfc4493Vectors();
    testScp03KdfReferenceVector();
    testApduCodecAndStandardHandshake();
    testCommandMacChainingAndEncryption();
    testTamperedCommandMacRejected();
    testTamperedCardCryptogram();
    testKeyVersionMismatch();
    testSecurityLevelDowngrade();
    testReplayRejected();
    testTruncatedAndMalformedApdus();
    testUnauthenticatedProtectedCommandRejected();
    testTruncatedProtectedCommandRejected();
    testOptionalSequenceCounterAndPolicy();

    if (g_failures != 0) {
        std::cerr << g_failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "all SCP03 tests passed\n";
    return 0;
}
