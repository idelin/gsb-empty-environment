#include "ble_smp/aes_cmac.hpp"
#include "ble_smp/smp.hpp"
#include "ble_smp/smp_crypto.hpp"

#include <array>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        ++g_checks;                                                                              \
        if (!(condition)) {                                                                      \
            ++g_failures;                                                                        \
            std::fprintf(stderr, "CHECK failed %s:%d: %s\n", __FILE__, __LINE__, #condition);    \
        }                                                                                        \
    } while (false)

#define CHECK_STATUS(expression, expected)                                                       \
    do {                                                                                         \
        const ble_smp::Status actualStatus = (expression);                                       \
        ++g_checks;                                                                              \
        if (actualStatus != (expected)) {                                                        \
            ++g_failures;                                                                        \
            std::fprintf(stderr, "STATUS failed %s:%d: %s got %s expected %s\n",               \
                         __FILE__, __LINE__, #expression, ble_smp::statusName(actualStatus),    \
                         ble_smp::statusName(expected));                                         \
        }                                                                                        \
    } while (false)

template <std::size_t Size>
ble_smp::Octets<Size> hexBytes(const char *text) {
    ble_smp::Octets<Size> result{};
    auto nibble = [](char value) -> std::uint8_t {
        if (value >= '0' && value <= '9') return static_cast<std::uint8_t>(value - '0');
        if (value >= 'a' && value <= 'f') return static_cast<std::uint8_t>(value - 'a' + 10);
        return static_cast<std::uint8_t>(value - 'A' + 10);
    };
    for (std::size_t index = 0; index < Size; ++index) {
        result[index] = static_cast<std::uint8_t>((nibble(text[index * 2]) << 4) |
                                                  nibble(text[index * 2 + 1]));
    }
    return result;
}

void setLittleEndianScalar(ble_smp::Bytes32 &scalar, std::uint64_t value) {
    scalar.fill(0);
    for (std::size_t index = 0; index < 8; ++index) {
        scalar[index] = static_cast<std::uint8_t>(value & 0xFFU);
        value >>= 8;
    }
}

struct CounterRng {
    std::uint64_t state;

    bool operator()(std::uint8_t *buffer, std::size_t length) {
        for (std::size_t index = 0; index < length; ++index) {
            state = state * 6364136223846793005ULL + 1442695040888963407ULL + index;
            buffer[index] = static_cast<std::uint8_t>(state >> 33);
        }
        return true;
    }
};

struct ScriptedRng {
    std::uint8_t scalarByte;
    ble_smp::Bytes16 randomValue;

    bool operator()(std::uint8_t *buffer, std::size_t length) const {
        if (length == 32) {
            std::memset(buffer, 0, length);
            buffer[0] = scalarByte;
            return true;
        }
        if (length == 16) {
            std::memcpy(buffer, randomValue.data(), length);
            return true;
        }
        return false;
    }
};

ble_smp::PairingFeatures legalFeatures() {
    ble_smp::PairingFeatures features{};
    features.ioCapability = static_cast<std::uint8_t>(ble_smp::IoCapability::DisplayYesNo);
    features.oobDataFlag = 0;
    features.authReq = ble_smp::AuthReqFlag::Bonding | ble_smp::AuthReqFlag::Mitm |
                       ble_smp::AuthReqFlag::SecureConnections;
    features.maxEncryptionKeySize = 16;
    features.initiatorKeyDistribution = 0x01;
    features.responderKeyDistribution = 0x01;
    return features;
}

ble_smp::DeviceAddress initiatorAddress() {
    ble_smp::DeviceAddress address{};
    address.address = hexBytes<6>("010203040506");
    address.type = 0x01;
    return address;
}

ble_smp::DeviceAddress responderAddress() {
    ble_smp::DeviceAddress address{};
    address.address = hexBytes<6>("102030405060");
    address.type = 0x00;
    return address;
}

const ble_smp::Bytes16 kRandomA = hexBytes<16>("00112233445566778899aabbccddeeff");
const ble_smp::Bytes16 kRandomB = hexBytes<16>("ffeeddccbbaa99887766554433221100");

struct FlowPackets {
    ble_smp::Packet request;
    ble_smp::Packet response;
    ble_smp::Packet publicKeyA;
    ble_smp::Packet publicKeyB;
    ble_smp::Packet confirmA;
    ble_smp::Packet confirmB;
    ble_smp::Packet randomA;
    ble_smp::Packet randomB;
    ble_smp::Packet dhCheckA;
    ble_smp::Packet dhCheckB;
};

