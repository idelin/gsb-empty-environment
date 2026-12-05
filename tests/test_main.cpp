#include "rplsec/rplsec.hpp"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

int gChecks = 0;
int gFailures = 0;
const char* gCurrentTest = "";

#define CHECK(condition)                                                    \
    do {                                                                    \
        ++gChecks;                                                          \
        if (!(condition)) {                                                 \
            ++gFailures;                                                    \
            std::cerr << "FAIL [" << gCurrentTest << "] " << __FILE__       \
                      << ":" << __LINE__ << "  " #condition "\n";           \
        }                                                                   \
    } while (false)

struct TestCase {
    const char* name;
    void (*function)();
};

rplsec::Aes128Key makeKey(std::uint8_t seed) {
    rplsec::Aes128Key key{};
    for (std::size_t index = 0; index < key.size(); ++index) {
        key[index] = static_cast<std::uint8_t>(seed + index);
    }
    return key;
}

rplsec::SourceId makeSource(std::uint8_t seed) {
    rplsec::SourceId source{};
    for (std::size_t index = 0; index < source.size(); ++index) {
        source[index] = static_cast<std::uint8_t>(seed + index * 3U);
    }
    return source;
}

rplsec::DodagId makeDodagId(std::uint8_t seed) {
    rplsec::DodagId id{};
    for (std::size_t index = 0; index < id.size(); ++index) {
        id[index] = static_cast<std::uint8_t>(seed + index);
    }
    return id;
}

rplsec::RplControlMessage makeDio(std::uint8_t instanceId,
                                std::uint8_t version, std::uint16_t rank,
                                std::uint32_t counter, std::uint8_t seed) {
    rplsec::RplControlMessage message;
    message.code = rplsec::ControlCode::SecureDio;
    message.security.level = rplsec::SecurityLevel::EncMac64;
    message.security.kim = rplsec::KeyIdMode::GroupKeyIndex;
    message.security.counter = counter;
    message.security.keyIndex = 7;
    message.dio.instanceId = instanceId;
    message.dio.versionNumber = version;
    message.dio.rank = rank;
    message.dio.grounded = true;
    message.dio.mop = 1;
    message.dio.prf = 2;
    message.dio.dtsn = static_cast<std::uint8_t>(version + 1U);
    message.dio.dodagId = makeDodagId(seed);
    return message;
}

rplsec::RplControlMessage makeDao(std::uint8_t instanceId,
                                std::uint32_t counter,
                                std::uint8_t seed) {
    rplsec::RplControlMessage message;
    message.code = rplsec::ControlCode::SecureDao;
    message.security.level = rplsec::SecurityLevel::EncMac32;
    message.security.kim = rplsec::KeyIdMode::GroupKeyIndex;
    message.security.counter = counter;
    message.security.keyIndex = 9;
    message.dao.instanceId = instanceId;
    message.dao.daoAckRequested = true;
    message.dao.dodagIdPresent = true;
    message.dao.daoSequence = 4;
    message.dao.dodagId = makeDodagId(seed);

    rplsec::RplOption target;
    target.type = static_cast<std::uint8_t>(
        rplsec::OptionType::RplTarget);
    target.value.assign(18, 0x11);
    message.dao.options.push_back(target);
    return message;
}

rplsec::SecurityPolicy securePolicy(
    rplsec::SecurityLevel minimum =
        rplsec::SecurityLevel::EncMac64) {
    rplsec::SecurityPolicy policy;
    policy.secureRequired = true;
    policy.minimumLevel = minimum;
    policy.requireConfidentiality = false;
    policy.allowedKeyModes = 0x0F;
    policy.minimumRank = 256;
    policy.maximumRank = 0xFFFE;
    policy.enforceLollipopVersion = true;
    return policy;
}

