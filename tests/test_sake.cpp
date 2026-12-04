#include "sake/eap_sake.hpp"

#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

sake::Bytes hex(const std::string& text) {
    std::string compact;
    for (char character : text) {
        if (character != ' ' && character != '\n' && character != '\t') {
            compact.push_back(character);
        }
    }
    if (compact.size() % 2U != 0) {
        throw std::invalid_argument("odd hex string");
    }
    sake::Bytes result;
    result.reserve(compact.size() / 2U);
    for (std::size_t index = 0; index < compact.size(); index += 2U) {
        result.push_back(static_cast<std::uint8_t>(
            std::stoul(compact.substr(index, 2), nullptr, 16)));
    }
    return result;
}

std::string toHex(const sake::Bytes& bytes) {
    std::ostringstream stream;
    stream << std::hex << std::setfill('0');
    for (std::uint8_t byte : bytes) {
        stream << std::setw(2) << static_cast<unsigned int>(byte);
    }
    return stream.str();
}

sake::Bytes cat(std::initializer_list<sake::Bytes> parts) {
    sake::Bytes result;
    for (const auto& part : parts) {
        result.insert(result.end(), part.begin(), part.end());
    }
    return result;
}

sake::Credentials credentials() {
    sake::Credentials value;
    value.rootSecretA = hex("000102030405060708090a0b0c0d0e0f");
    value.rootSecretB = hex("101112131415161718191a1b1c1d1e1f");
    value.peerId = sake::Bytes{'p', 'e', 'e', 'r', '@', 'e', 'x', 'a', 'm', 'p', 'l', 'e'};
    value.serverId = sake::Bytes{'s', 'e', 'r', 'v', 'e', 'r', '.', 'e', 'x', 'a', 'm', 'p', 'l', 'e'};
    value.permanentPeerId = value.peerId;
    return value;
}

struct Handshake {
    sake::SakeServer server;
    sake::SakePeer peer;
    sake::StepResult challenge;
    sake::StepResult challengeResponse;
    sake::StepResult confirm;
    sake::StepResult confirmResponse;
    sake::StepResult successAtServer;
    sake::StepResult successAtPeer;
};

Handshake runHandshake(std::shared_ptr<sake::TemporaryIdentityStore> store = {},
                       sake::Bytes* issuedTempId = nullptr) {
    Handshake flow{sake::SakeServer(credentials(), {}, std::move(store)),
                   sake::SakePeer(credentials())};
    flow.challenge = flow.server.beginChallenge(
        hex("00112233445566778899aabbccddeeff"), 42);
    flow.challengeResponse = flow.peer.process(flow.challenge.outgoing);
    flow.confirm = flow.server.process(flow.challengeResponse.outgoing);
    flow.confirmResponse = flow.peer.process(flow.confirm.outgoing);
    flow.successAtServer = flow.server.process(flow.confirmResponse.outgoing);
    flow.successAtPeer = flow.peer.process(flow.successAtServer.outgoing);
    if (issuedTempId != nullptr) {
        *issuedTempId = flow.server.lastIssuedTemporaryId();
    }
    return flow;
}

void testHashAndHmacVectors() {
    check(toHex(sake::sha256(sake::Bytes{'a', 'b', 'c'})) ==
              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
          "SHA-256 FIPS vector");
    check(toHex(sake::sha1(sake::Bytes{'a', 'b', 'c'})) ==
              "a9993e364706816aba3e25717850c26c9cd0d89d",
          "SHA-1 FIPS vector");

    sake::Bytes key(20, 0x0b);
    check(toHex(sake::hmacSha256(key,
                                 sake::Bytes{'H', 'i', ' ', 'T', 'h', 'e', 'r', 'e'})) ==
              "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7",
          "HMAC-SHA-256 RFC 4231 vector");
    check(toHex(sake::hmacSha1(key,
                               sake::Bytes{'H', 'i', ' ', 'T', 'h', 'e', 'r', 'e'})) ==
              "b617318655057264e28bc0b6fb378c8ef146be00",
          "HMAC-SHA-1 RFC 2202 vector");
}