bool setupThroughConfirms(ble_smp::NumericComparisonEngine &initiator,
                          ble_smp::NumericComparisonEngine &responder,
                          FlowPackets &packets) {
    if (initiator.createPairingRequest(packets.request) != ble_smp::Status::Ok) return false;
    if (responder.handlePairingRequest(packets.request, packets.response) !=
        ble_smp::Status::Ok) {
        return false;
    }
    if (initiator.handlePairingResponse(packets.response) != ble_smp::Status::Ok) {
        return false;
    }
    if (initiator.createPublicKeyPacket(packets.publicKeyA) != ble_smp::Status::Ok) {
        return false;
    }
    if (responder.createPublicKeyPacket(packets.publicKeyB) != ble_smp::Status::Ok) {
        return false;
    }
    if (initiator.handlePeerPublicKey(packets.publicKeyB) != ble_smp::Status::Ok) {
        return false;
    }
    if (responder.handlePeerPublicKey(packets.publicKeyA) != ble_smp::Status::Ok) {
        return false;
    }
    if (initiator.createPairingConfirm(packets.confirmA) != ble_smp::Status::Ok) {
        return false;
    }
    if (responder.createPairingConfirm(packets.confirmB) != ble_smp::Status::Ok) {
        return false;
    }
    if (initiator.handlePairingConfirm(packets.confirmB) != ble_smp::Status::Ok) {
        return false;
    }
    if (responder.handlePairingConfirm(packets.confirmA) != ble_smp::Status::Ok) {
        return false;
    }
    return true;
}

bool driveRandomExchange(ble_smp::NumericComparisonEngine &initiator,
                        ble_smp::NumericComparisonEngine &responder,
                        FlowPackets &packets) {
    if (initiator.createPairingRandom(packets.randomA) != ble_smp::Status::Ok) return false;
    if (responder.handlePairingRandom(packets.randomA) != ble_smp::Status::Ok) return false;
    if (responder.createPairingRandom(packets.randomB) != ble_smp::Status::Ok) return false;
    if (initiator.handlePairingRandom(packets.randomB) != ble_smp::Status::Ok) return false;
    return true;
}

void testAesAndCmacKnownAnswers() {
    ble_smp::Bytes16 aesKey = hexBytes<16>("000102030405060708090a0b0c0d0e0f");
    ble_smp::Bytes16 plaintext =
        hexBytes<16>("00112233445566778899aabbccddeeff");
    ble_smp::Bytes16 expectedCipher =
        hexBytes<16>("69c4e0d86a7b0430d8cdb78070b4c55a");
    ble_smp::Bytes16 cipher{};
    CHECK(ble_smp::aes128EncryptBlock(aesKey, plaintext, cipher));
    CHECK(cipher == expectedCipher);

    ble_smp::Bytes16 cmacKey = hexBytes<16>("2b7e151628aed2a6abf7158809cf4f3c");
    ble_smp::Bytes16 emptyMac{};
    CHECK(ble_smp::aesCmac(cmacKey, nullptr, 0, emptyMac));
    CHECK(emptyMac == hexBytes<16>("bb1d6929e95937287fa37d129b756746"));

    const ble_smp::Bytes16 oneBlockMessage =
        hexBytes<16>("6bc1bee22e409f96e93d7e117393172a");
    ble_smp::Bytes16 oneBlockMac{};
    CHECK(ble_smp::aesCmac(cmacKey, oneBlockMessage, oneBlockMac));
    CHECK(oneBlockMac == hexBytes<16>("070a16b46b4d4144f79bdd9dd04a287c"));

    const ble_smp::Bytes32 twoBlockMessage = hexBytes<32>(
        "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51");
    ble_smp::Bytes16 twoBlockMac{};
    CHECK(ble_smp::aesCmac(cmacKey, twoBlockMessage, twoBlockMac));
    CHECK(twoBlockMac == hexBytes<16>("ce0cbf1738f4df6428b1d93bf12081c9"));
}