bool rawSeal(const rplsec::RplControlMessage& message,
             const rplsec::Aes128Key& key,
             const rplsec::SourceId& sourceId,
             std::vector<std::uint8_t>& packet) {
    std::vector<std::uint8_t> body;
    rplsec::ErrorCode error = rplsec::ErrorCode::Ok;
    if (!rplsec::encodeControlBody(message, body, error)) {
        return false;
    }
    std::vector<std::uint8_t> security;
    if (!rplsec::SecureRplCodec::encodeSecuritySection(
            message.security, security, error)) {
        return false;
    }
    std::vector<std::uint8_t> aad = {
        rplsec::kIcmpv6RplType,
        static_cast<std::uint8_t>(message.code), 0U, 0U};
    aad.insert(aad.end(), security.begin(), security.end());
    const rplsec::CcmNonce nonce = rplsec::makeCcmNonce(
        sourceId, message.security.counter, message.security.kim,
        message.security.level);
    const std::size_t micLength =
        rplsec::micLength(message.security.level);
    rplsec::Mic128 mic{};
    std::vector<std::uint8_t> protectedBody;
    if (!rplsec::ccm::seal(key, nonce.data(), nonce.size(), aad.data(),
                           aad.size(), body.data(), body.size(), micLength,
                           protectedBody, mic, error)) {
        return false;
    }
    packet = {
        rplsec::kIcmpv6RplType,
        static_cast<std::uint8_t>(message.code),
        static_cast<std::uint8_t>(message.icmpChecksum >> 8U),
        static_cast<std::uint8_t>(message.icmpChecksum)};
    packet.insert(packet.end(), security.begin(), security.end());
    packet.insert(packet.end(), protectedBody.begin(), protectedBody.end());
    packet.insert(packet.end(), mic.begin(), mic.begin() + micLength);
    return true;
}