void testAesVectors() {
    const sake::Bytes key = hex("000102030405060708090a0b0c0d0e0f");
    const sake::Bytes iv = sake::Bytes(16, 0);
    const sake::Bytes plaintext = hex("00112233445566778899aabbccddeeff");
    const sake::Bytes expected = hex("69c4e0d86a7b0430d8cdb78070b4c55a");
    check(sake::aes128CbcEncrypt(key, iv, plaintext) == expected,
          "AES-128 block encryption vector via CBC");
    check(sake::aes128CbcDecrypt(key, iv, expected) == plaintext,
          "AES-128 block decryption vector via CBC");

    const sake::Bytes cbcKey = hex("2b7e151628aed2a6abf7158809cf4f3c");
    const sake::Bytes cbcIv = hex("000102030405060708090a0b0c0d0e0f");
    const sake::Bytes cbcPlain =
        hex("6bc1bee22e409f96e93d7e117393172a"
            "ae2d8a571e03ac9c9eb76fac45af8e51"
            "30c81c46a35ce411e5fbc1191a0a52ef"
            "f69f2445df4f9b17ad2b417be66c3710");
    const sake::Bytes cbcCipher =
        hex("7649abac8119b246cee98e9b12e9197d"
            "5086cb9b507219ee95db113a917678b2"
            "73bed6b8e3c1743b7116e69e22229516"
            "3ff1caa1681fac09120eca307586e1a7");
    check(sake::aes128CbcEncrypt(cbcKey, cbcIv, cbcPlain) == cbcCipher,
          "AES-128-CBC NIST SP 800-38A vector");
    check(sake::aes128CbcDecrypt(cbcKey, cbcIv, cbcCipher) == cbcPlain,
          "AES-128-CBC decryption NIST SP 800-38A vector");
}

void testKeyDerivationAndSealing() {
    const sake::Bytes rootA = hex("000102030405060708090a0b0c0d0e0f");
    const sake::Bytes rootB = hex("101112131415161718191a1b1c1d1e1f");
    const sake::Bytes randS = hex("00112233445566778899aabbccddeeff");
    const sake::Bytes randP = hex("ffeeddccbbaa99887766554433221100");

    const auto shaKeys = sake::deriveSakeKeys(rootA, rootB, randS, randP);
    const auto shaKeysAgain = sake::deriveSakeKeys(rootA, rootB, randS, randP);
    check(shaKeys.tekAuth.size() == 16 && shaKeys.tekCipher.size() == 16,
          "TEK split sizes");
    check(shaKeys.msk.size() == 64 && shaKeys.emsk.size() == 64,
          "MSK/EMSK sizes");
    check(shaKeys.tekAuth != shaKeys.tekCipher &&
              shaKeys.msk != shaKeys.emsk &&
              shaKeys.msk != shaKeys.emsk,
          "derived keys are distinct");
    check(shaKeys.tekAuth == shaKeysAgain.tekAuth &&
              shaKeys.msk == shaKeysAgain.msk &&
              shaKeys.emsk == shaKeysAgain.emsk,
          "key derivation is deterministic");

    const auto rfcKeys = sake::deriveSakeKeys(
        rootA, rootB, randS, randP, sake::HashAlgorithm::RfcSha1);
    check(rfcKeys.msk.size() == 64 && rfcKeys.emsk.size() == 64,
          "RFC SHA-1 compatibility KDF sizes");
    check(rfcKeys.tekAuth != shaKeys.tekAuth,
          "KDF hash mode changes key material");

    const sake::Bytes iv = hex("0f0e0d0c0b0a09080706050403020100");
    const auto sealed = sake::sealAttributes(
        shaKeys,
        {sake::Attribute{static_cast<std::uint8_t>(
                             sake::AttributeType::NextTemporaryId),
                         sake::Bytes{'t', 'm', 'p', '-', '1'}},
         sake::Attribute{static_cast<std::uint8_t>(
                             sake::AttributeType::MskLifetime),
                         hex("0000003c")}},
        iv, sake::HashAlgorithm::Sha256);
    auto opened = sake::openAttributes(shaKeys, sealed.iv, sealed.ciphertext,
                                       sake::HashAlgorithm::Sha256);
    check(opened.ok, "sealed attributes can be opened");
    check(opened.attributes.size() >= 2,
          "opened attributes preserve identity and lifetime");
    check(opened.attributes.front().value ==
              sake::Bytes{'t', 'm', 'p', '-', '1'},
          "opened temporary identity matches");
}