void testP256ArithmeticAndEcdh() {
    const ble_smp::Bytes32 generatorXBigEndian =
        hexBytes<32>("6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296");
    const ble_smp::Bytes32 generatorYBigEndian =
        hexBytes<32>("4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5");
    const ble_smp::P256PublicKey generator{
        ble_smp::reversedBytes(generatorXBigEndian),
        ble_smp::reversedBytes(generatorYBigEndian)};
    CHECK_STATUS(ble_smp::P256::validatePublicKey(generator), ble_smp::Status::Ok);

    ble_smp::Bytes32 privateTwo{};
    setLittleEndianScalar(privateTwo, 2);
    ble_smp::Bytes32 privateThree{};
    setLittleEndianScalar(privateThree, 3);

    ble_smp::P256PublicKey publicTwo{};
    ble_smp::P256PublicKey publicThree{};
    CHECK_STATUS(ble_smp::P256::publicKeyFromPrivate(privateTwo, publicTwo),
                 ble_smp::Status::Ok);
    CHECK_STATUS(ble_smp::P256::publicKeyFromPrivate(privateThree, publicThree),
                 ble_smp::Status::Ok);
    CHECK_STATUS(ble_smp::P256::validatePublicKey(publicTwo), ble_smp::Status::Ok);
    CHECK_STATUS(ble_smp::P256::validatePublicKey(publicThree), ble_smp::Status::Ok);
    CHECK(!(publicTwo == publicThree));

    ble_smp::Bytes32 sharedFromTwo{};
    ble_smp::Bytes32 sharedFromThree{};
    CHECK_STATUS(ble_smp::P256::deriveSharedSecret(privateTwo, publicThree, sharedFromTwo),
                 ble_smp::Status::Ok);
    CHECK_STATUS(
        ble_smp::P256::deriveSharedSecret(privateThree, publicTwo, sharedFromThree),
        ble_smp::Status::Ok);
    CHECK(sharedFromTwo == sharedFromThree);
    CHECK(publicTwo.x ==
          hexBytes<32>("78996647fc480ba6351bf277e26989c0c31ab5040338528a7e4f038d187bf27c"));
    CHECK(publicTwo.y ==
          hexBytes<32>("d17378229db7049e2982e93ce6ad7dbadb30749fc69a3d2940d08edb10557707"));
    CHECK(publicThree.x ==
          hexBytes<32>("6cfde7c61b6641fb85a9adef21b7c6e665f14b1d95eff7c8440a33a6d1e4cb5e"));
    CHECK(publicThree.y ==
          hexBytes<32>("32507da227b1799a3db84f3836b02ad8eca2641ace064b377eff98490c643487"));
    CHECK(sharedFromTwo ==
          hexBytes<32>("a991223ce9aab0c6b415b2eb0d744c02e3dd97b82c24d3922c60a4762a171ab0"));
    bool sharedNonZero = false;
    for (std::uint8_t byte : sharedFromTwo) {
        sharedNonZero |= byte != 0;
    }
    CHECK(sharedNonZero);

    CounterRng rng{0x9e3779b97f4a7c15ULL};
    ble_smp::P256KeyPair randomKeyA{};
    ble_smp::P256KeyPair randomKeyB{};
    CHECK_STATUS(ble_smp::P256::generateKeyPair(
                     [&rng](std::uint8_t *buffer, std::size_t length) {
                         return rng(buffer, length);
                     },
                     randomKeyA),
                 ble_smp::Status::Ok);
    CHECK_STATUS(ble_smp::P256::generateKeyPair(
                     [&rng](std::uint8_t *buffer, std::size_t length) {
                         return rng(buffer, length);
                     },
                     randomKeyB),
                 ble_smp::Status::Ok);
    CHECK_STATUS(ble_smp::P256::validatePublicKey(randomKeyA.publicKey),
                 ble_smp::Status::Ok);
    CHECK_STATUS(ble_smp::P256::validatePublicKey(randomKeyB.publicKey),
                 ble_smp::Status::Ok);

    ble_smp::Bytes32 randomSharedA{};
    ble_smp::Bytes32 randomSharedB{};
    CHECK_STATUS(ble_smp::P256::deriveSharedSecret(randomKeyA.privateKey,
                                                  randomKeyB.publicKey, randomSharedA),
                 ble_smp::Status::Ok);
    CHECK_STATUS(ble_smp::P256::deriveSharedSecret(randomKeyB.privateKey,
                                                  randomKeyA.publicKey, randomSharedB),
                 ble_smp::Status::Ok);
    CHECK(randomSharedA == randomSharedB);
}