void testAesKnownVector() {
    const rplsec::Aes128Key key = {
        0x00U, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U,
        0x08U, 0x09U, 0x0AU, 0x0BU, 0x0CU, 0x0DU, 0x0EU, 0x0FU};
    const std::array<std::uint8_t, 16> plaintext = {
        0x00U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U, 0x77U,
        0x88U, 0x99U, 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const std::array<std::uint8_t, 16> expected = {
        0x69U, 0xC4U, 0xE0U, 0xD8U, 0x6AU, 0x7BU, 0x04U, 0x30U,
        0xD8U, 0xCDU, 0xB7U, 0x80U, 0x70U, 0xB4U, 0xC5U, 0x5AU};
    rplsec::Aes128 aes(key);
    std::array<std::uint8_t, 16> encrypted{};
    aes.encryptBlock(plaintext.data(), encrypted.data());
    CHECK(encrypted == expected);
}

void testCcmKnownVectorAndConstantTimeCompare() {
    const rplsec::Aes128Key key = {
        0xC0U, 0xC1U, 0xC2U, 0xC3U, 0xC4U, 0xC5U, 0xC6U, 0xC7U,
        0xC8U, 0xC9U, 0xCAU, 0xCBU, 0xCCU, 0xCDU, 0xCEU, 0xCFU};
    const std::array<std::uint8_t, 13> nonce = {
        0x00U, 0x00U, 0x00U, 0x03U, 0x02U, 0x01U, 0x00U,
        0xA0U, 0xA1U, 0xA2U, 0xA3U, 0xA4U, 0xA5U};
    const std::array<std::uint8_t, 8> aad = {
        0x00U, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U};
    const std::array<std::uint8_t, 16> plaintext = {
        0x08U, 0x09U, 0x0AU, 0x0BU, 0x0CU, 0x0DU, 0x0EU, 0x0FU,
        0x10U, 0x11U, 0x12U, 0x13U, 0x14U, 0x15U, 0x16U, 0x17U};
    const std::array<std::uint8_t, 16> expectedCipher = {
        0x58U, 0x8CU, 0x97U, 0x9AU, 0x61U, 0xC6U, 0x63U, 0xD2U,
        0xF0U, 0x66U, 0xD0U, 0xC2U, 0xC0U, 0xF9U, 0x89U, 0x80U};
    const std::array<std::uint8_t, 8> expectedMic = {
        0x17U, 0xE8U, 0xD1U, 0x2CU, 0xFDU, 0xF9U, 0x26U, 0xE0U};

    std::vector<std::uint8_t> ciphertext;
    rplsec::Mic128 mic{};
    rplsec::ErrorCode error = rplsec::ErrorCode::Ok;
    CHECK(rplsec::ccm::seal(
        key, nonce.data(), nonce.size(), aad.data(), aad.size(),
        plaintext.data(), plaintext.size(), 8U, ciphertext, mic, error));
    CHECK(ciphertext ==
          std::vector<std::uint8_t>(expectedCipher.begin(),
                                    expectedCipher.end()));
    CHECK(rplsec::constantTimeEqual(mic.data(), expectedMic.data(), 8U));

    std::vector<std::uint8_t> recovered;
    CHECK(rplsec::ccm::open(
        key, nonce.data(), nonce.size(), aad.data(), aad.size(),
        ciphertext.data(), ciphertext.size(), expectedMic.data(), 8U,
        recovered, error));
    CHECK(recovered ==
          std::vector<std::uint8_t>(plaintext.begin(), plaintext.end()));

    std::array<std::uint8_t, 8> different = expectedMic;
    different[7] ^= 0x01U;
    CHECK(!rplsec::constantTimeEqual(mic.data(), different.data(), 8U));
}

void testSecureDioRoundTripAndAuthentication() {
    const auto key = makeKey(0x10U);
    const auto source = makeSource(0x20U);
    const auto otherSource = makeSource(0x40U);
    rplsec::RplSecurityEngine engine;
    engine.setDefaultPolicy(securePolicy());
    engine.setInstancePolicy(1U, securePolicy());
    rplsec::ErrorCode error = rplsec::ErrorCode::Ok;
    CHECK(engine.registerKey(source, 7U, key, error));

    auto message = makeDio(1U, 240U, 256U, 1U, 0x60U);
    message.security.kim = rplsec::KeyIdMode::GroupKeySource4;
    for (std::size_t index = 0; index < 4U; ++index) {
        message.security.keySource[index] =
            static_cast<std::uint8_t>(0xA0U + index);
    }
    rplsec::RplOption configuration;
    configuration.type = static_cast<std::uint8_t>(
        rplsec::OptionType::DodagConfiguration);
    configuration.value.assign(14, 0x00U);
    configuration.value[1] = 0x38U;
    message.dio.options.push_back(configuration);
    rplsec::RplOption prefix;
    prefix.type = static_cast<std::uint8_t>(
        rplsec::OptionType::PrefixInformation);
    prefix.value.assign(30, 0x00U);
    prefix.value[0] = 0x40U;
    message.dio.options.push_back(prefix);

    std::vector<std::uint8_t> packet;
    CHECK(engine.seal(message, source, source, 7U, packet, error));
    CHECK(packet.size() > 24U);

    auto outcome = engine.receive(source, packet);
    CHECK(outcome.accepted);
    CHECK(outcome.authenticated);
    CHECK(outcome.error == rplsec::ErrorCode::Ok);
    CHECK(outcome.message.code == rplsec::ControlCode::SecureDio);
    CHECK(outcome.message.dio.instanceId == 1U);
    CHECK(outcome.message.dio.versionNumber == 240U);
    CHECK(outcome.message.dio.rank == 256U);
    CHECK(outcome.message.dio.dodagId == message.dio.dodagId);
    CHECK(outcome.message.dio.options.size() == 2U);
    CHECK(outcome.message.dio.options[0].value.size() == 14U);
    CHECK(outcome.message.dio.options[1].value.size() == 30U);

    auto tampered = packet;
    tampered[tampered.size() - 9U] ^= 0x80U;
    auto tamperedOutcome = engine.receive(source, tampered);
    CHECK(!tamperedOutcome.accepted);
    CHECK(tamperedOutcome.error ==
          rplsec::ErrorCode::AuthenticationFailed);
    CHECK(engine.highestAuthenticatedCounter(source, 7U) == 1U);
    CHECK(engine.stats().authenticationFailures == 1U);

    auto wrongSourceOutcome = engine.receive(otherSource, packet);
    CHECK(!wrongSourceOutcome.accepted);
    CHECK(wrongSourceOutcome.error ==
          rplsec::ErrorCode::UnknownKey);
}

void testSecureDaoMacAndEncryption() {
    const auto key = makeKey(0x90U);
    const auto source = makeSource(0x80U);
    rplsec::SecurityPolicy policy =
        securePolicy(rplsec::SecurityLevel::Mac32);
    policy.minimumRank = 0U;
    rplsec::RplSecurityEngine engine;
    engine.setDefaultPolicy(policy);
    engine.setInstancePolicy(2U, policy);
    rplsec::ErrorCode error = rplsec::ErrorCode::Ok;
    CHECK(engine.registerKey(source, 9U, key, error));

    auto encryptedDao = makeDao(2U, 1U, 0x70U);
    std::vector<std::uint8_t> encryptedPacket;
    CHECK(engine.seal(encryptedDao, source, source, 9U, encryptedPacket,
                      error));
    auto encryptedOutcome = engine.receive(source, encryptedPacket);
    CHECK(encryptedOutcome.accepted);
    CHECK(encryptedOutcome.message.code ==
          rplsec::ControlCode::SecureDao);
    CHECK(encryptedOutcome.message.dao.instanceId == 2U);
    CHECK(encryptedOutcome.message.dao.dodagIdPresent);
    CHECK(encryptedOutcome.message.dao.daoSequence == 4U);
    CHECK(encryptedOutcome.message.dao.options.size() == 1U);

    auto macOnlyDao = makeDao(2U, 2U, 0x71U);
    macOnlyDao.security.level = rplsec::SecurityLevel::Mac32;
    std::vector<std::uint8_t> macPacket;
    CHECK(engine.seal(macOnlyDao, source, source, 9U, macPacket, error));
    auto macOutcome = engine.receive(source, macPacket);
    CHECK(macOutcome.accepted);
    CHECK(macOutcome.authenticated);
}

void testDowngradeAndPlaintextInjection() {
    const auto key = makeKey(0x30U);
    const auto source = makeSource(0x50U);
    rplsec::RplSecurityEngine engine;
    engine.setDefaultPolicy(securePolicy());
    engine.setInstancePolicy(3U, securePolicy());
    rplsec::ErrorCode error = rplsec::ErrorCode::Ok;
    CHECK(engine.registerKey(source, 7U, key, error));

    auto lowLevel = makeDio(3U, 240U, 256U, 2U, 0x10U);
    lowLevel.security.level = rplsec::SecurityLevel::Mac32;
    std::vector<std::uint8_t> lowLevelPacket;
    CHECK(rplsec::SecureRplCodec::seal(lowLevel, key, source,
                                       lowLevelPacket, error));
    auto lowOutcome = engine.receive(source, lowLevelPacket);
    CHECK(!lowOutcome.accepted);
    CHECK(lowOutcome.authenticated);
    CHECK(lowOutcome.error == rplsec::ErrorCode::SecurityDowngrade);
    CHECK(engine.stats().downgradeDrops == 1U);

    auto unsecure = makeDio(3U, 241U, 256U, 3U, 0x11U);
    unsecure.code = rplsec::ControlCode::Dio;
    std::vector<std::uint8_t> body;
    CHECK(rplsec::encodeControlBody(unsecure, body, error));
    std::vector<std::uint8_t> plaintextPacket = {
        rplsec::kIcmpv6RplType, 0x01U, 0x00U, 0x00U};
    plaintextPacket.insert(plaintextPacket.end(), body.begin(), body.end());
    auto plaintextOutcome = engine.receive(source, plaintextPacket);
    CHECK(!plaintextOutcome.accepted);
    CHECK(plaintextOutcome.error ==
          rplsec::ErrorCode::PlaintextNotAllowed);
    CHECK(engine.stats().downgradeDrops == 2U);

    auto unknownKeyFrame = makeDio(3U, 242U, 256U, 4U, 0x12U);
    unknownKeyFrame.security.keyIndex = 42U;
    std::vector<std::uint8_t> unknownPacket;
    CHECK(rplsec::SecureRplCodec::seal(unknownKeyFrame, key, source,
                                       unknownPacket, error));
    auto unknownOutcome = engine.receive(source, unknownPacket);
    CHECK(!unknownOutcome.accepted);
    CHECK(unknownOutcome.error == rplsec::ErrorCode::UnknownKey);

    CHECK(engine.registerKey(source, 5U, makeKey(0x99U), error));
    CHECK(engine.revokeKey(source, 5U, error));
    auto revokedFrame = makeDio(3U, 243U, 256U, 5U, 0x13U);
    revokedFrame.security.keyIndex = 5U;
    std::vector<std::uint8_t> revokedPacket;
    CHECK(rplsec::SecureRplCodec::seal(
        revokedFrame, makeKey(0x99U), source, revokedPacket, error));
    auto revokedOutcome = engine.receive(source, revokedPacket);
    CHECK(!revokedOutcome.accepted);
    CHECK(revokedOutcome.error == rplsec::ErrorCode::RevokedKey);
}

void testReplayWindowAndForgedCounter() {
    const auto key = makeKey(0x42U);
    const auto source = makeSource(0x61U);
    rplsec::RplSecurityEngine engine;
    engine.setDefaultPolicy(securePolicy());
    engine.setInstancePolicy(4U, securePolicy());
    rplsec::ErrorCode error = rplsec::ErrorCode::Ok;
    CHECK(engine.registerKey(source, 7U, key, error));

    auto first = makeDio(4U, 240U, 256U, 10U, 0x22U);
    std::vector<std::uint8_t> packet;
    CHECK(engine.seal(first, source, source, 7U, packet, error));
    CHECK(engine.receive(source, packet).accepted);
    CHECK(engine.highestAuthenticatedCounter(source, 7U) == 10U);

    auto replay = engine.receive(source, packet);
    CHECK(!replay.accepted);
    CHECK(replay.replayRejected);
    CHECK(replay.needsCcResync);
    CHECK(replay.error == rplsec::ErrorCode::ReplayDetected);
    CHECK(engine.highestAuthenticatedCounter(source, 7U) == 10U);

    auto forged = packet;
    forged[6] = 0x00U;
    forged[7] = 0x00U;
    forged[8] = 0x01U;
    forged[9] = 0x00U;
    auto forgedOutcome = engine.receive(source, forged);
    CHECK(!forgedOutcome.accepted);
    CHECK(forgedOutcome.error ==
          rplsec::ErrorCode::AuthenticationFailed);
    CHECK(engine.highestAuthenticatedCounter(source, 7U) == 10U);
    CHECK(engine.stats().replayDrops == 1U);
}

void testCcResynchronizationAndForgedReset() {
    const auto key = makeKey(0x55U);
    const auto sourceA = makeSource(0x01U);
    const auto sourceB = makeSource(0x02U);
    rplsec::SecurityPolicy policy = securePolicy();
    rplsec::RplSecurityEngine engineA;
    rplsec::RplSecurityEngine engineB;
    engineA.setDefaultPolicy(policy);
    engineA.setInstancePolicy(1U, policy);
    engineB.setDefaultPolicy(policy);
    engineB.setInstancePolicy(1U, policy);
    rplsec::ErrorCode error = rplsec::ErrorCode::Ok;
    CHECK(engineA.registerKey(sourceB, 9U, key, error));
    CHECK(engineB.registerKey(sourceA, 9U, key, error));

    auto dioBeforeRestart = makeDio(1U, 240U, 256U, 50U, 0x33U);
    dioBeforeRestart.security.keyIndex = 9U;
    std::vector<std::uint8_t> beforePacket;
    CHECK(engineB.seal(dioBeforeRestart, sourceB, sourceA, 9U,
                       beforePacket, error));
    CHECK(engineA.receive(sourceB, beforePacket).accepted);
    CHECK(engineA.highestAuthenticatedCounter(sourceB, 9U) == 50U);

    rplsec::CcNonce requestNonce{};
    std::vector<std::uint8_t> ccRequest;
    CHECK(engineA.makeCcRequest(
        sourceA, sourceB, 9U, rplsec::SecurityLevel::EncMac64, 51U,
        ccRequest, requestNonce, error));
    auto requestOutcome = engineB.receive(sourceA, ccRequest);
    CHECK(requestOutcome.accepted);
    CHECK(requestOutcome.ccRequestSeen);
    CHECK(requestOutcome.message.cc.nonce == requestNonce);

    rplsec::RplControlMessage forged;
    forged.code = rplsec::ControlCode::ConsistencyCheck;
    forged.security.level = rplsec::SecurityLevel::EncMac64;
    forged.security.kim = rplsec::KeyIdMode::GroupKeyIndex;
    forged.security.keyIndex = 9U;
    forged.security.counter = 5U;
    forged.cc.response = true;
    forged.cc.nonce = requestNonce;
    std::vector<std::uint8_t> forgedPacket;
    CHECK(rplsec::SecureRplCodec::seal(
        forged, makeKey(0xEEU), sourceB, forgedPacket, error));
    auto forgedOutcome = engineA.receive(sourceB, forgedPacket);
    CHECK(!forgedOutcome.accepted);
    CHECK(forgedOutcome.error ==
          rplsec::ErrorCode::AuthenticationFailed);
    CHECK(!forgedOutcome.ccReset);
    CHECK(engineA.highestAuthenticatedCounter(sourceB, 9U) == 50U);

    rplsec::CcNonce wrongNonce = requestNonce;
    wrongNonce[0] ^= 0xFFU;
    std::vector<std::uint8_t> wrongNoncePacket;
    CHECK(engineB.makeCcResponse(
        sourceB, sourceA, 9U, rplsec::SecurityLevel::EncMac64, 5U,
        wrongNonce, wrongNoncePacket, error));
    auto wrongNonceOutcome = engineA.receive(sourceB, wrongNoncePacket);
    CHECK(!wrongNonceOutcome.accepted);
    CHECK(wrongNonceOutcome.error ==
          rplsec::ErrorCode::CcNonceMismatch);
    CHECK(engineA.highestAuthenticatedCounter(sourceB, 9U) == 50U);

    rplsec::RplControlMessage requestFlag;
    requestFlag.code = rplsec::ControlCode::ConsistencyCheck;
    requestFlag.security.level = rplsec::SecurityLevel::EncMac64;
    requestFlag.security.kim = rplsec::KeyIdMode::GroupKeyIndex;
    requestFlag.security.keyIndex = 9U;
    requestFlag.security.counter = 100U;
    requestFlag.cc.response = false;
    requestFlag.cc.nonce = requestNonce;
    std::vector<std::uint8_t> requestFlagPacket;
    CHECK(engineB.seal(requestFlag, sourceB, sourceA, 9U,
                       requestFlagPacket, error));
    auto requestFlagOutcome = engineA.receive(sourceB, requestFlagPacket);
    CHECK(requestFlagOutcome.accepted);
    CHECK(!requestFlagOutcome.ccReset);
    CHECK(engineA.highestAuthenticatedCounter(sourceB, 9U) == 100U);

    std::vector<std::uint8_t> validResponse;
    CHECK(engineB.makeCcResponse(
        sourceB, sourceA, 9U, rplsec::SecurityLevel::EncMac64, 5U,
        requestNonce, validResponse, error));
    auto resetOutcome = engineA.receive(sourceB, validResponse);
    CHECK(resetOutcome.accepted);
    CHECK(resetOutcome.ccReset);
    CHECK(engineA.highestAuthenticatedCounter(sourceB, 9U) == 5U);

    auto afterRestart = makeDio(1U, 241U, 256U, 6U, 0x33U);
    afterRestart.security.keyIndex = 9U;
    std::vector<std::uint8_t> afterPacket;
    CHECK(engineB.seal(afterRestart, sourceB, sourceA, 9U,
                       afterPacket, error));
    auto afterOutcome = engineA.receive(sourceB, afterPacket);
    CHECK(afterOutcome.accepted);

    rplsec::CcNonce reverseNonce{};
    std::vector<std::uint8_t> reverseRequest;
    CHECK(engineB.makeCcRequest(
        sourceB, sourceA, 9U, rplsec::SecurityLevel::EncMac64, 52U,
        reverseRequest, reverseNonce, error));
    auto reverseRequestOutcome =
        engineA.receive(sourceB, reverseRequest);
    CHECK(reverseRequestOutcome.accepted);
    CHECK(reverseRequestOutcome.ccRequestSeen);
    std::vector<std::uint8_t> reverseResponse;
    CHECK(engineA.makeCcResponse(
        sourceA, sourceB, 9U, rplsec::SecurityLevel::EncMac64, 53U,
        reverseNonce, reverseResponse, error));
    auto reverseResetOutcome =
        engineB.receive(sourceA, reverseResponse);
    CHECK(reverseResetOutcome.accepted);
    CHECK(reverseResetOutcome.ccReset);
}

void testLollipopVersionRegression() {
    const auto key = makeKey(0x66U);
    const auto source = makeSource(0x77U);
    rplsec::RplSecurityEngine engine;
    engine.setDefaultPolicy(securePolicy());
    engine.setInstancePolicy(5U, securePolicy());
    rplsec::ErrorCode error = rplsec::ErrorCode::Ok;
    CHECK(engine.registerKey(source, 7U, key, error));

    const std::uint8_t versions[] = {240U, 241U, 255U, 0U, 10U};
    std::uint32_t counter = 1U;
    for (std::uint8_t version : versions) {
        auto dio = makeDio(5U, version, 256U, counter++, 0x44U);
        std::vector<std::uint8_t> packet;
        CHECK(engine.seal(dio, source, source, 7U, packet, error));
        CHECK(engine.receive(source, packet).accepted);
    }

    auto oldVersion = makeDio(5U, 5U, 256U, counter++, 0x44U);
    std::vector<std::uint8_t> oldPacket;
    CHECK(engine.seal(oldVersion, source, source, 7U, oldPacket, error));
    auto oldOutcome = engine.receive(source, oldPacket);
    CHECK(!oldOutcome.accepted);
    CHECK(oldOutcome.error == rplsec::ErrorCode::VersionRegression);

    auto startupRollback = makeDio(5U, 250U, 256U, counter++, 0x44U);
    std::vector<std::uint8_t> startupPacket;
    CHECK(engine.seal(startupRollback, source, source, 7U, startupPacket,
                      error));
    auto startupOutcome = engine.receive(source, startupPacket);
    CHECK(!startupOutcome.accepted);
    CHECK(startupOutcome.error == rplsec::ErrorCode::VersionRegression);
}

void testRankBlackholeBlocking() {
    const auto key = makeKey(0x88U);
    const auto source = makeSource(0x99U);
    rplsec::RplSecurityEngine engine;
    engine.setDefaultPolicy(securePolicy());
    engine.setInstancePolicy(6U, securePolicy());
    rplsec::ErrorCode error = rplsec::ErrorCode::Ok;
    CHECK(engine.registerKey(source, 7U, key, error));

    auto lowRank = makeDio(6U, 240U, 1U, 1U, 0xAAU);
    std::vector<std::uint8_t> lowPacket;
    CHECK(engine.seal(lowRank, source, source, 7U, lowPacket, error));
    auto lowOutcome = engine.receive(source, lowPacket);
    CHECK(!lowOutcome.accepted);
    CHECK(lowOutcome.error == rplsec::ErrorCode::InvalidRank);

    auto infiniteRank =
        makeDio(6U, 240U, rplsec::kInfiniteRank, 2U, 0xAAU);
    std::vector<std::uint8_t> infinitePacket;
    CHECK(engine.seal(infiniteRank, source, source, 7U, infinitePacket,
                      error));
    auto infiniteOutcome = engine.receive(source, infinitePacket);
    CHECK(!infiniteOutcome.accepted);
    CHECK(infiniteOutcome.error == rplsec::ErrorCode::InfiniteRank);

    auto validRank = makeDio(6U, 240U, 256U, 3U, 0xAAU);
    std::vector<std::uint8_t> validPacket;
    CHECK(engine.seal(validRank, source, source, 7U, validPacket, error));
    CHECK(engine.receive(source, validPacket).accepted);
}

void testMalformedOptionsAndTruncation() {
    std::vector<std::uint8_t> body(24U, 0U);
    body[0] = 1U;
    body[1] = 240U;
    body[2] = 0x01U;
    body[3] = 0x00U;
    body[4] = 0x80U;
    body.push_back(static_cast<std::uint8_t>(
        rplsec::OptionType::DodagConfiguration));
    body.push_back(30U);

    rplsec::RplControlMessage decoded;
    rplsec::RplControlMessage ignored;
    rplsec::ErrorCode error = rplsec::ErrorCode::Ok;
    CHECK(!rplsec::decodeControlBody(
        rplsec::ControlCode::SecureDio, body.data(), body.size(), decoded,
        error));
    CHECK(error == rplsec::ErrorCode::MalformedOption);

    auto valid = makeDio(7U, 240U, 256U, 1U, 0xBBU);
    const auto key = makeKey(0xCCU);
    const auto source = makeSource(0xDDU);
    std::vector<std::uint8_t> packet;
    CHECK(rplsec::SecureRplCodec::seal(valid, key, source, packet, error));
    CHECK(!rplsec::SecureRplCodec::open(
        packet.data(), packet.size() - 1U, key, source, ignored, error));
    CHECK(error == rplsec::ErrorCode::PacketTooShort ||
          error == rplsec::ErrorCode::AuthenticationFailed);

    std::vector<std::uint8_t> truncated(body.begin(), body.begin() + 24);
    CHECK(!rplsec::decodeControlBody(
        rplsec::ControlCode::SecureDio, truncated.data(),
        truncated.size(), decoded, error));
}

void testCounterExhaustionAndRekey() {
    const auto key = makeKey(0xE0U);
    const auto source = makeSource(0xF0U);
    rplsec::RplSecurityEngine engine;
    engine.setDefaultPolicy(securePolicy());
    engine.setInstancePolicy(8U, securePolicy());
    rplsec::ErrorCode error = rplsec::ErrorCode::Ok;
    CHECK(engine.registerKey(source, 7U, key, error));

    auto maxOutgoing = makeDio(8U, 240U, 256U, 0xFFFFFFFFU, 0x01U);
    std::vector<std::uint8_t> rejectedPacket;
    CHECK(!engine.seal(maxOutgoing, source, source, 7U, rejectedPacket,
                       error));
    CHECK(error == rplsec::ErrorCode::CounterExhausted);
    CHECK(engine.rekeyRequired(source, 7U));
    CHECK(engine.stats().rekeyEvents == 1U);

    CHECK(engine.rotateKey(source, 7U, makeKey(0xE1U), error));
    CHECK(!engine.rekeyRequired(source, 7U));

    auto maxIncoming = makeDio(8U, 240U, 256U, 0xFFFFFFFFU, 0x02U);
    std::vector<std::uint8_t> maxPacket;
    CHECK(rawSeal(maxIncoming, makeKey(0xE1U), source, maxPacket));
    auto maxOutcome = engine.receive(source, maxPacket);
    CHECK(!maxOutcome.accepted);
    CHECK(maxOutcome.error == rplsec::ErrorCode::CounterExhausted);
    CHECK(maxOutcome.rekeyRequired);
    CHECK(engine.rekeyRequired(source, 7U));
    CHECK(engine.stats().rekeyEvents == 2U);
}

void testLollipopComparisonEdges() {
    CHECK(rplsec::compareLollipop(241U, 240U) ==
          rplsec::LollipopOrder::Newer);
    CHECK(rplsec::compareLollipop(240U, 241U) ==
          rplsec::LollipopOrder::Older);
    CHECK(rplsec::compareLollipop(0U, 255U) ==
          rplsec::LollipopOrder::Newer);
    CHECK(rplsec::compareLollipop(255U, 0U) ==
          rplsec::LollipopOrder::Older);
    CHECK(rplsec::compareLollipop(10U, 120U) ==
          rplsec::LollipopOrder::Newer);
    CHECK(rplsec::compareLollipop(120U, 10U) ==
          rplsec::LollipopOrder::Older);
    CHECK(rplsec::compareLollipop(150U, 10U) ==
          rplsec::LollipopOrder::Invalid);
}

} // namespace