void testPacketParsingAndMalformedAttributes() {
    sake::SakePacket identity;
    identity.code = sake::EapCode::Request;
    identity.identifier = 7;
    identity.sessionId = 22;
    identity.subtype = sake::SakeSubtype::Identity;
    identity.attributes.push_back(
        {static_cast<std::uint8_t>(sake::AttributeType::AnyIdReq), {0, 0}});
    identity.attributes.push_back(
        {static_cast<std::uint8_t>(sake::AttributeType::ServerId),
         sake::Bytes{'s', 'e', 'r', 'v', 'e', 'r'}});
    auto parsedIdentity = sake::SakePacket::parse(identity.serialize());
    check(parsedIdentity.ok && parsedIdentity.packet.subtype ==
                                   sake::SakeSubtype::Identity &&
              parsedIdentity.packet.sessionId == 22,
          "SAKE/Identity header parse");

    sake::SakePacket reject;
    reject.code = sake::EapCode::Response;
    reject.identifier = 8;
    reject.sessionId = 22;
    reject.subtype = sake::SakeSubtype::AuthReject;
    auto parsedReject = sake::SakePacket::parse(reject.serialize());
    check(parsedReject.ok && parsedReject.packet.subtype ==
                                 sake::SakeSubtype::AuthReject,
          "SAKE/Auth-Reject header parse");

    sake::SakePacket duplicate;
    duplicate.code = sake::EapCode::Response;
    duplicate.subtype = sake::SakeSubtype::Challenge;
    duplicate.attributes.push_back(
        {static_cast<std::uint8_t>(sake::AttributeType::RandP),
         sake::Bytes(16, 1)});
    duplicate.attributes.push_back(
        {static_cast<std::uint8_t>(sake::AttributeType::RandP),
         sake::Bytes(16, 2)});
    auto duplicateParsed = sake::SakePacket::parse(duplicate.serialize());
    check(!duplicateParsed.ok &&
              duplicateParsed.error.find("duplicate") != std::string::npos,
          "duplicate mandatory attribute is rejected");

    sake::SakePacket unknown;
    unknown.code = sake::EapCode::Response;
    unknown.subtype = sake::SakeSubtype::Challenge;
    unknown.attributes.push_back({99, sake::Bytes{1, 2, 3}});
    auto unknownParsed = sake::SakePacket::parse(unknown.serialize());
    check(!unknownParsed.ok,
          "unknown non-skippable attribute is rejected");

    sake::SakePacket skippable;
    skippable.code = sake::EapCode::Response;
    skippable.subtype = sake::SakeSubtype::Challenge;
    skippable.attributes.push_back(
        {static_cast<std::uint8_t>(sake::AttributeType::RandP),
         sake::Bytes(16, 3)});
    skippable.attributes.push_back(
        {static_cast<std::uint8_t>(sake::AttributeType::MicP),
         sake::Bytes(16, 4)});
    skippable.attributes.push_back({200, sake::Bytes{9, 8, 7}});
    auto skippableParsed = sake::SakePacket::parse(skippable.serialize());
    check(skippableParsed.ok,
          "unknown skippable attribute is ignored");

    sake::Bytes truncated = identity.serialize();
    truncated.pop_back();
    auto truncatedParsed = sake::SakePacket::parse(truncated);
    check(!truncatedParsed.ok, "truncated EAP-SAKE packet is rejected");
}

void testFullMutualHandshake() {
    sake::Bytes issued;
    auto flow = runHandshake({}, &issued);
    check(flow.challenge.status == sake::Status::Continue &&
              flow.challengeResponse.status == sake::Status::Continue &&
              flow.confirm.status == sake::Status::Continue &&
              flow.confirmResponse.status == sake::Status::Continue &&
              flow.successAtServer.status == sake::Status::Success &&
              flow.successAtPeer.status == sake::Status::Success,
          "complete bidirectional EAP-SAKE handshake");
    check(flow.server.phase() == sake::Phase::Authenticated &&
              flow.peer.phase() == sake::Phase::Authenticated,
          "both endpoints authenticate");
    check(flow.server.sessionId() == 42 && flow.peer.sessionId() == 42,
          "session ID lockstep");
    check(flow.server.keys().tekAuth == flow.peer.keys().tekAuth &&
              flow.server.keys().tekCipher == flow.peer.keys().tekCipher &&
              flow.server.keys().msk == flow.peer.keys().msk &&
              flow.server.keys().emsk == flow.peer.keys().emsk,
          "peer and server derive identical keys");
    check(!issued.empty() && flow.peer.temporaryIdentity() == issued,
          "peer receives the encrypted temporary identity");

    auto challenge = sake::SakePacket::parse(flow.challenge.outgoing);
    auto confirm = sake::SakePacket::parse(flow.confirm.outgoing);
    check(challenge.ok && challenge.packet.count(
              static_cast<std::uint8_t>(sake::AttributeType::RandS)) == 1U,
          "server Challenge contains AT_RAND_S");
    check(confirm.ok && confirm.packet.find(
              static_cast<std::uint8_t>(sake::AttributeType::EncryptedData)) !=
              nullptr &&
              confirm.packet.find(
                  static_cast<std::uint8_t>(sake::AttributeType::Iv)) != nullptr &&
              confirm.packet.find(
                  static_cast<std::uint8_t>(sake::AttributeType::SpiS)) != nullptr,
          "Confirm wraps AT_NEXT_TMPID in AES-CBC attributes");
}

