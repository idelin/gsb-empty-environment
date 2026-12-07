#include "eap_ikev2/engine.hpp"

#include <cstring>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace eap_ikev2;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        ++g_checks;                                                                              \
        if (!(condition)) {                                                                      \
            ++g_failures;                                                                        \
            std::cerr << "CHECK failed: " << __FILE__ << ':' << __LINE__ << " " #condition << '\n'; \
        }                                                                                        \
    } while (0)

template <typename Function>
std::optional<ErrorCode> expectEngineError(Function&& function) {
    try {
        function();
    } catch (const EngineError& error) {
        return error.code();
    } catch (const std::exception& error) {
        std::cerr << "unexpected std::exception: " << error.what() << '\n';
        return ErrorCode::Ok;
    }
    return std::nullopt;
}

Bytes bytesFromString(const std::string& value) {
    return Bytes(value.begin(), value.end());
}

EngineConfig makeConfig(Role role, const std::string& localIdentity,
                       const std::string& expectedRemoteIdentity, std::uint64_t randomSeed,
                       std::size_t fragmentChunkBytes = 1024, bool requireEapIcv = true) {
    EngineConfig config;
    config.role = role;
    config.localIdentity = bytesFromString(localIdentity);
    config.expectedRemoteIdentity = bytesFromString(expectedRemoteIdentity);
    config.serverCredential = bytesFromString("engine-test-server-credential");
    config.peerCredential = bytesFromString("engine-test-peer-credential");
    config.fragmentChunkBytes = fragmentChunkBytes;
    config.requireProtectedEapIcv = requireEapIcv;
    config.randomSource = std::make_unique<DeterministicRandom>(randomSeed);
    return config;
}

bool sameKeys(const SessionKeys& left, const SessionKeys& right) {
    return left.msk == right.msk && left.emsk == right.emsk &&
           left.sessionId == right.sessionId && left.sessionIdHex == right.sessionIdHex;
}

struct PairRun {
    bool completed = false;
    bool serverCompleted = false;
    SessionKeys serverKeys;
    SessionKeys peerKeys;
    ErrorCode error = ErrorCode::Ok;
};

PairRun runPair(std::size_t fragmentChunkBytes = 1024, bool requireEapIcv = true,
                std::uint64_t serverSeed = 1001, std::uint64_t peerSeed = 2002) {
    PairRun result;
    try {
        EngineConfig serverConfig = makeConfig(Role::Server, "server.example", "peer.example",
                                               serverSeed, fragmentChunkBytes, requireEapIcv);
        EngineConfig peerConfig = makeConfig(Role::Peer, "peer.example", "server.example",
                                              peerSeed, fragmentChunkBytes, requireEapIcv);
        EapIkeEngine server(std::move(serverConfig));
        EapIkeEngine peer(std::move(peerConfig));

        std::vector<Bytes> toPeer = server.start().frames;
        std::vector<Bytes> toServer;

        for (int step = 0; step < 2000; ++step) {
            if (!toPeer.empty()) {
                Bytes frame = toPeer.front();
                toPeer.clear();
                EngineOutput output = peer.handleFrame(frame);
                if (output.completed) {
                    result.completed = true;
                    if (output.keys.has_value()) result.peerKeys = *output.keys;
                    return result;
                }
                toServer = std::move(output.frames);
            } else if (!toServer.empty()) {
                Bytes frame = toServer.front();
                toServer.clear();
                EngineOutput output = server.handleFrame(frame);
                if (output.completed && output.keys.has_value()) {
                    result.serverCompleted = true;
                    result.serverKeys = *output.keys;
                }
                toPeer = std::move(output.frames);
            } else {
                result.error = ErrorCode::InvalidState;
                return result;
            }
        }
        result.error = ErrorCode::InvalidState;
        return result;
    } catch (const EngineError& error) {
        result.error = error.code();
        std::cerr << "runPair failed: " << errorCodeName(error.code()) << ": " << error.what() << '\n';
        return result;
    }
}

