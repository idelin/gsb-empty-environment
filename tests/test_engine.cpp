#include <limits>

#include "bacnet/clause24/aes128.hpp"
#include "bacnet/clause24/engine.hpp"

#include "test_framework.hpp"

using namespace bacnet::clause24;

namespace {

struct FakeClock {
    std::uint32_t t = 1'700'000'000u;
    std::uint32_t operator()() const { return t; }
    void advance(std::uint32_t seconds) { t += seconds; }
};

KeySet makeKey(std::uint16_t identifier, Byte seed) {
    KeySet key;
    key.keyIdentifier = identifier;
    for (unsigned i = 0; i < 16; ++i) key.aesKey[i] = static_cast<Byte>(seed + i);
    for (unsigned i = 0; i < 32; ++i) key.hmacKey[i] = static_cast<Byte>(seed + 0x40 + i);
    return key;
}

struct Harness {
    FakeClock clock;
    EngineConfig cfg;
    KeyRing ring;
    SecurityEngine engine;

    explicit Harness(EngineConfig config = EngineConfig{})
        : clock{},
          cfg(config),
          ring([this]() -> std::uint32_t { return clock.t; }),
          engine(ring, [this]() -> std::uint32_t { return clock.t; }, cfg) {}

    void install(std::uint8_t revision = 1, std::uint16_t keyId = 1, Byte seed = 0x10) {
        CHECK(ring.installInitial(revision, makeKey(keyId, seed)).ok());
    }

    SealRequest baseRequest(std::uint32_t messageId) {
        SealRequest request;
        request.keyRevision = 1;
        request.keyIdentifier = 1;
        request.sourceDeviceInstance = 1001;
        request.messageId = messageId;
        request.timestamp = clock.t;
        request.encrypt = true;
        request.authenticate = true;
        request.payload = Bytes{0x10, 0x01, 0x02, 0x03, 0x04};
        return request;
    }

    Bytes sealOrFail(SealRequest& request) {
        Result<Bytes> result = engine.seal(request);
        CHECK(result.ok());
        return result.take();
    }
};

} // namespace

TEST_CASE("engine authenticated plaintext roundtrip with addresses and replay") {
    Harness h;
    h.install();

    SealRequest request;
    request.keyRevision = 1;
    request.keyIdentifier = 1;
    request.sourceDeviceInstance = 1001;
    request.messageId = 1;
    request.timestamp = h.clock.t;
    request.destination.network = 0x0001;
    request.destination.mac = {0x02, 0x03, 0x04, 0x05, 0x06, 0x07};
    request.source.network = 0x0002;
    request.source.mac = {0xAA, 0xBB};
    request.payload = Bytes{0x10, 0x00, 0x05, 0x01, 0x00};
    request.encrypt = false;
    request.authenticate = true;

    Bytes frame = h.sealOrFail(request);
    CHECK_EQ(static_cast<unsigned>(frame[0]), 0x4Cu); // auth|dest|src

    Result<OpenResult> opened = h.engine.open(ByteView(frame));
    CHECK(opened.ok());
    OpenResult result = opened.take();
    CHECK(result.authenticated);
    CHECK_FALSE(result.encrypted);
    CHECK_FALSE(result.decrypted);
    CHECK(result.payload == request.payload);
    CHECK_EQ(result.header.sourceDeviceInstance, 1001u);
    CHECK_EQ(result.header.messageId, 1u);
    CHECK_EQ(result.header.timestamp, h.clock.t);
    CHECK_EQ(result.header.destination.network, 1u);
    CHECK_EQ(result.header.destination.mac, request.destination.mac);
    CHECK_EQ(result.header.source.network, 2u);
    CHECK_EQ(result.header.source.mac, request.source.mac);

    CHECK_EQ(h.engine.open(ByteView(frame)).error(), Error::MessageIdDuplicate);
}

TEST_CASE("engine encrypted envelope roundtrips across padding lengths") {
    Harness h;
    h.install();

    for (std::uint32_t index = 0; index < 5; ++index) {
        SealRequest request = h.baseRequest(10 + index);
        request.payload = Bytes((index + 1) * 7, static_cast<Byte>(index + 1));
        Bytes frame = h.sealOrFail(request);

        ParsedWrapper parsed = parseWrapper(ByteView(frame)).take();
        CHECK(parsed.header.control.payloadEncrypted);
        CHECK(parsed.header.control.authenticationIncluded);
        CHECK_EQ(parsed.body.size(), (((index + 1) * 7) / 16 + 1) * 16);

        Result<OpenResult> opened = h.engine.open(ByteView(frame));
        CHECK(opened.ok());
        OpenResult result = opened.take();
        CHECK(result.encrypted);
        CHECK(result.decrypted);
        CHECK(result.authenticated);
        CHECK(result.payload == request.payload);
    }
}