void testPacketCodecRoundTrips() {
    const ble_smp::PairingFeatures features = legalFeatures();
    ble_smp::Packet packet{};
    CHECK_STATUS(ble_smp::encodePairingFeaturesPacket(ble_smp::SmpOpcode::PairingRequest,
                                                     features, packet),
                 ble_smp::Status::Ok);
    CHECK(packet.length == 7);
    CHECK(packet.bytes[0] == 0x01);
    CHECK(packet.bytes[1] == 0x01);
    CHECK(packet.bytes[3] == 0x0D);
    CHECK(packet.bytes[6] == 0x01);

    ble_smp::PairingFeatures decoded{};
    CHECK_STATUS(ble_smp::decodePairingFeaturesPacket(
                     packet.bytes.data(), packet.length,
                     ble_smp::SmpOpcode::PairingRequest, decoded),
                 ble_smp::Status::Ok);
    CHECK(decoded.authReq == features.authReq);
    CHECK(decoded.ioCapability == features.ioCapability);

    ble_smp::Bytes16 random = kRandomA;
    ble_smp::Packet randomPacket{};
    ble_smp::encodeRandomPacket(random, randomPacket);
    CHECK(randomPacket.length == 17 && randomPacket.bytes[0] == 0x04);
    ble_smp::Bytes16 decodedRandom{};
    CHECK_STATUS(ble_smp::decodeRandomPacket(randomPacket.bytes.data(),
                                            randomPacket.length, decodedRandom),
                 ble_smp::Status::Ok);
    CHECK(decodedRandom == random);

    ble_smp::P256PublicKey key{hexBytes<32>("0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20"),
                              hexBytes<32>("2122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f40")};
    ble_smp::Packet keyPacket{};
    ble_smp::encodePublicKeyPacket(key, keyPacket);
    CHECK(keyPacket.length == 65 && keyPacket.bytes[0] == 0x0C);
    ble_smp::P256PublicKey decodedKey{};
    CHECK_STATUS(ble_smp::decodePublicKeyPacket(keyPacket.bytes.data(), keyPacket.length,
                                               decodedKey),
                 ble_smp::Status::Ok);
    CHECK(decodedKey == key);

    ble_smp::Packet failed{};
    CHECK_STATUS(ble_smp::encodePairingFailedPacket(
                     ble_smp::PairingFailureReason::DhKeyCheckFailed, failed),
                 ble_smp::Status::Ok);
    CHECK(failed.length == 2 && failed.bytes[0] == 0x05 && failed.bytes[1] == 0x0B);

    CHECK(ble_smp::decodeRandomPacket(packet.bytes.data(), packet.length, decodedRandom) ==
          ble_smp::Status::InvalidLength);
    randomPacket.bytes[0] = 0x03;
    CHECK(ble_smp::decodeRandomPacket(randomPacket.bytes.data(), randomPacket.length,
                                     decodedRandom) == ble_smp::Status::InvalidOpcode);
}

void testLegalNumericComparisonFlow() {
    ble_smp::NumericComparisonEngine initiator(
        ble_smp::Role::Initiator, legalFeatures(), initiatorAddress(),
        ScriptedRng{2, kRandomA}, responderAddress());
    ble_smp::NumericComparisonEngine responder(
        ble_smp::Role::Responder, legalFeatures(), responderAddress(),
        ScriptedRng{3, kRandomB}, initiatorAddress());

    FlowPackets packets{};
    CHECK(setupThroughConfirms(initiator, responder, packets));

    CHECK(initiator.state() == ble_smp::PairingState::PeerConfirmReceived);
    CHECK(responder.state() == ble_smp::PairingState::PeerConfirmReceived);

    CHECK(driveRandomExchange(initiator, responder, packets));
    CHECK(initiator.state() == ble_smp::PairingState::AwaitingNumericConfirmation);
    CHECK(responder.state() == ble_smp::PairingState::AwaitingNumericConfirmation);

    const std::uint32_t codeA = initiator.numericCode();
    const std::uint32_t codeB = responder.numericCode();
    CHECK(codeA == codeB);
    CHECK(codeA < 1000000U);
    const std::string codeText(initiator.numericCodeText().data());
    char expectedCodeText[7]{};
    std::snprintf(expectedCodeText, sizeof(expectedCodeText), "%06u", codeA);
    CHECK(codeText == std::string(expectedCodeText));
    CHECK(initiator.numericCodeText()[6] == '\0');

    CHECK_STATUS(initiator.confirmNumericComparison(true), ble_smp::Status::Ok);
    CHECK_STATUS(responder.confirmNumericComparison(true), ble_smp::Status::Ok);
    CHECK(initiator.state() == ble_smp::PairingState::NumericAccepted);
    CHECK(responder.state() == ble_smp::PairingState::NumericAccepted);

    CHECK_STATUS(initiator.createDhKeyCheckPacket(packets.dhCheckA), ble_smp::Status::Ok);
    CHECK_STATUS(responder.createDhKeyCheckPacket(packets.dhCheckB), ble_smp::Status::Ok);
    CHECK(packets.dhCheckA.bytes[0] == 0x0D);
    CHECK(packets.dhCheckB.bytes[0] == 0x0D);

    CHECK_STATUS(responder.handleDhKeyCheck(packets.dhCheckA), ble_smp::Status::Ok);
    CHECK_STATUS(initiator.handleDhKeyCheck(packets.dhCheckB), ble_smp::Status::Ok);
    CHECK(initiator.state() == ble_smp::PairingState::Completed);
    CHECK(responder.state() == ble_smp::PairingState::Completed);

    CHECK(initiator.macKeyWire() == responder.macKeyWire());
    CHECK(initiator.ltkWire() == responder.ltkWire());
    bool ltkNonZero = false;
    for (std::uint8_t byte : initiator.ltkWire()) ltkNonZero |= byte != 0;
    CHECK(ltkNonZero);

    CHECK(packets.request.bytes[0] == 0x01);
    CHECK(packets.response.bytes[0] == 0x02);
    CHECK(packets.publicKeyA.bytes[0] == 0x0C);
    CHECK(packets.publicKeyB.bytes[0] == 0x0C);
    CHECK(packets.confirmA.bytes[0] == 0x03);
    CHECK(packets.confirmB.bytes[0] == 0x03);
    CHECK(packets.randomA.bytes[0] == 0x04);
    CHECK(packets.randomB.bytes[0] == 0x04);

    CHECK_STATUS(initiator.handlePairingRandom(packets.randomB),
                 ble_smp::Status::RandomReplay);
    CHECK_STATUS(initiator.handlePairingResponse(packets.response),
                 ble_smp::Status::StateError);
    ble_smp::Packet duplicateResponse{};
    CHECK_STATUS(responder.handlePairingRequest(packets.request, duplicateResponse),
                 ble_smp::Status::StateError);
    CHECK(initiator.lockedParameters().initiatorFeatures.authReq == 0x0D);
    CHECK(responder.lockedParameters().responderFeatures.ioCapability == 0x01);
}

