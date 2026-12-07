#include "pkmv2/aes.hpp"
#include "pkmv2/ccm.hpp"
#include "pkmv2/cmac.hpp"
#include "pkmv2/engine.hpp"

#include <algorithm>
#include <iostream>
#include <memory>
#include <optional>
#include <string>

using namespace pkmv2;

namespace {

int g_failures = 0;

void recordFailure(const char* file, int line, const std::string& expression) {
    std::cerr << "CHECK failed: " << file << ':' << line << ' ' << expression << '\n';
    ++g_failures;
}

#define CHECK(condition)                                                                  \
    do {                                                                                 \
        if (!(condition)) {                                                             \
            recordFailure(__FILE__, __LINE__, #condition);                              \
        }                                                                                \
    } while (0)

#define CHECK_OK(expression)                                                              \
    do {                                                                                 \
        Status checkStatus = (expression);                                               \
        if (!checkStatus.ok()) {                                                        \
            std::cerr << "CHECK_OK failed: " << __FILE__ << ':' << __LINE__              \
                      << " [" << toString(checkStatus.code) << "] "                      \
                      << checkStatus.detail << '\n';                                     \
            ++g_failures;                                                               \
        }                                                                                \
    } while (0)

#define CHECK_CODE(expression, expectedCode)                                             \
    do {                                                                                 \
        Status checkStatus = (expression);                                              \
        if (checkStatus.code != (expectedCode)) {                                       \
            std::cerr << "CHECK_CODE failed: " << __FILE__ << ':' << __LINE__            \
                      << " expected " << toString(expectedCode) << " got "               \
                      << toString(checkStatus.code) << " " << checkStatus.detail << '\n';\
            ++g_failures;                                                               \
        }                                                                                \
    } while (0)

FixedBytes<kAes128KeySize> testAk() {
    const Bytes keyBytes =
        fromHex("000102030405060708090a0b0c0d0e0f");
    FixedBytes<kAes128KeySize> key{};
    std::copy(keyBytes.begin(), keyBytes.end(), key.begin());
    return key;
}

EngineConfig makeConfig(Role role,
                         const std::shared_ptr<Clock>& clock,
                         const std::shared_ptr<RandomSource>& random,
                         std::uint32_t pnThreshold = kPnRekeyWarning) {
    EngineConfig config;
    config.role = role;
    config.akId = makeBytes("AKID-PKMV2-TEST");
    config.ak = testAk();
    config.clock = clock;
    config.random = random;
    config.tekLifetimeMillis = 3600ULL * 1000ULL;
    config.overlapMillis = 300ULL * 1000ULL;
    config.replayWindowBits = 8;
    config.pnRekeyThreshold = pnThreshold;
    return config;
}

Status runHandshake(Pkmv2Engine& ms, Pkmv2Engine& bs, std::uint16_t said,
                    ControlMessage* responseOut = nullptr) {
    ControlMessage challenge;
    Status status = bs.startChallenge(said, challenge);
    if (!status.ok()) return status;

    std::optional<ControlMessage> reply;
    status = ms.handleControl(challenge, reply);
    if (!status.ok()) return status;
    if (!reply.has_value()) return Status(Error::Internal, "missing request");
    const ControlMessage request = *reply;

    status = bs.handleControl(request, reply);
    if (!status.ok()) return status;
    if (!reply.has_value()) return Status(Error::Internal, "missing response");
    ControlMessage response = *reply;

    status = ms.handleControl(response, reply);
    if (!status.ok()) return status;
    if (reply.has_value()) {
        return Status(Error::Internal, "MS unexpectedly replied to response");
    }
    if (responseOut != nullptr) {
        *responseOut = std::move(response);
    }
    return Status();
}

Status rotateOnce(Pkmv2Engine& ms, Pkmv2Engine& bs, std::uint16_t said,
                  ControlMessage* replyOut = nullptr) {
    ControlMessage request;
    Status status = ms.buildKeyRequest(said, request);
    if (!status.ok()) return status;

    std::optional<ControlMessage> reply;
    status = bs.handleControl(request, reply);
    if (!status.ok()) return status;
    if (!reply.has_value()) return Status(Error::Internal, "missing Key-Reply");
    ControlMessage keyReply = *reply;

    status = ms.handleControl(keyReply, reply);
    if (!status.ok()) return status;
    if (reply.has_value()) {
        return Status(Error::Internal, "MS unexpectedly replied to Key-Reply");
    }
    if (replyOut != nullptr) {
        *replyOut = std::move(keyReply);
    }
    return Status();
}

DataFrame makeFrame(std::uint16_t said, std::uint8_t eks, Direction direction,
                    Bytes aad = {}) {
    DataFrame frame;
    frame.said = said;
    frame.eks = eks;
    frame.direction = direction;
    frame.macHeaderAad = std::move(aad);
    return frame;
}

void testCryptoPrimitives() {
    const FixedBytes<kAes128KeySize> aesKey = testAk();
    const Bytes plaintextBytes =
        fromHex("00112233445566778899aabbccddeeff");
    FixedBytes<kAesBlockSize> aesPlaintext{};
    std::copy(plaintextBytes.begin(), plaintextBytes.end(), aesPlaintext.begin());
    const FixedBytes<kAesBlockSize> aesCiphertext =
        Aes128::encryptBlock(aesKey, aesPlaintext);
    CHECK(toHex(aesCiphertext) == "69c4e0d86a7b0430d8cdb78070b4c55a");

    const Bytes cmacKeyBytes =
        fromHex("2b7e151628aed2a6abf7158809cf4f3c");
    FixedBytes<kAes128KeySize> cmacKey{};
    std::copy(cmacKeyBytes.begin(), cmacKeyBytes.end(), cmacKey.begin());

    CHECK(toHex(aesCmac(cmacKey, Bytes{})) ==
          "bb1d6929e95937287fa37d129b756746");

    const Bytes oneBlock =
        fromHex("6bc1bee22e409f96e93d7e117393172a");
    CHECK(toHex(aesCmac(cmacKey, oneBlock)) ==
          "070a16b46b4d4144f79bdd9dd04a287c");

    const Bytes fortyBytes = fromHex(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411");
    CHECK(toHex(aesCmac(cmacKey, fortyBytes)) ==
          "dfa66747de9ae63030ca32611497c827");

    FixedBytes<kCcmNonceLength> nonce{};
    for (std::size_t i = 0; i < nonce.size(); ++i) {
        nonce[i] = static_cast<Byte>(0x20U + i);
    }
    const Bytes aad = makeBytes("PKMv2 CCM associated data");
    const Bytes plaintext(123, 0x5A);
    const Bytes sealed = ccmSeal(aesKey, nonce, aad, plaintext);
    CHECK(sealed.size() == plaintext.size() + kCcmTagSize);

    Bytes recovered;
    CHECK(ccmOpen(aesKey, nonce, aad, sealed, recovered));
    CHECK(recovered == plaintext);

    Bytes tamperedCiphertext = sealed;
    tamperedCiphertext[12] ^= Byte{0x01};
    CHECK(!ccmOpen(aesKey, nonce, aad, tamperedCiphertext, recovered));

    Bytes tamperedAad = aad;
    tamperedAad[0] ^= Byte{0x01};
    CHECK(!ccmOpen(aesKey, nonce, tamperedAad, sealed, recovered));

    Bytes tamperedTag = sealed;
    tamperedTag.back() ^= Byte{0x80};
    CHECK(!ccmOpen(aesKey, nonce, aad, tamperedTag, recovered));
}

void testPnWindow() {
    PnWindow window(4);
    CHECK(window.inspect(1) == PnVerdict::Fresh);
    window.commit(1);
    CHECK(window.inspect(2) == PnVerdict::Fresh);
    window.commit(2);
    window.commit(3);
    window.commit(4);

    CHECK(window.inspect(1) == PnVerdict::Replay);
    CHECK(window.inspect(2) == PnVerdict::Replay);
    CHECK(window.inspect(0) == PnVerdict::OutsideWindow);
    CHECK(!window.accept(1));

    CHECK(window.accept(5));
    CHECK(window.inspect(1) == PnVerdict::OutsideWindow);
    CHECK(window.inspect(2) == PnVerdict::Replay);
    CHECK(window.inspect(5) == PnVerdict::Replay);
}

void testHandshakeDataReplayAndTamper() {
    constexpr std::uint16_t said = 0x1001;
    auto clock = std::make_shared<ManualClock>(1000);
    auto msRandom = std::make_shared<DeterministicRandom>(0x11);
    auto bsRandom = std::make_shared<DeterministicRandom>(0x22);
    Pkmv2Engine ms(makeConfig(Role::Ms, clock, msRandom));
    Pkmv2Engine bs(makeConfig(Role::Bs, clock, bsRandom));

    CHECK_OK(runHandshake(ms, bs, said));
    SaSnapshot msSnapshot;
    SaSnapshot bsSnapshot;
    CHECK_OK(ms.snapshot(said, msSnapshot));
    CHECK_OK(bs.snapshot(said, bsSnapshot));
    CHECK(msSnapshot.established && bsSnapshot.established);
    CHECK(msSnapshot.activeEks == 0 && bsSnapshot.activeEks == 0);
    CHECK(msSnapshot.slotInstalled[0] && msSnapshot.slotInstalled[1]);
    CHECK(bsSnapshot.slotInstalled[0] && bsSnapshot.slotInstalled[1]);

    const Bytes payload = makeBytes("WiMAX PKMv2 AES-CCM protected payload");
    DataFrame uplink1 = makeFrame(said, 0, Direction::Uplink,
                                  makeBytes("authenticated MAC header"));
    CHECK_OK(ms.protect(uplink1, payload));
    CHECK(uplink1.wirePn == 0x80000001U);

    Bytes recovered;
    CHECK_OK(bs.unprotect(uplink1, recovered));
    CHECK(recovered == payload);

    Bytes replayPlain;
    CHECK_CODE(bs.unprotect(uplink1, replayPlain), Error::PnReplay);

    DataFrame uplink2 = uplink1;
    CHECK_OK(ms.protect(uplink2, payload));
    CHECK(uplink2.wirePn == 0x80000002U);

    DataFrame tampered = uplink2;
    tampered.sealedPayload[tampered.sealedPayload.size() - 1] ^= Byte{0x01};
    Bytes tamperedPlain;
    CHECK_CODE(bs.unprotect(tampered, tamperedPlain), Error::MacInvalid);

    CHECK_OK(bs.snapshot(said, bsSnapshot));
    CHECK(bsSnapshot.slotRxHighest[0] == 0x80000001U);

    CHECK_OK(bs.unprotect(uplink2, recovered));
    CHECK(recovered == payload);
    CHECK_OK(bs.snapshot(said, bsSnapshot));
    CHECK(bsSnapshot.slotRxHighest[0] == 0x80000002U);

    SaSnapshot msAfter;
    CHECK_OK(ms.snapshot(said, msAfter));
    CHECK(msAfter.established && msAfter.activeEks == 0);
    CHECK(msAfter.slotTxPn[0] == 3U);
}

void testControlBindingAndOrder() {
    auto clock = std::make_shared<ManualClock>(0);
    Pkmv2Engine ms(makeConfig(Role::Ms, clock,
                              std::make_shared<DeterministicRandom>(0x31)));
    Pkmv2Engine bs(makeConfig(Role::Bs, clock,
                              std::make_shared<DeterministicRandom>(0x32)));

    constexpr std::uint16_t attackSaid = 0x3001;
    ControlMessage challenge;
    CHECK_OK(bs.startChallenge(attackSaid, challenge));

    std::optional<ControlMessage> reply;
    ControlMessage badSuite = challenge;
    badSuite.suite = static_cast<Suite>(0x7F);
    CHECK_CODE(ms.handleControl(badSuite, reply), Error::SuiteMismatch);
    CHECK(!ms.hasSa(attackSaid));

    ControlMessage badRandom = challenge;
    badRandom.bsRandom[0] ^= Byte{0x01};
    CHECK_CODE(ms.handleControl(badRandom, reply), Error::MacInvalid);
    CHECK(!ms.hasSa(attackSaid));

    ControlMessage badMac = challenge;
    badMac.mac[4] ^= Byte{0xFF};
    CHECK_CODE(ms.handleControl(badMac, reply), Error::MacInvalid);
    CHECK(!ms.hasSa(attackSaid));

    constexpr std::uint16_t orderSaid = 0x3002;
    ControlMessage response;
    CHECK_OK(runHandshake(ms, bs, orderSaid, &response));
    CHECK_CODE(ms.handleControl(response, reply), Error::HandshakeOrder);

    SaSnapshot snapshot;
    CHECK_OK(ms.snapshot(orderSaid, snapshot));
    CHECK(snapshot.established && snapshot.activeEks == 0);
}

void testInvalidControlDoesNotPolluteEstablishedSa() {
    constexpr std::uint16_t said = 0xA111;
    auto clock = std::make_shared<ManualClock>(100);
    Pkmv2Engine ms(makeConfig(Role::Ms, clock,
                              std::make_shared<DeterministicRandom>(0xA1)));
    Pkmv2Engine bs(makeConfig(Role::Bs, clock,
                              std::make_shared<DeterministicRandom>(0xA2)));

    ControlMessage challenge;
    CHECK_OK(bs.startChallenge(said, challenge));
    std::optional<ControlMessage> reply;
    CHECK_OK(ms.handleControl(challenge, reply));
    const ControlMessage request = *reply;
    CHECK_OK(bs.handleControl(request, reply));
    ControlMessage response = *reply;
    CHECK_OK(ms.handleControl(response, reply));

    const Bytes payload = makeBytes("established SA traffic");
    DataFrame goodFrame = makeFrame(said, 0, Direction::Uplink);
    CHECK_OK(ms.protect(goodFrame, payload));
    Bytes recovered;
    CHECK_OK(bs.unprotect(goodFrame, recovered));
    CHECK(recovered == payload);

    SaSnapshot before;
    CHECK_OK(bs.snapshot(said, before));
    CHECK(before.established && before.activeEks == 0);
    CHECK(before.slotRxHighest[0] == 0x80000001U);

    ControlMessage badSuite = response;
    badSuite.suite = static_cast<Suite>(0x02);
    CHECK_CODE(ms.handleControl(badSuite, reply), Error::SuiteMismatch);

    ControlMessage badRandom = response;
    badRandom.bsRandom[2] ^= Byte{0x01};
    CHECK_CODE(ms.handleControl(badRandom, reply), Error::MacInvalid);

    ControlMessage badMac = response;
    badMac.mac[0] ^= Byte{0x01};
    CHECK_CODE(ms.handleControl(badMac, reply), Error::MacInvalid);

    CHECK_CODE(ms.handleControl(response, reply), Error::HandshakeOrder);

    ControlMessage badRequest = request;
    badRequest.msRandom[1] ^= Byte{0x01};
    CHECK_CODE(bs.handleControl(badRequest, reply), Error::MacInvalid);
    CHECK_CODE(bs.handleControl(request, reply), Error::HandshakeOrder);

    Bytes replayPlain;
    CHECK_CODE(bs.unprotect(goodFrame, replayPlain), Error::PnReplay);

    DataFrame secondFrame = goodFrame;
    CHECK_OK(ms.protect(secondFrame, payload));
    CHECK_OK(bs.unprotect(secondFrame, recovered));
    CHECK(recovered == payload);

    SaSnapshot after;
    CHECK_OK(bs.snapshot(said, after));
    CHECK(after.established);
    CHECK(after.activeEks == before.activeEks);
    CHECK(after.slotEks[0] == before.slotEks[0]);
    CHECK(after.slotInstalled[0] && after.slotInstalled[1]);
    CHECK(after.slotRxHighest[0] == 0x80000002U);
}

void testStrictOrderBeforeHandshake() {
    constexpr std::uint16_t said = 0x4001;
    auto clock = std::make_shared<ManualClock>(42);
    Pkmv2Engine ms(makeConfig(Role::Ms, clock,
                              std::make_shared<DeterministicRandom>(0x41)));
    Pkmv2Engine bs(makeConfig(Role::Bs, clock,
                              std::make_shared<DeterministicRandom>(0x42)));

    ControlMessage challenge;
    CHECK_OK(bs.startChallenge(said, challenge));
    std::optional<ControlMessage> reply;
    CHECK_OK(ms.handleControl(challenge, reply));
    CHECK(reply.has_value());

    const Bytes payload = makeBytes("early TEK frame");
    DataFrame early = makeFrame(said, 0, Direction::Downlink);
    CHECK_CODE(ms.protect(early, payload), Error::HandshakeIncomplete);

    DataFrame unknown = makeFrame(0x9999, 0, Direction::Downlink);
    CHECK_CODE(ms.protect(unknown, payload), Error::UnknownSa);

    const ControlMessage request = *reply;
    CHECK_OK(bs.handleControl(request, reply));
    CHECK(reply.has_value());
    ControlMessage response = *reply;
    CHECK_OK(ms.handleControl(response, reply));

    CHECK_OK(ms.protect(early, payload));
    CHECK(early.wirePn == 1U);
    Bytes recovered;
    CHECK_OK(bs.unprotect(early, recovered));
    CHECK(recovered == payload);
}

void testRotationOverlapAndExpiry() {
    constexpr std::uint16_t said = 0x6001;
    auto clock = std::make_shared<ManualClock>(10000);
    Pkmv2Engine ms(makeConfig(Role::Ms, clock,
                              std::make_shared<DeterministicRandom>(0x61)));
    Pkmv2Engine bs(makeConfig(Role::Bs, clock,
                              std::make_shared<DeterministicRandom>(0x62)));

    CHECK_OK(runHandshake(ms, bs, said));

    ControlMessage keyReply;
    CHECK_OK(rotateOnce(ms, bs, said, &keyReply));
    CHECK(keyReply.type == ControlType::KeyReply);
    CHECK(keyReply.eks == 1);

    SaSnapshot msSnapshot;
    SaSnapshot bsSnapshot;
    CHECK_OK(ms.snapshot(said, msSnapshot));
    CHECK_OK(bs.snapshot(said, bsSnapshot));
    CHECK(msSnapshot.activeEks == 1 && bsSnapshot.activeEks == 1);
    CHECK(msSnapshot.slotEks[1] == 1 && bsSnapshot.slotEks[1] == 1);
    CHECK(msSnapshot.slotInstalled[0] && bsSnapshot.slotInstalled[0]);

    const Bytes payload = makeBytes("rotated traffic");
    DataFrame activeFrame = makeFrame(said, 1, Direction::Uplink,
                                      makeBytes("new EKS header"));
    CHECK_OK(ms.protect(activeFrame, payload));
    CHECK(activeFrame.wirePn == 0x80000001U);

    Bytes recovered;
    CHECK_OK(bs.unprotect(activeFrame, recovered));
    CHECK(recovered == payload);

    DataFrame overlapFrame = makeFrame(said, 0, Direction::Uplink);
    CHECK_OK(ms.protect(overlapFrame, payload));
    CHECK(overlapFrame.wirePn == 0x80000001U);
    CHECK_OK(bs.unprotect(overlapFrame, recovered));
    CHECK(recovered == payload);

    clock->advance(300001);
    CHECK_OK(bs.expireSlots());
    CHECK_OK(ms.expireSlots());

    CHECK_OK(bs.snapshot(said, bsSnapshot));
    CHECK(!bsSnapshot.slotInstalled[0]);
    CHECK(bsSnapshot.retiredEks[0]);
    CHECK(bsSnapshot.slotInstalled[1] && bsSnapshot.slotEks[1] == 1);

    CHECK_CODE(bs.unprotect(overlapFrame, recovered), Error::EksExpired);

    DataFrame lateOldSlot = makeFrame(said, 0, Direction::Uplink);
    CHECK_CODE(ms.protect(lateOldSlot, payload), Error::EksExpired);

    DataFrame activeSecond = makeFrame(said, 1, Direction::Uplink);
    CHECK_OK(ms.protect(activeSecond, payload));
    CHECK(activeSecond.wirePn == 0x80000002U);
    CHECK_OK(bs.unprotect(activeSecond, recovered));
    CHECK(recovered == payload);
}

void testRevokedEksCannotRevive() {
    constexpr std::uint16_t said = 0x7001;
    auto clock = std::make_shared<ManualClock>(0);
    Pkmv2Engine ms(makeConfig(Role::Ms, clock,
                              std::make_shared<DeterministicRandom>(0x71)));
    Pkmv2Engine bs(makeConfig(Role::Bs, clock,
                              std::make_shared<DeterministicRandom>(0x72)));

    CHECK_OK(runHandshake(ms, bs, said));
    CHECK_OK(ms.revokeEks(said, 0));
    CHECK_OK(bs.revokeEks(said, 0));

    SaSnapshot snapshot;
    CHECK_OK(ms.snapshot(said, snapshot));
    CHECK(snapshot.revokedEks[0]);
    CHECK(!snapshot.slotInstalled[0]);
    CHECK(snapshot.activeEks == 1);
    CHECK(snapshot.slotEks[1] == 1);

    DataFrame revokedFrame = makeFrame(said, 0, Direction::Uplink);
    revokedFrame.wirePn = 0x80000001U;
    Bytes recovered;
    CHECK_CODE(bs.unprotect(revokedFrame, recovered), Error::EksRevoked);

    ControlMessage reply1;
    ControlMessage reply2;
    CHECK_OK(rotateOnce(ms, bs, said, &reply1));
    CHECK(reply1.eks == 2);
    CHECK_OK(rotateOnce(ms, bs, said, &reply2));
    CHECK(reply2.eks == 3);

    ControlMessage thirdRequest;
    CHECK_OK(ms.buildKeyRequest(said, thirdRequest));
    std::optional<ControlMessage> reply;
    Status rejected = bs.handleControl(thirdRequest, reply);
    CHECK_CODE(rejected, Error::NoAvailableEks);
    CHECK(!reply.has_value());

    CHECK_OK(bs.snapshot(said, snapshot));
    CHECK(snapshot.activeEks == 3);
    CHECK(snapshot.revokedEks[0]);
    CHECK(snapshot.slotEks[0] == 2);
    CHECK(snapshot.slotEks[1] == 3);

    CHECK_OK(ms.snapshot(said, snapshot));
    CHECK(snapshot.activeEks == 3);
    CHECK(snapshot.slotEks[0] == 2);
    CHECK(snapshot.slotEks[1] == 3);
}

void testPnExhaustionLocksAndRotationResets() {
    constexpr std::uint16_t said = 0x8001;
    auto clock = std::make_shared<ManualClock>(0);
    Pkmv2Engine ms(makeConfig(Role::Ms, clock,
                              std::make_shared<DeterministicRandom>(0x81), 4));
    Pkmv2Engine bs(makeConfig(Role::Bs, clock,
                              std::make_shared<DeterministicRandom>(0x82), 4));

    CHECK_OK(runHandshake(ms, bs, said));
    const Bytes payload(32, 0x33);

    int successful = 0;
    Status lastStatus;
    for (int i = 0; i < 10; ++i) {
        DataFrame frame = makeFrame(said, 0, Direction::Uplink);
        lastStatus = ms.protect(frame, payload);
        if (lastStatus.ok()) {
            ++successful;
        } else {
            break;
        }
    }
    CHECK(successful == 3);
    CHECK_CODE(lastStatus, Error::PnExhausted);

    SaSnapshot snapshot;
    CHECK_OK(ms.snapshot(said, snapshot));
    CHECK(snapshot.slotTxPn[0] == 4U);

    ControlMessage keyReply;
    CHECK_OK(rotateOnce(ms, bs, said, &keyReply));
    CHECK(keyReply.eks == 1);

    DataFrame afterRotation = makeFrame(said, 1, Direction::Uplink);
    CHECK_OK(ms.protect(afterRotation, payload));
    CHECK(afterRotation.wirePn == 0x80000001U);

    Bytes recovered;
    CHECK_OK(bs.unprotect(afterRotation, recovered));
    CHECK(recovered == payload);
}

void testWireDispatcherAndPipeline() {
    constexpr std::uint16_t said = 0x9001;
    auto clock = std::make_shared<ManualClock>(7);
    Pkmv2Engine ms(makeConfig(Role::Ms, clock,
                              std::make_shared<DeterministicRandom>(0x91)));
    Pkmv2Engine bs(makeConfig(Role::Bs, clock,
                              std::make_shared<DeterministicRandom>(0x92)));

    ControlMessage challenge;
    CHECK_OK(bs.startChallenge(said, challenge));

    Bytes challengeWire = encodeControlMessage(challenge);
    Bytes requestWire;
    ControlDispatcher msDispatcher(ms);
    CHECK_OK(msDispatcher.dispatch(challengeWire, requestWire));

    ControlMessage request;
    CHECK_OK(decodeControlMessage(requestWire, request));
    Bytes responseWire;
    ControlDispatcher bsDispatcher(bs);
    CHECK_OK(bsDispatcher.dispatch(encodeControlMessage(request), responseWire));

    ControlMessage response;
    CHECK_OK(decodeControlMessage(responseWire, response));
    Bytes noReplyWire;
    CHECK_OK(ControlDispatcher(ms).dispatch(responseWire, noReplyWire));
    CHECK(noReplyWire.empty());

    Bytes garbage(32, 0x7F);
    Bytes ignored;
    CHECK_CODE(ms.dispatchWire(garbage, ignored), Error::BadMagic);

    const Bytes payload = makeBytes("dispatcher and pipeline integration");
    DataFrame downlink = makeFrame(said, 0, Direction::Downlink);
    DataPipeline bsPipeline(bs);
    DataPipeline msPipeline(ms);
    CHECK_OK(bsPipeline.protect(downlink, payload));
    CHECK(downlink.wirePn == 1U);

    Bytes recovered;
    CHECK_OK(msPipeline.unprotect(downlink, recovered));
    CHECK(recovered == payload);
    CHECK_CODE(msPipeline.unprotect(downlink, recovered), Error::PnReplay);
}

}  // namespace

int main() {
    testCryptoPrimitives();
    testPnWindow();
    testHandshakeDataReplayAndTamper();
    testControlBindingAndOrder();
    testInvalidControlDoesNotPolluteEstablishedSa();
    testStrictOrderBeforeHandshake();
    testRotationOverlapAndExpiry();
    testRevokedEksCannotRevive();
    testPnExhaustionLocksAndRotationResets();
    testWireDispatcherAndPipeline();

    if (g_failures == 0) {
        std::cout << "All PKMv2 C++17 tests passed\n";
        return 0;
    }
    std::cerr << g_failures << " PKMv2 test check(s) failed\n";
    return 1;
}