TEST_CASE("engine accepts out-of-order window packets and rejects old ones") {
    Harness h;
    h.install();

    auto plainFrame = [&](std::uint32_t id) {
        SealRequest request = h.baseRequest(id);
        request.encrypt = false;
        request.payload = Bytes{static_cast<Byte>(id & 0xFFu)};
        return h.sealOrFail(request);
    };

    Bytes frame2 = plainFrame(2);
    Bytes frame1 = plainFrame(1);
    CHECK(h.engine.open(ByteView(frame2)).ok());
    CHECK(h.engine.open(ByteView(frame1)).ok()); // late but inside window
    CHECK_EQ(h.engine.open(ByteView(frame2)).error(), Error::MessageIdDuplicate);

    Harness oldH;
    oldH.install();
    auto explicitPlain = [&](std::uint32_t id) {
        SealRequest request = oldH.baseRequest(id);
        request.encrypt = false;
        request.sourceDeviceInstance = 4242;
        request.payload = Bytes{static_cast<Byte>(id & 0xFFu)};
        return oldH.sealOrFail(request);
    };
    Bytes highFrame = explicitPlain(100);
    Bytes oldFrame = explicitPlain(30); // delta 70 below the 64-position window
    CHECK(oldH.engine.open(ByteView(highFrame)).ok());
    CHECK_EQ(oldH.engine.open(ByteView(oldFrame)).error(), Error::MessageIdTooOld);
}

TEST_CASE("engine rejects tampered header ciphertext and signature") {
    Harness h;
    h.install();

    SealRequest request = h.baseRequest(77);
    request.payload = Bytes(40, 0x2B);
    Bytes frame = h.sealOrFail(request);

    Bytes tamperedCipher = frame;
    tamperedCipher[tamperedCipher.size() - kSignatureLength - 1] ^= 0x01;
    CHECK_EQ(h.engine.open(ByteView(tamperedCipher)).error(),
             Error::AuthenticationFailed);

    Bytes tamperedTimestamp = frame;
    tamperedTimestamp[12] ^= 0x80;
    CHECK_EQ(h.engine.open(ByteView(tamperedTimestamp)).error(),
             Error::AuthenticationFailed);

    Bytes tamperedSignature = frame;
    tamperedSignature.back() ^= 0xFF;
    CHECK_EQ(h.engine.open(ByteView(tamperedSignature)).error(),
             Error::AuthenticationFailed);

    // Failed authentications must not consume replay state.
    CHECK(h.engine.open(ByteView(frame)).ok());
    CHECK_EQ(h.engine.open(ByteView(frame)).error(), Error::MessageIdDuplicate);
}

TEST_CASE("engine rejects MAC-valid bad padding and misaligned ciphertext") {
    Harness h;
    h.install();
    const KeySet* key = h.ring.find(1, 1).key;
    CHECK(key != nullptr);

    auto signedCipherFrame = [&](std::uint32_t messageId, const Bytes& ciphertext) {
        WrapperHeader header;
        header.control = Control::make(true, true, false, false, false, false);
        header.keyRevision = 1;
        header.keyIdentifier = 1;
        header.sourceDeviceInstance = 1001;
        header.messageId = messageId;
        header.timestamp = h.clock.t;
        return encodeWrapper(header, ByteView(ciphertext), &key->hmacKey).take();
    };

    // 32 bytes of CBC ciphertext decrypting to a block with pad byte 0x00.
    WrapperHeader ivHeader;
    ivHeader.keyRevision = 1;
    ivHeader.keyIdentifier = 1;
    ivHeader.sourceDeviceInstance = 1001;
    ivHeader.messageId = 500;
    ivHeader.timestamp = h.clock.t;
    std::array<Byte, 16> iv = deriveWrapperIv(key->aesKey, 1, 1, 1001, 500, h.clock.t);
    Aes128 cipher(key->aesKey);
    Bytes badPadding(32, 0x41);
    badPadding[31] = 0x00;
    Bytes badCipher = cbcEncryptBlocks(cipher, iv, ByteView(badPadding));
    CHECK_EQ(h.engine.open(ByteView(signedCipherFrame(500, badCipher))).error(),
             Error::PaddingInvalid);

    // Pad length 2 but the preceding padding byte is inconsistent.
    iv = deriveWrapperIv(key->aesKey, 1, 1, 1001, 501, h.clock.t);
    Bytes mismatchedPadding(32, 0x41);
    mismatchedPadding[30] = 0x01;
    mismatchedPadding[31] = 0x02;
    Bytes mismatchedCipher = cbcEncryptBlocks(cipher, iv, ByteView(mismatchedPadding));
    CHECK_EQ(h.engine.open(ByteView(signedCipherFrame(501, mismatchedCipher))).error(),
             Error::PaddingInvalid);

    // Ciphertext length not a multiple of 16, with a valid signature.
    Bytes oddBody(17, 0xAB);
    CHECK_EQ(h.engine.open(ByteView(signedCipherFrame(502, oddBody))).error(),
             Error::PaddingInvalid);
}