void testCryptoPrimitives() {
    Sha256Digest abc = sha256Digest(reinterpret_cast<const std::uint8_t*>("abc"), 3);
    CHECK(toHex(abc.data(), abc.size()) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(toHex(hmacSha256(Bytes(20, 0x0b), bytesFromString("Hi There"))) ==
          "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");

    Bytes aesKey = fromHex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    Bytes plainBlock = fromHex("00112233445566778899aabbccddeeff");
    Aes256Cbc aes(aesKey);
    Bytes zeroIv(AES_BLOCK_SIZE, 0);
    Bytes ciphertext = aes.encrypt(zeroIv, plainBlock);
    CHECK(toHex(ciphertext.data(), AES_BLOCK_SIZE) ==
          "8ea2b7ca516745bfeafc49904b496089");
    Bytes roundTrip = aes.decrypt(zeroIv, ciphertext);
    CHECK(roundTrip == plainBlock);

    Bytes key(32, 0x33);
    Bytes message = bytesFromString("EAP-IKEv2 constant-time crypto check");
    Bytes mac1 = hmacSha256(key, message);
    Bytes mac2 = hmacSha256(key, message);
    CHECK(mac1 == mac2);
    CHECK(!constantTimeEqual(mac1, hmacSha256(Bytes(32, 0x34), message)));

    DeterministicRandom randomA(77);
    DeterministicRandom randomB(88);
    Bytes rfcScalar = fromHex(
        "a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4");
    Bytes rfcU = fromHex(
        "e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c");
    CHECK(toHex(x25519SharedSecret(rfcScalar, rfcU)) ==
          "c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552");
    X25519KeyPair pairA = generateX25519KeyPair(randomA);
    X25519KeyPair pairB = generateX25519KeyPair(randomB);
    Bytes sharedA = x25519SharedSecret(pairA.privateKey, pairB.publicKey);
    Bytes sharedB = x25519SharedSecret(pairB.privateKey, pairA.publicKey);
    CHECK(sharedA.size() == X25519_KEY_LENGTH);
    CHECK(sharedA == sharedB);
    CHECK(!isAllZero(sharedA));

    CHECK(constantTimeEqual(Bytes{1, 2, 3}, Bytes{1, 2, 3}));
    CHECK(!constantTimeEqual(Bytes{1, 2, 3}, Bytes{1, 2, 4}));
    CHECK(!constantTimeEqual(Bytes{1, 2}, Bytes{1, 2, 3}));
}

void testHappyPathAndKeyBinding() {
    PairRun run = runPair();
    CHECK(run.error == ErrorCode::Ok);
    CHECK(run.completed);
    CHECK(run.serverCompleted);
    CHECK(run.serverKeys.msk.size() == 64);
    CHECK(run.serverKeys.emsk.size() == 64);
    CHECK(run.serverKeys.sessionId.size() == 32);
    CHECK(run.peerKeys.msk.size() == 64);
    CHECK(run.peerKeys.emsk.size() == 64);
    CHECK(run.peerKeys.sessionId.size() == 32);
    CHECK(sameKeys(run.serverKeys, run.peerKeys));
    CHECK(!run.serverKeys.sessionIdHex.empty());

    IkeKeySet keys;
    keys.skD = Bytes(32, 0x10);
    keys.serverToPeerIntegrity = Bytes(32, 0x11);
    keys.peerToServerIntegrity = Bytes(32, 0x12);
    keys.serverToPeerEncryption = Bytes(32, 0x13);
    keys.peerToServerEncryption = Bytes(32, 0x14);
    Bytes ni(32, 0x20);
    Bytes nr(32, 0x21);
    Bytes initiatorId = bytesFromString("initiator");
    Bytes responderId = bytesFromString("responder");
    SessionKeys bound = EapIkeEngine::deriveSessionKeysForTest(keys, ni, nr, initiatorId, responderId);
    SessionKeys differentResponder = EapIkeEngine::deriveSessionKeysForTest(
        keys, ni, nr, initiatorId, bytesFromString("other-responder"));
    SessionKeys differentNonce = EapIkeEngine::deriveSessionKeysForTest(
        keys, ni, Bytes(32, 0x22), initiatorId, responderId);
    CHECK(bound.msk != differentResponder.msk);
    CHECK(bound.emsk != differentResponder.emsk);
    CHECK(bound.sessionId != differentResponder.sessionId);
    CHECK(bound.msk != differentNonce.msk);
    CHECK(bound.sessionId != differentNonce.sessionId);
}

void testFragmentedEndToEnd() {
    PairRun run = runPair(24);
    CHECK(run.error == ErrorCode::Ok);
    CHECK(run.completed);
    CHECK(sameKeys(run.serverKeys, run.peerKeys));

    Bytes message(250);
    for (std::size_t i = 0; i < message.size(); ++i) message[i] = static_cast<std::uint8_t>(i * 7 + 3);
    EapFragmentSender sender(message, 32);
    FragmentReassembler reassembler;
    Bytes reassembled;
    int fragmentCount = 0;
    while (true) {
        EapFragmentSender::Fragment fragment = sender.buildNext(EAP_CODE_RESPONSE, 11, nullptr);
        ParsedEapFrame parsed = parseEapMethodFrame(fragment.packet);
        Bytes complete = reassembler.accept(parsed, 10000, 100);
        ++fragmentCount;
        if (!complete.empty()) reassembled = std::move(complete);
        if (!fragment.moreFragments) break;
    }
    CHECK(fragmentCount > 1);
    CHECK(reassembled == message);
    CHECK(!reassembler.active());
}

void testReassemblerRejectsOverflowAndInterleaving() {
    FragmentReassembler reassembler;
    Bytes firstChunk(80, 0x11);
    Bytes firstPacket = encodeEapMethodFrame(
        EAP_CODE_RESPONSE, 3, EAP_IKEV2_FLAG_MORE_FRAGMENTS | EAP_IKEV2_FLAG_LENGTH_INCLUDED,
        firstChunk, 100);
    ParsedEapFrame first = parseEapMethodFrame(firstPacket);
    CHECK(reassembler.accept(first, 1000, 100).empty());

    Bytes finalChunk(30, 0x22);
    Bytes finalPacket = encodeEapMethodFrame(EAP_CODE_RESPONSE, 4, 0, finalChunk);
    ParsedEapFrame finalFrame = parseEapMethodFrame(finalPacket);
    auto overflowCode = expectEngineError([&] { reassembler.accept(finalFrame, 1000, 100); });
    CHECK(overflowCode == ErrorCode::LengthOverflow);

    reassembler.reset();
    Bytes streamOne(10, 0x01);
    ParsedEapFrame streamOneFrame = parseEapMethodFrame(encodeEapMethodFrame(
        EAP_CODE_RESPONSE, 5, EAP_IKEV2_FLAG_MORE_FRAGMENTS | EAP_IKEV2_FLAG_LENGTH_INCLUDED,
        streamOne, 100));
    CHECK(reassembler.accept(streamOneFrame, 1000, 100).empty());

    Bytes streamTwo(10, 0x02);
    ParsedEapFrame streamTwoFrame = parseEapMethodFrame(encodeEapMethodFrame(
        EAP_CODE_RESPONSE, 6, EAP_IKEV2_FLAG_MORE_FRAGMENTS | EAP_IKEV2_FLAG_LENGTH_INCLUDED,
        streamTwo, 200));
    auto interleaveCode = expectEngineError([&] { reassembler.accept(streamTwoFrame, 1000, 100); });
    CHECK(interleaveCode == ErrorCode::FragmentProtocol);

    Bytes truncatedFirst(10, 0x03);
    FragmentReassembler truncated;
    ParsedEapFrame truncatedFrame = parseEapMethodFrame(encodeEapMethodFrame(
        EAP_CODE_RESPONSE, 7, EAP_IKEV2_FLAG_MORE_FRAGMENTS | EAP_IKEV2_FLAG_LENGTH_INCLUDED,
        truncatedFirst, 100));
    CHECK(truncated.accept(truncatedFrame, 1000, 100).empty());
    ParsedEapFrame lastShort = parseEapMethodFrame(encodeEapMethodFrame(
        EAP_CODE_RESPONSE, 8, 0, Bytes(20, 0x04)));
    auto truncationCode = expectEngineError([&] { truncated.accept(lastShort, 1000, 100); });
    CHECK(truncationCode == ErrorCode::FragmentProtocol);
}

void testIdentifierMismatchAbortsServer() {
    EngineConfig serverConfig = makeConfig(Role::Server, "server.example", "peer.example", 4001);
    EngineConfig peerConfig = makeConfig(Role::Peer, "peer.example", "server.example", 4002);
    EapIkeEngine server(std::move(serverConfig));
    EapIkeEngine peer(std::move(peerConfig));

    Bytes initial = server.start().frames.front();
    Bytes saInitResponse = peer.handleFrame(initial).frames.front();
    saInitResponse[1] = static_cast<std::uint8_t>(saInitResponse[1] + 17);
    auto code = expectEngineError([&] { server.handleFrame(saInitResponse); });
    CHECK(code == ErrorCode::IdentifierMismatch);
    CHECK(server.failed());
    auto secondCode = expectEngineError([&] { server.handleFrame(saInitResponse); });
    CHECK(secondCode == ErrorCode::IdentifierMismatch || secondCode == ErrorCode::InvalidState);
}

void testSkTamperAndCredentialFailures() {
    {
        EngineConfig serverConfig = makeConfig(Role::Server, "server.example", "peer.example", 5001,
                                                1024, false);
        EngineConfig peerConfig = makeConfig(Role::Peer, "peer.example", "server.example", 5002,
                                              1024, false);
        EapIkeEngine server(std::move(serverConfig));
        EapIkeEngine peer(std::move(peerConfig));
        Bytes initial = server.start().frames.front();
        Bytes saResponse = peer.handleFrame(initial).frames.front();
        Bytes authRequest = server.handleFrame(saResponse).frames.front();
        Bytes tampered = authRequest;
        tampered[tampered.size() / 2] ^= 0x01;
        auto code = expectEngineError([&] { peer.handleFrame(tampered); });
        CHECK(code == ErrorCode::AuthenticationFailed);
        CHECK(peer.failed());
    }

    {
        EngineConfig serverConfig = makeConfig(Role::Server, "server.example", "peer.example", 6001);
        EngineConfig peerConfig = makeConfig(Role::Peer, "peer.example", "server.example", 6002);
        peerConfig.serverCredential = bytesFromString("wrong-server-credential");
        EapIkeEngine server(std::move(serverConfig));
        EapIkeEngine peer(std::move(peerConfig));
        Bytes initial = server.start().frames.front();
        Bytes saResponse = peer.handleFrame(initial).frames.front();
        Bytes authRequest = server.handleFrame(saResponse).frames.front();
        auto code = expectEngineError([&] { peer.handleFrame(authRequest); });
        CHECK(code == ErrorCode::AuthenticationFailed);
        CHECK(peer.failed());
    }

    {
        EngineConfig serverConfig = makeConfig(Role::Server, "server.example", "peer.example", 7001);
        serverConfig.peerCredential = bytesFromString("wrong-peer-credential");
        EngineConfig peerConfig = makeConfig(Role::Peer, "peer.example", "server.example", 7002);
        EapIkeEngine server(std::move(serverConfig));
        EapIkeEngine peer(std::move(peerConfig));
        Bytes initial = server.start().frames.front();
        Bytes saResponse = peer.handleFrame(initial).frames.front();
        Bytes authRequest = server.handleFrame(saResponse).frames.front();
        Bytes authResponse = peer.handleFrame(authRequest).frames.front();
        auto code = expectEngineError([&] { server.handleFrame(authResponse); });
        CHECK(code == ErrorCode::AuthenticationFailed);
        CHECK(server.failed());
    }
}

void testPlaintextSuccessDowngradeAndReplay() {
    {
        EapIkeEngine peer(makeConfig(Role::Peer, "peer.example", "server.example", 8001));
        Bytes plainSuccess = encodeEapResultFrame(EAP_CODE_SUCCESS, 1);
        auto code = expectEngineError([&] { peer.handleFrame(plainSuccess); });
        CHECK(code == ErrorCode::PlaintextResultDowngrade);
        CHECK(peer.failed());
    }

    {
        EngineConfig serverConfig = makeConfig(Role::Server, "server.example", "peer.example", 9001);
        EngineConfig peerConfig = makeConfig(Role::Peer, "peer.example", "server.example", 9002);
        EapIkeEngine server(std::move(serverConfig));
        EapIkeEngine peer(std::move(peerConfig));
        Bytes initial = server.start().frames.front();
        Bytes saResponse = peer.handleFrame(initial).frames.front();
        Bytes authRequest = server.handleFrame(saResponse).frames.front();
        EngineOutput authResponseOutput = peer.handleFrame(authRequest);
        CHECK(!authResponseOutput.frames.empty());
        auto replayCode = expectEngineError([&] { peer.handleFrame(authRequest); });
        CHECK(replayCode == ErrorCode::ReplayDetected);
        CHECK(peer.failed());
    }
}

void testMalformedFrames() {
    EapIkeEngine peer(makeConfig(Role::Peer, "peer.example", "server.example", 10001));
    Bytes malformed(12, 0);
    malformed[0] = EAP_CODE_REQUEST;
    malformed[1] = 1;
    storeBe16(malformed.data() + 2, 99);
    malformed[4] = EAP_TYPE_IKEV2;
    malformed[5] = 0;
    auto code = expectEngineError([&] { peer.handleFrame(malformed); });
    CHECK(code.has_value());
    CHECK(code == ErrorCode::LengthOverflow || code == ErrorCode::InvalidEapFrame);
    CHECK(peer.failed());

    Bytes wrongType = encodeEapMethodFrame(EAP_CODE_REQUEST, 2, 0, Bytes{1});
    wrongType[4] = 13;
    EapIkeEngine server(makeConfig(Role::Server, "server.example", "peer.example", 10002));
    auto typeCode = expectEngineError([&] { server.handleFrame(wrongType); });
    CHECK(typeCode == ErrorCode::UnsupportedEapType);
    CHECK(server.failed());
}

} // namespace

int main() {
    testCryptoPrimitives();
    testHappyPathAndKeyBinding();
    testFragmentedEndToEnd();
    testReassemblerRejectsOverflowAndInterleaving();
    testIdentifierMismatchAbortsServer();
    testSkTamperAndCredentialFailures();
    testPlaintextSuccessDowngradeAndReplay();
    testMalformedFrames();

    std::cout << "EAP-IKEv2 tests: " << g_checks << " checks, " << g_failures << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