void testNumericConfirmationGateAndUserRejection() {
    ble_smp::NumericComparisonEngine initiator(
        ble_smp::Role::Initiator, legalFeatures(), initiatorAddress(),
        ScriptedRng{4, hexBytes<16>("11111111111111111111111111111111")},
        responderAddress());
    ble_smp::NumericComparisonEngine responder(
        ble_smp::Role::Responder, legalFeatures(), responderAddress(),
        ScriptedRng{5, hexBytes<16>("22222222222222222222222222222222")},
        initiatorAddress());
    FlowPackets packets{};
    CHECK(setupThroughConfirms(initiator, responder, packets));
    CHECK(driveRandomExchange(initiator, responder, packets));
    CHECK(initiator.numericCode() == responder.numericCode());

    ble_smp::Packet earlyCheck{};
    CHECK_STATUS(initiator.createDhKeyCheckPacket(earlyCheck),
                 ble_smp::Status::NumericConfirmationRequired);
    CHECK(initiator.lastError() == ble_smp::Status::NumericConfirmationRequired);

    CHECK_STATUS(responder.confirmNumericComparison(false), ble_smp::Status::UserRejected);
    CHECK(responder.state() == ble_smp::PairingState::Failed);
    CHECK(responder.failureReason() ==
          ble_smp::PairingFailureReason::NumericComparisonFailed);
    ble_smp::Packet failurePacket{};
    CHECK_STATUS(responder.createPairingFailedPacket(
                     ble_smp::PairingFailureReason::NumericComparisonFailed,
                     failurePacket),
                 ble_smp::Status::Ok);
    CHECK(failurePacket.bytes[0] == 0x05 && failurePacket.bytes[1] == 0x0C);
}