TEST_CASE("engine rejects illegal control combos and enforces authentication policy") {
    Harness h;
    h.install();

    WrapperHeader encryptedNoAuth;
    encryptedNoAuth.control = Control::fromByte(kControlPayloadEncrypted);
    encryptedNoAuth.keyRevision = 1;
    encryptedNoAuth.keyIdentifier = 1;
    encryptedNoAuth.sourceDeviceInstance = 1001;
    encryptedNoAuth.messageId = 600;
    encryptedNoAuth.timestamp = h.clock.t;
    Bytes f1 = encodeWrapper(encryptedNoAuth, Bytes(16, 0x00), nullptr).take();
    CHECK_EQ(h.engine.open(ByteView(f1)).error(),
             Error::EncryptedWithoutAuthentication);

    WrapperHeader doNotDecryptPlain;
    doNotDecryptPlain.control = Control::fromByte(kControlDoNotDecrypt);
    doNotDecryptPlain.keyRevision = 1;
    doNotDecryptPlain.keyIdentifier = 1;
    doNotDecryptPlain.sourceDeviceInstance = 1001;
    doNotDecryptPlain.messageId = 601;
    doNotDecryptPlain.timestamp = h.clock.t;
    Bytes f2 = encodeWrapper(doNotDecryptPlain, Bytes{1, 2, 3}, nullptr).take();
    CHECK_EQ(h.engine.open(ByteView(f2)).error(),
             Error::IllegalControlCombination);

    WrapperHeader unsignedPlain;
    unsignedPlain.control = Control::fromByte(0x00);
    unsignedPlain.keyRevision = 1;
    unsignedPlain.keyIdentifier = 1;
    unsignedPlain.sourceDeviceInstance = 1001;
    unsignedPlain.messageId = 602;
    unsignedPlain.timestamp = h.clock.t;
    Bytes unsignedPayload = Bytes{0x0A, 0x0B, 0x0C};
    Bytes f3 = encodeWrapper(unsignedPlain, ByteView(unsignedPayload), nullptr).take();
    CHECK_EQ(h.engine.open(ByteView(f3)).error(), Error::AuthenticationRequired);

    // A policy that permits unsigned frames still validates the replay window.
    EngineConfig relaxed;
    relaxed.requireAuthentication = false;
    Harness relaxedHarness(relaxed);
    relaxedHarness.install();
    Result<OpenResult> opened = relaxedHarness.engine.open(ByteView(f3));
    CHECK(opened.ok());
    CHECK(opened.value().payload == unsignedPayload);
    CHECK_EQ(relaxedHarness.engine.open(ByteView(f3)).error(),
             Error::MessageIdDuplicate);
}

TEST_CASE("engine enforces bidirectional timestamp drift window") {
    EngineConfig config;
    config.clockSkewSeconds = 10;
    Harness h(config);
    h.install();

    auto frameAt = [&](std::uint32_t timestamp, std::uint32_t id) {
        SealRequest request = h.baseRequest(id);
        request.encrypt = false;
        request.timestamp = timestamp;
        request.payload = Bytes{static_cast<Byte>(id & 0xFFu)};
        return h.sealOrFail(request);
    };

    CHECK(h.engine.open(ByteView(frameAt(h.clock.t, 1))).ok());
    CHECK(h.engine.open(ByteView(frameAt(h.clock.t + 10, 2))).ok());
    CHECK_EQ(h.engine.open(ByteView(frameAt(h.clock.t + 11, 3))).error(),
             Error::TimestampOutOfWindow);
    CHECK_EQ(h.engine.open(ByteView(frameAt(h.clock.t - 11, 4))).error(),
             Error::TimestampOutOfWindow);
    CHECK(h.engine.open(ByteView(frameAt(h.clock.t - 10, 5))).ok());
}