void testMicTampering() {
    sake::SakeServer server(credentials());
    sake::SakePeer peer(credentials());
    auto challenge = server.beginChallenge(
        hex("00112233445566778899aabbccddeeff"), 51);
    auto response = peer.process(challenge.outgoing);
    check(response.status == sake::Status::Continue,
          "honest challenge response before tamper");

    auto parsed = sake::SakePacket::parse(response.outgoing);
    check(parsed.ok, "challenge response parse before tamper");
    parsed.packet.find(static_cast<std::uint8_t>(sake::AttributeType::MicP))
        ->value[0] ^= 0x80;
    auto tampered = parsed.packet.serialize();
    auto rejected = server.process(tampered);
    check(rejected.status == sake::Status::Failure &&
              rejected.error.find("MIC_P") != std::string::npos &&
              rejected.outgoing.empty(),
          "tampered MIC_P is rejected without Confirm output");
    check(server.keys().tekAuth.empty() && server.keys().msk.empty(),
          "failed MIC verification does not retain session keys");
    check(server.phase() == sake::Phase::Failed,
          "server fails closed after MIC tampering");
}

void testConfirmTamperingAndPaddingIntegrity() {
    sake::SakeServer server(credentials());
    sake::SakePeer peer(credentials());
    auto challenge = server.beginChallenge(
        hex("102132435465768798a9bacbdcedfe0f"), 52);
    auto response = peer.process(challenge.outgoing);
    auto confirm = server.process(response.outgoing);
    check(confirm.status == sake::Status::Continue,
          "server sends Confirm before tamper");

    auto parsed = sake::SakePacket::parse(confirm.outgoing);
    parsed.packet.find(static_cast<std::uint8_t>(sake::AttributeType::MicS))
        ->value[15] ^= 0x01;
    auto micRejected = peer.process(parsed.packet.serialize());
    check(micRejected.status == sake::Status::Failure &&
              peer.phase() == sake::Phase::Failed,
          "tampered MIC_S fails the peer closed");

    sake::SakeServer server2(credentials());
    sake::SakePeer peer2(credentials());
    auto challenge2 = server2.beginChallenge(
        hex("102132435465768798a9bacbdcedfe0f"), 53);
    auto response2 = peer2.process(challenge2.outgoing);
    auto confirm2 = server2.process(response2.outgoing);
    auto parsed2 = sake::SakePacket::parse(confirm2.outgoing);
    parsed2.packet.find(
        static_cast<std::uint8_t>(sake::AttributeType::EncryptedData))
        ->value[0] ^= 0x01;
    auto cipherRejected = peer2.process(parsed2.packet.serialize());
    check(cipherRejected.status == sake::Status::Failure,
          "tampered ciphertext is rejected by MIC_S");

    auto flow = runHandshake();
    const auto& keys = flow.server.keys();
    auto valid = sake::sealAttributes(
        keys,
        {sake::Attribute{static_cast<std::uint8_t>(
                             sake::AttributeType::NextTemporaryId),
                         sake::Bytes{'i', 'd', '-', 'a'}}},
        hex("abcdef0123456789abcdef0123456789"),
        sake::HashAlgorithm::Sha256);
    auto validOpen = sake::openAttributes(keys, valid.iv, valid.ciphertext,
                                         sake::HashAlgorithm::Sha256);
    check(validOpen.ok, "valid encrypted identity and padding open");

    sake::Bytes badPadding = sake::serializeAttributes(
        {sake::Attribute{static_cast<std::uint8_t>(
                             sake::AttributeType::NextTemporaryId),
                         sake::Bytes{'i', 'd', '-', 'b'}},
         sake::Attribute{static_cast<std::uint8_t>(
                             sake::AttributeType::Padding),
                         cat({sake::Bytes{1}, sake::Bytes(20, 0)})}});
    if (badPadding.size() % 16U != 0) {
        badPadding.resize((badPadding.size() / 16U + 1U) * 16U, 0);
    }
    const sake::Bytes badCipher =
        sake::aes128CbcEncrypt(keys.tekCipher, valid.iv, badPadding);
    auto badOpen = sake::openAttributes(keys, valid.iv, badCipher,
                                       sake::HashAlgorithm::Sha256);
    check(!badOpen.ok &&
              badOpen.error.find("padding") != std::string::npos,
          "non-zero encrypted padding is rejected");

    auto duplicateInner = sake::sealAttributes(
        keys,
        {sake::Attribute{static_cast<std::uint8_t>(
                             sake::AttributeType::NextTemporaryId),
                         sake::Bytes{'i', 'd', '-', 'c'}},
         sake::Attribute{static_cast<std::uint8_t>(
                             sake::AttributeType::NextTemporaryId),
                         sake::Bytes{'i', 'd', '-', 'd'}}},
        hex("abcdef0123456789abcdef0123456789"),
        sake::HashAlgorithm::Sha256);
    auto duplicateOpen = sake::openAttributes(
        keys, duplicateInner.iv, duplicateInner.ciphertext,
        sake::HashAlgorithm::Sha256);
    check(!duplicateOpen.ok &&
              duplicateOpen.error.find("duplicate") != std::string::npos,
          "duplicate encrypted temporary identity is rejected");
}