void testInvalidCurveCoordinatesAreRejectedBeforeEcdh() {
    auto makeLockedInitiator = []() {
        auto engine = std::make_unique<ble_smp::NumericComparisonEngine>(
            ble_smp::Role::Initiator, legalFeatures(), initiatorAddress(),
            CounterRng{0x123456789abcdef0ULL}, responderAddress());
        ble_smp::Packet request{};
        CHECK_STATUS(engine->createPairingRequest(request), ble_smp::Status::Ok);
        ble_smp::Packet response{};
        CHECK_STATUS(ble_smp::encodePairingFeaturesPacket(
                         ble_smp::SmpOpcode::PairingResponse, legalFeatures(), response),
                     ble_smp::Status::Ok);
        CHECK_STATUS(engine->handlePairingResponse(response), ble_smp::Status::Ok);
        ble_smp::Packet localKey{};
        CHECK_STATUS(engine->createPublicKeyPacket(localKey), ble_smp::Status::Ok);
        return engine;
    };

    const ble_smp::Bytes32 generatorXBigEndian =
        hexBytes<32>("6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296");
    const ble_smp::Bytes32 generatorYBigEndian =
        hexBytes<32>("4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5");
    ble_smp::P256PublicKey validGenerator{
        ble_smp::reversedBytes(generatorXBigEndian),
        ble_smp::reversedBytes(generatorYBigEndian)};

    ble_smp::P256PublicKey tampered = validGenerator;
    tampered.y[0] ^= 0x01U;
    ble_smp::Packet tamperedPacket{};
    CHECK_STATUS(ble_smp::encodePublicKeyPacket(tampered, tamperedPacket),
                 ble_smp::Status::Ok);
    auto engine = makeLockedInitiator();
    CHECK_STATUS(engine->handlePeerPublicKey(tamperedPacket),
                 ble_smp::Status::CurveInvalid);
    CHECK(engine->state() == ble_smp::PairingState::Failed);
    CHECK(engine->peerPublicKey() == ble_smp::P256PublicKey{});

    ble_smp::P256PublicKey infinity{};
    ble_smp::Packet infinityPacket{};
    CHECK_STATUS(ble_smp::encodePublicKeyPacket(infinity, infinityPacket),
                 ble_smp::Status::Ok);
    engine = makeLockedInitiator();
    CHECK_STATUS(engine->handlePeerPublicKey(infinityPacket),
                 ble_smp::Status::PointAtInfinity);

    ble_smp::P256PublicKey outOfRange{
        hexBytes<32>("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"),
        hexBytes<32>("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff")};
    ble_smp::Packet outOfRangePacket{};
    CHECK_STATUS(ble_smp::encodePublicKeyPacket(outOfRange, outOfRangePacket),
                 ble_smp::Status::Ok);
    engine = makeLockedInitiator();
    CHECK_STATUS(engine->handlePeerPublicKey(outOfRangePacket),
                 ble_smp::Status::CurveInvalid);

    CHECK_STATUS(ble_smp::PairingArbitration::validatePeerPublicKey(tampered,
                                                                   validGenerator),
                 ble_smp::Status::CurveInvalid);
}

void testPublicKeyReflectionIsBlocked() {
    ble_smp::NumericComparisonEngine initiator(
        ble_smp::Role::Initiator, legalFeatures(), initiatorAddress(),
        CounterRng{0xabcdef1234567890ULL}, responderAddress());
    ble_smp::Packet request{};
    CHECK_STATUS(initiator.createPairingRequest(request), ble_smp::Status::Ok);
    ble_smp::Packet response{};
    CHECK_STATUS(ble_smp::encodePairingFeaturesPacket(ble_smp::SmpOpcode::PairingResponse,
                                                     legalFeatures(), response),
                 ble_smp::Status::Ok);
    CHECK_STATUS(initiator.handlePairingResponse(response), ble_smp::Status::Ok);
    ble_smp::Packet localPublicKeyPacket{};
    CHECK_STATUS(initiator.createPublicKeyPacket(localPublicKeyPacket),
                 ble_smp::Status::Ok);

    ble_smp::Packet reflectedPacket{};
    CHECK_STATUS(ble_smp::encodePublicKeyPacket(initiator.localPublicKey(),
                                                 reflectedPacket),
                 ble_smp::Status::Ok);
    CHECK_STATUS(initiator.handlePeerPublicKey(reflectedPacket),
                 ble_smp::Status::PublicKeyReflection);
    CHECK(initiator.lastError() == ble_smp::Status::PublicKeyReflection);

    CHECK_STATUS(ble_smp::PairingArbitration::validatePeerPublicKey(
                     initiator.localPublicKey(), initiator.localPublicKey()),
                 ble_smp::Status::PublicKeyReflection);
}

void testRandomReflectionIsBlocked() {
    ble_smp::NumericComparisonEngine initiator(
        ble_smp::Role::Initiator, legalFeatures(), initiatorAddress(),
        ScriptedRng{2, kRandomA}, responderAddress());
    ble_smp::NumericComparisonEngine responder(
        ble_smp::Role::Responder, legalFeatures(), responderAddress(),
        ScriptedRng{3, kRandomB}, initiatorAddress());
    FlowPackets packets{};
    CHECK(setupThroughConfirms(initiator, responder, packets));

    ble_smp::Packet reflectedRandom{};
    CHECK_STATUS(ble_smp::encodeRandomPacket(kRandomA, reflectedRandom),
                 ble_smp::Status::Ok);
    CHECK_STATUS(initiator.handlePairingRandom(reflectedRandom),
                 ble_smp::Status::RandomEqual);

    CHECK_STATUS(ble_smp::PairingArbitration::validateRandomsDistinct(kRandomA, kRandomA),
                 ble_smp::Status::RandomEqual);
    CHECK_STATUS(ble_smp::PairingArbitration::validateRandomsDistinct(kRandomA, kRandomB),
                 ble_smp::Status::Ok);
}