TEST_CASE("engine key rotation grace expiry and anti-downgrade") {
    EngineConfig config;
    config.clockSkewSeconds = 1'000'000;
    Harness h(config);
    h.install(1, 1, 0x10);

    SealRequest oldRequest1 = h.baseRequest(1);
    oldRequest1.sourceDeviceInstance = 2001;
    Bytes oldFrame1 = h.sealOrFail(oldRequest1);
    SealRequest oldRequest2 = h.baseRequest(2);
    oldRequest2.sourceDeviceInstance = 2001;
    Bytes oldFrame2 = h.sealOrFail(oldRequest2);
    CHECK(h.engine.open(ByteView(oldFrame1)).ok());

    h.clock.advance(10);
    CHECK(h.ring.rotate(2, makeKey(2, 0x20), 300).ok());

    Result<OpenResult> legacyOpen = h.engine.open(ByteView(oldFrame2));
    CHECK(legacyOpen.ok());
    CHECK(legacyOpen.value().usedLegacyKey);

    // Replay state is shared across key lookups within the same domain.
    CHECK_EQ(h.engine.open(ByteView(oldFrame1)).error(), Error::MessageIdDuplicate);

    SealRequest newRequest = h.baseRequest(1);
    newRequest.keyRevision = 2;
    newRequest.keyIdentifier = 2;
    newRequest.sourceDeviceInstance = 2001;
    newRequest.timestamp = h.clock.t;
    Bytes newFrame = h.sealOrFail(newRequest);
    Result<OpenResult> newOpen = h.engine.open(ByteView(newFrame));
    CHECK(newOpen.ok());
    CHECK_FALSE(newOpen.value().usedLegacyKey);

    // While the old revision is still in grace, sealing under it is refused
    // as a send-side downgrade (receive still accepts the captured frame).
    SealRequest staleRequest = oldRequest1;
    staleRequest.messageId = 99;
    CHECK_EQ(h.engine.seal(staleRequest).error(), Error::KeyDowngrade);

    // Ring-level downgrade installation is refused.
    CHECK_EQ(h.ring.rotate(1, makeKey(9, 0x90), 10).error(), Error::KeyDowngrade);

    h.clock.advance(300); // reach the grace deadline exactly
    CHECK_EQ(h.engine.open(ByteView(oldFrame2)).error(),
             Error::KeyRevisionRevoked);
    // After permanent revocation, sealing under the old revision reports
    // revoked rather than merely legacy.
    CHECK_EQ(h.engine.seal(staleRequest).error(), Error::KeyRevisionRevoked);

    // Current generation keeps working.
    SealRequest newRequest2 = newRequest;
    newRequest2.messageId = 2;
    CHECK(h.engine.open(ByteView(h.sealOrFail(newRequest2))).ok());
}

TEST_CASE("engine message id exhaustion blocks wrap and key rotation recovers") {
    Harness h;
    h.install(1, 1, 0x10);
    const ReplayKey domain{3003, 1};
    h.engine.messageIds().seed(domain, std::numeric_limits<std::uint32_t>::max() - 1);

    SealRequest request = h.baseRequest(0); // 0 => allocator
    request.sourceDeviceInstance = 3003;

    Result<Bytes> ceilingNear = h.engine.seal(request);
    CHECK(ceilingNear.ok());
    ParsedWrapper nearParsed = parseWrapper(ByteView(ceilingNear.value())).take();
    CHECK_EQ(nearParsed.header.messageId,
             std::numeric_limits<std::uint32_t>::max() - 1);

    Result<Bytes> ceilingMax = h.engine.seal(request);
    CHECK(ceilingMax.ok());
    ParsedWrapper maxParsed = parseWrapper(ByteView(ceilingMax.value())).take();
    CHECK_EQ(maxParsed.header.messageId, std::numeric_limits<std::uint32_t>::max());

    CHECK_EQ(h.engine.seal(request).error(), Error::MessageIdExhausted);

    CHECK(h.engine.open(ByteView(ceilingNear.value())).ok());
    CHECK(h.engine.open(ByteView(ceilingMax.value())).ok());
    ReplayWindow* window = h.engine.replayCache().window(domain);
    CHECK(window != nullptr);
    CHECK(window->exhausted());
    CHECK_EQ(h.engine.open(ByteView(ceilingMax.value())).error(),
             Error::MessageIdDuplicate);

    // A wrapped low-id packet, correctly signed under the old revision, is
    // blocked by the exhaustion latch.
    const KeySet* key = h.ring.find(1, 1).key;
    WrapperHeader wrapHeader;
    wrapHeader.control = Control::make(true, true, false, false, false, false);
    wrapHeader.keyRevision = 1;
    wrapHeader.keyIdentifier = 1;
    wrapHeader.sourceDeviceInstance = 3003;
    wrapHeader.messageId = 1;
    wrapHeader.timestamp = h.clock.t;
    std::array<Byte, 16> wrapIv = deriveWrapperIv(key->aesKey, 1, 1, 3003, 1, h.clock.t);
    Bytes wrapCipher = aes128CbcEncrypt(key->aesKey, wrapIv, ByteView(Bytes(8, 0x02)));
    Bytes wrapFrame = encodeWrapper(wrapHeader, ByteView(wrapCipher), &key->hmacKey).take();
    CHECK_EQ(h.engine.open(ByteView(wrapFrame)).error(),
             Error::MessageIdWrapBlocked);

    // Mandatory key rotation opens a fresh (source, revision) replay domain.
    CHECK(h.ring.rotate(2, makeKey(1, 0x20), 600).ok());
    SealRequest rotated = request;
    rotated.keyRevision = 2;
    Result<Bytes> rotatedFrame = h.engine.seal(rotated);
    CHECK(rotatedFrame.ok());
    CHECK(h.engine.open(ByteView(rotatedFrame.value())).ok());
}