void testMandatoryAttributeInjectionAtStateMachine() {
    sake::SakeServer server(credentials());
    sake::SakePeer peer(credentials());
    auto challenge = server.beginChallenge(
        hex("2031425364758697a8b9cadbecfd0e1f"), 54);
    auto response = peer.process(challenge.outgoing);
    auto parsed = sake::SakePacket::parse(response.outgoing);
    check(parsed.ok, "honest response parses before attribute injection");
    parsed.packet.attributes.push_back(
        {static_cast<std::uint8_t>(sake::AttributeType::RandP),
         sake::Bytes(16, 0xaa)});
    auto duplicateResult = server.process(parsed.packet.serialize());
    check(duplicateResult.status == sake::Status::Failure &&
              duplicateResult.error.find("duplicate") != std::string::npos,
          "state machine rejects duplicate mandatory attribute injection");

    sake::SakeServer secondServer(credentials());
    sake::SakePeer secondPeer(credentials());
    auto secondChallenge = secondServer.beginChallenge(
        hex("30415263748596a7b8c9daebfc0d1e2f"), 55);
    auto secondResponse = secondPeer.process(secondChallenge.outgoing);
    auto secondParsed = sake::SakePacket::parse(secondResponse.outgoing);
    secondParsed.packet.attributes.push_back(
        {99, sake::Bytes{0xde, 0xad, 0xbe, 0xef}});
    auto unknownResult = secondServer.process(secondParsed.packet.serialize());
    check(unknownResult.status == sake::Status::Failure &&
              unknownResult.error.find("non-skippable") != std::string::npos,
          "state machine rejects unknown mandatory attribute injection");
}

void testSessionReplayAndSkippedConfirm() {
    sake::SakeServer serverA(credentials());
    sake::SakeServer serverB(credentials());
    sake::SakePeer peer(credentials());
    auto challengeA = serverA.beginChallenge(
        hex("00112233445566778899aabbccddeeff"), 61);
    auto responseA = peer.process(challengeA.outgoing);
    auto challengeB = serverB.beginChallenge(
        hex("ffeeddccbbaa99887766554433221100"), 62);
    auto reflected = serverB.process(responseA.outgoing);
    check(reflected.status == sake::Status::Failure &&
              reflected.error.find("Session ID") != std::string::npos,
          "cross-session Challenge response reflection is rejected");

    sake::SakeServer skipServer(credentials());
    sake::SakePeer skipPeer(credentials());
    auto challenge = skipServer.beginChallenge(
        hex("112233445566778899aabbccddeeff00"), 63);
    auto response = skipPeer.process(challenge.outgoing);
    check(response.status == sake::Status::Continue,
          "honest peer response before Confirm skip test");
    const std::uint8_t challengeIdentifier =
        challenge.outgoing.size() >= 2U ? challenge.outgoing[1] : 1;
    sake::Bytes prematureSuccess{
        static_cast<std::uint8_t>(sake::EapCode::Success),
        challengeIdentifier, 0, 4};
    auto peerSkip = skipPeer.process(prematureSuccess);
    check(peerSkip.status == sake::Status::Failure &&
              skipPeer.phase() == sake::Phase::Failed,
          "peer refuses EAP Success before Confirm");
    sake::SakePacket prematureConfirm;
    prematureConfirm.code = sake::EapCode::Response;
    prematureConfirm.identifier =
        static_cast<std::uint8_t>(challengeIdentifier + 1U);
    prematureConfirm.sessionId = 63;
    prematureConfirm.subtype = sake::SakeSubtype::Confirm;
    auto serverSkips = skipServer.process(prematureConfirm.serialize());
    check(serverSkips.status == sake::Status::Failure,
          "server refuses Confirm response before sending Confirm");
}