void testMitmAndLegacyDowngradeAreRejected() {
    ble_smp::PairingFeatures legacyRequest = legalFeatures();
    legacyRequest.authReq = ble_smp::AuthReqFlag::Bonding | ble_smp::AuthReqFlag::Mitm;
    legacyRequest.authReq &= ~ble_smp::AuthReqFlag::SecureConnections;

    ble_smp::NumericComparisonEngine responder(
        ble_smp::Role::Responder, legalFeatures(), responderAddress(),
        CounterRng{1}, initiatorAddress());
    ble_smp::Packet legacyPacket{};
    CHECK_STATUS(ble_smp::encodePairingFeaturesPacket(ble_smp::SmpOpcode::PairingRequest,
                                                     legacyRequest, legacyPacket),
                 ble_smp::Status::Ok);
    ble_smp::Packet response{};
    CHECK_STATUS(responder.handlePairingRequest(legacyPacket, response),
                 ble_smp::Status::DowngradeDetected);
    CHECK(responder.state() == ble_smp::PairingState::Failed);
    CHECK(responder.failureReason() ==
          ble_smp::PairingFailureReason::AuthenticationRequirements);
    CHECK(response.length == 0);

    ble_smp::PairingFeatures missingMitmResponse = legalFeatures();
    missingMitmResponse.authReq =
        ble_smp::AuthReqFlag::Bonding | ble_smp::AuthReqFlag::SecureConnections;
    ble_smp::NumericComparisonEngine initiator(
        ble_smp::Role::Initiator, legalFeatures(), initiatorAddress(),
        CounterRng{2}, responderAddress());
    ble_smp::Packet request{};
    CHECK_STATUS(initiator.createPairingRequest(request), ble_smp::Status::Ok);
    ble_smp::Packet downgradeResponse{};
    CHECK_STATUS(ble_smp::encodePairingFeaturesPacket(ble_smp::SmpOpcode::PairingResponse,
                                                     missingMitmResponse,
                                                     downgradeResponse),
                 ble_smp::Status::Ok);
    CHECK_STATUS(initiator.handlePairingResponse(downgradeResponse),
                 ble_smp::Status::DowngradeDetected);

    ble_smp::PairingFeatures noIoInputOutput = legalFeatures();
    noIoInputOutput.ioCapability =
        static_cast<std::uint8_t>(ble_smp::IoCapability::NoInputNoOutput);
    CHECK_STATUS(ble_smp::PairingArbitration::lockNumericComparisonParameters(
                     legalFeatures(), noIoInputOutput),
                 ble_smp::Status::AssociationModelUnavailable);
    CHECK(!ble_smp::PairingArbitration::numericComparisonCapable(
        static_cast<std::uint8_t>(ble_smp::IoCapability::DisplayYesNo),
        static_cast<std::uint8_t>(ble_smp::IoCapability::NoInputNoOutput)));

    ble_smp::PairingFeatures legacyBoth{};
    legacyBoth.ioCapability =
        static_cast<std::uint8_t>(ble_smp::IoCapability::KeyboardDisplay);
    legacyBoth.authReq = 0x00;
    CHECK_STATUS(ble_smp::PairingArbitration::lockNumericComparisonParameters(
                     legacyBoth, legacyBoth),
                 ble_smp::Status::DowngradeDetected);
}