TEST_CASE("engine do-not-decrypt returns authenticated ciphertext untouched") {
    Harness h;
    h.install();

    SealRequest request = h.baseRequest(4242);
    request.doNotDecrypt = true;
    request.payload = Bytes{'s', 'e', 'c', 'r', 'e', 't', '-', 'n', 'p', 'd', 'u'};
    Bytes frame = h.sealOrFail(request);

    ParsedWrapper parsed = parseWrapper(ByteView(frame)).take();
    CHECK(parsed.header.control.doNotDecrypt);

    Result<OpenResult> opened = h.engine.open(ByteView(frame));
    CHECK(opened.ok());
    OpenResult result = opened.take();
    CHECK(result.encrypted);
    CHECK_FALSE(result.decrypted);
    CHECK(result.authenticated);
    CHECK(result.payload == parsed.body);
    CHECK(result.payload != request.payload);
}

TEST_CASE("engine reports unknown key and revoked revision") {
    Harness h;
    KeySet keyOne = makeKey(1, 0x10);
    CHECK(h.ring.installInitial(1, keyOne).ok());

    WrapperHeader unknownHeader;
    unknownHeader.control = Control::make(false, true, false, false, false, false);
    unknownHeader.keyRevision = 9;
    unknownHeader.keyIdentifier = 1;
    unknownHeader.sourceDeviceInstance = 1;
    unknownHeader.messageId = 1;
    unknownHeader.timestamp = h.clock.t;
    KeySet arbitrary = makeKey(1, 0x77);
    Bytes unknownFrame =
        encodeWrapper(unknownHeader, ByteView(Bytes{1}), &arbitrary.hmacKey).take();
    CHECK_EQ(h.engine.open(ByteView(unknownFrame)).error(), Error::UnknownKey);

    WrapperHeader oldHeader = unknownHeader;
    oldHeader.keyRevision = 1;
    oldHeader.messageId = 2;
    Bytes oldFrame =
        encodeWrapper(oldHeader, ByteView(Bytes{1}), &keyOne.hmacKey).take();
    CHECK(h.engine.open(ByteView(oldFrame)).ok());

    CHECK(h.ring.rotate(2, makeKey(2, 0x22), 10).ok());
    h.clock.advance(11);
    CHECK_EQ(h.engine.open(ByteView(oldFrame)).error(), Error::KeyRevisionRevoked);
}

TEST_CASE("engine uses injected clock for automatic timestamps") {
    Harness h;
    h.install();

    SealRequest request;
    request.keyRevision = 1;
    request.keyIdentifier = 1;
    request.sourceDeviceInstance = 77;
    request.messageId = 1;
    request.timestamp = 0; // auto
    request.encrypt = false;
    request.authenticate = true;
    request.payload = Bytes{0x01};

    Bytes frame = h.sealOrFail(request);
    ParsedWrapper parsed = parseWrapper(ByteView(frame)).take();
    CHECK_EQ(parsed.header.timestamp, h.clock.t);
    CHECK(h.engine.open(ByteView(frame)).ok());
}