void testCompletedSessionReplay() {
    auto flow = runHandshake();
    const sake::Bytes challengePacket = flow.challenge.outgoing;
    auto replay = flow.peer.process(challengePacket);
    check(replay.status == sake::Status::Failure &&
              flow.peer.phase() == sake::Phase::Failed,
          "peer rejects replay of a completed-session Challenge");
}

void testTemporaryIdentitySingleConsumption() {
    auto store = std::make_shared<sake::TemporaryIdentityStore>();
    sake::Bytes issued;
    auto first = runHandshake(store, &issued);
    check(first.server.phase() == sake::Phase::Authenticated &&
              !issued.empty() && first.peer.temporaryIdentity() == issued,
          "first session issues a one-time temporary identity");

    sake::SakeServer secondServer(credentials(), {}, store);
    auto identityRequest = secondServer.beginIdentity(false, {}, 71);
    auto identityResponse = first.peer.process(identityRequest.outgoing);
    check(identityResponse.status == sake::Status::Continue,
          "peer answers identity challenge with cached temporary identity");
    auto acceptedIdentity = secondServer.process(identityResponse.outgoing);
    check(acceptedIdentity.status == sake::Status::Continue &&
              secondServer.phase() == sake::Phase::ChallengeSent,
          "server consumes the temporary identity once");
    check(first.peer.temporaryIdentity().empty(),
          "peer clears its temporary identity after use");

    sake::SakeServer thirdServer(credentials(), {}, store);
    auto anotherRequest = thirdServer.beginIdentity(false, {}, 72);
    sake::SakePacket replayIdentity;
    replayIdentity.code = sake::EapCode::Response;
    replayIdentity.identifier = anotherRequest.outgoing.size() >= 2U
                                   ? anotherRequest.outgoing[1]
                                   : 1;
    replayIdentity.sessionId = 72;
    replayIdentity.subtype = sake::SakeSubtype::Identity;
    replayIdentity.attributes.push_back(
        {static_cast<std::uint8_t>(sake::AttributeType::PeerId), issued});
    auto replayResult = thirdServer.process(replayIdentity.serialize());
    check(replayResult.status == sake::Status::Failure &&
              replayResult.error.find("already consumed") != std::string::npos,
          "replayed temporary identity is rejected");
}

void testIdentityAndAuthRejectFlow() {
    sake::SakeServer server(credentials());
    sake::SakePeer peer(credentials());
    auto identityRequest = server.beginIdentity(true, {}, 81);
    check(identityRequest.status == sake::Status::Continue,
          "server can request a permanent identity");
    auto identityResponse = peer.process(identityRequest.outgoing);
    check(identityResponse.status == sake::Status::Continue,
          "peer answers SAKE/Identity");
    auto challenge = server.process(identityResponse.outgoing);
    check(challenge.status == sake::Status::Continue,
          "server issues Challenge after Identity");

    sake::SakePacket reject;
    reject.code = sake::EapCode::Response;
    reject.identifier = challenge.outgoing[1];
    reject.sessionId = 81;
    reject.subtype = sake::SakeSubtype::AuthReject;
    auto rejected = server.process(reject.serialize());
    check(rejected.status == sake::Status::Rejected &&
              server.phase() == sake::Phase::Failed,
          "SAKE/Auth-Reject terminates the server session");
}

}  // namespace

int main() {
    testHashAndHmacVectors();
    testAesVectors();
    testKeyDerivationAndSealing();
    testPacketParsingAndMalformedAttributes();
    testFullMutualHandshake();
    testMicTampering();
    testConfirmTamperingAndPaddingIntegrity();
    testMandatoryAttributeInjectionAtStateMachine();
    testSessionReplayAndSkippedConfirm();
    testCompletedSessionReplay();
    testTemporaryIdentitySingleConsumption();
    testIdentityAndAuthRejectFlow();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "All EAP-SAKE tests passed\n";
    return EXIT_SUCCESS;
}