void testCryptoFunctionsAreDeterministicAndMutual() {
    const ble_smp::Bytes32 u = hexBytes<32>(
        "e69d350e480103ccdbfdf4ac1191f4efb9a5f9e9a7832c5e0000000000000000");
    const ble_smp::Bytes32 v = hexBytes<32>(
        "0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20");
    const ble_smp::Bytes16 x = kRandomA;
    const ble_smp::Bytes16 y = kRandomB;

    ble_smp::Bytes16 first{};
    ble_smp::Bytes16 second{};
    CHECK(ble_smp::smp_crypto::f4(u, v, x, 0, first));
    CHECK(ble_smp::smp_crypto::f4(u, v, x, 0, second));
    CHECK(first == second);
    CHECK(first != ble_smp::Bytes16{});

    const std::uint32_t g1 = ble_smp::smp_crypto::g2(u, v, x, y);
    const std::uint32_t g2 = ble_smp::smp_crypto::g2(u, v, x, y);
    CHECK(g1 == g2);
    CHECK(ble_smp::smp_crypto::numericComparisonCode(u, v, x, y) == g1 % 1000000U);

    ble_smp::smp_crypto::F5Keys keys1{};
    ble_smp::smp_crypto::F5Keys keys2{};
    const ble_smp::AddressParameter a1 = initiatorAddress().toAddressParameter();
    const ble_smp::AddressParameter a2 = responderAddress().toAddressParameter();
    const ble_smp::Bytes32 dh = hexBytes<32>(
        "3793c3e5b84a3dd2400a6b1ddd7860d73bd8c7ebdb41bb6120771083bcf9d948");
    CHECK(ble_smp::smp_crypto::f5(dh, x, y, a1, a2, keys1));
    CHECK(ble_smp::smp_crypto::f5(dh, x, y, a1, a2, keys2));
    CHECK(keys1.macKey == keys2.macKey);
    CHECK(keys1.ltk == keys2.ltk);

    const ble_smp::IoCapabilitiesOctets io{0x01, 0x00, 0x0D};
    const ble_smp::Bytes16 zeroR{};
    ble_smp::Bytes16 check1{};
    ble_smp::Bytes16 check2{};
    CHECK(ble_smp::smp_crypto::f6(keys1.macKey, x, y, zeroR, io, a1, a2, check1));
    CHECK(ble_smp::smp_crypto::f6(keys1.macKey, x, y, zeroR, io, a1, a2, check2));
    CHECK(check1 == check2);

    const ble_smp::Bytes32 specPkA = hexBytes<32>(
        "78996647fc480ba6351bf277e26989c0c31ab5040338528a7e4f038d187bf27c");
    const ble_smp::Bytes32 specPkB = hexBytes<32>(
        "6cfde7c61b6641fb85a9adef21b7c6e665f14b1d95eff7c8440a33a6d1e4cb5e");
    const ble_smp::Bytes32 specDh = hexBytes<32>(
        "a991223ce9aab0c6b415b2eb0d744c02e3dd97b82c24d3922c60a4762a171ab0");
    const ble_smp::AddressParameter specA1 = hexBytes<7>("01020304050601");
    const ble_smp::AddressParameter specA2 = hexBytes<7>("10203040506000");
    const ble_smp::IoCapabilitiesOctets specIo = {0x01U, 0x00U, 0x0DU};

    ble_smp::Bytes16 specCA{};
    ble_smp::Bytes16 specCB{};
    CHECK(ble_smp::smp_crypto::f4(specPkA, specPkB, kRandomA, 0, specCA));
    CHECK(ble_smp::smp_crypto::f4(specPkB, specPkA, kRandomB, 0, specCB));
    CHECK(specCA == hexBytes<16>("5d9e1243ec110c4f98e2ff554a4fe90b"));
    CHECK(specCB == hexBytes<16>("809a476ebba3e8d725b5f95d5933627d"));
    CHECK(ble_smp::smp_crypto::numericComparisonCode(specPkA, specPkB, kRandomA, kRandomB) ==
          439843U);

    ble_smp::smp_crypto::F5Keys specKeys{};
    CHECK(ble_smp::smp_crypto::f5(specDh, kRandomA, kRandomB, specA1, specA2, specKeys));
    CHECK(specKeys.macKey == hexBytes<16>("f316b2304b0d94e88628fab8dbdc9bd3"));
    CHECK(specKeys.ltk == hexBytes<16>("f15bda2bc91e165d31e96b993187298c"));

    ble_smp::Bytes16 specEA{};
    ble_smp::Bytes16 specEB{};
    CHECK(ble_smp::smp_crypto::f6(specKeys.macKey, kRandomA, kRandomB, zeroR, specIo,
                                 specA1, specA2, specEA));
    CHECK(ble_smp::smp_crypto::f6(specKeys.macKey, kRandomB, kRandomA, zeroR, specIo,
                                 specA2, specA1, specEB));
    CHECK(specEA == hexBytes<16>("732c4477d9fe419719e8fe7f759ff9f6"));
    CHECK(specEB == hexBytes<16>("a96ebb481cb853040e10ecc4a9a4cdbe"));
}

} // namespace

int main() {
    testAesAndCmacKnownAnswers();
    testP256ArithmeticAndEcdh();
    testPacketCodecRoundTrips();
    testLegalNumericComparisonFlow();
    testNumericConfirmationGateAndUserRejection();
    testInvalidCurveCoordinatesAreRejectedBeforeEcdh();
    testPublicKeyReflectionIsBlocked();
    testRandomReflectionIsBlocked();
    testMitmAndLegacyDowngradeAreRejected();
    testCryptoFunctionsAreDeterministicAndMutual();

    std::printf("\nSMP tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