int main() {
    const TestCase tests[] = {
        {"AES-128 known vector", testAesKnownVector},
        {"AES-128-CCM known vector", testCcmKnownVectorAndConstantTimeCompare},
        {"Secure DIO round trip and tamper", testSecureDioRoundTripAndAuthentication},
        {"Secure DAO MAC and encryption", testSecureDaoMacAndEncryption},
        {"Downgrade and plaintext injection", testDowngradeAndPlaintextInjection},
        {"Replay window and forged counter", testReplayWindowAndForgedCounter},
        {"CC resynchronization and forged reset", testCcResynchronizationAndForgedReset},
        {"Lollipop version regression", testLollipopVersionRegression},
        {"Rank blackhole blocking", testRankBlackholeBlocking},
        {"Malformed options and truncation", testMalformedOptionsAndTruncation},
        {"Counter exhaustion and rekey", testCounterExhaustionAndRekey},
        {"Lollipop comparison edges", testLollipopComparisonEdges}};

    for (const TestCase& test : tests) {
        gCurrentTest = test.name;
        const int before = gFailures;
        test.function();
        std::cout << (gFailures == before ? "[PASS] " : "[FAIL] ")
                  << test.name << "\n";
    }

    std::cout << gChecks << " checks, " << gFailures << " failures\n";
    return gFailures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
