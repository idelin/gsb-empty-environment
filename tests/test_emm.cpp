#include "fixtures.hpp"
#include "test_framework.hpp"

#include "bissca/biss_messages.hpp"
#include "bissca/ca_host.hpp"

using namespace bissca;
using namespace bissca_test;

namespace {

const Bytes kEsw = fromHex("112233445566778899aabbccddeeff00");

CaHost makeHost() {
    ReceiverConfig cfg{fixtures::receiver(), fixtures::privateKey()};
    return CaHost(std::move(cfg), {0x0100});
}

Bytes makeEmm(const ReceiverIdentity& target, uint32_t seq, const Bytes& bitmap,
              const Bytes& esw, uint64_t rngSeed = 777) {
    Rng rng(rngSeed);
    return buildEmm(fixtures::publicKey(), target, seq, bitmap, esw, rng);
}

} // namespace

TEST_CASE("emm rsa-oaep unwrap installs session word") {
    CaHost host = makeHost();
    CHECK_FALSE(host.hasSessionKey());

    Bytes bitmap(16, 0x00); // no revoked receivers in this range
    Bytes emm = makeEmm(fixtures::receiver(), /*seq=*/1001, bitmap, kEsw);

    ParsedEmm parsed = parseEmm(emm);
    CHECK_EQ(parsed.seq, static_cast<uint32_t>(1001));
    CHECK_EQ(parsed.targetDigest.size(), static_cast<size_t>(32));
    CHECK_BYTES_EQ(parsed.targetDigest, fixtures::receiver().digest());
    CHECK_EQ(parsed.oaepCiphertext.size(), static_cast<size_t>(256));

    // Direct control-plane unwrap with the receiver private key.
    Bytes directEsw = rsaOaepDecrypt(fixtures::privateKey(), parsed.oaepCiphertext);
    CHECK_BYTES_EQ(directEsw, kEsw);

    EmmAcceptance accepted = host.processEmm(emm);
    CHECK_BYTES_EQ(accepted.esw, kEsw);
    CHECK(host.hasSessionKey());
    CHECK_BYTES_EQ(host.sessionEsw(), kEsw);
    CHECK_EQ(host.lastEmmSeq(), static_cast<uint32_t>(1001));
    CHECK_FALSE(host.receiverRevoked());
}

TEST_CASE("emm target digest mismatch is rejected") {
    CaHost host = makeHost();
    ReceiverIdentity other;
    other.id = fromHex("4f544845522d524356"); // "OTHER-RCV"
    other.index = 1;

    Bytes bitmap(16, 0x00);
    // The envelope is still sealed to OUR public key, but addresses another
    // receiver digest: the host must reject on the identity check.
    Bytes emm = makeEmm(other, /*seq=*/2, bitmap, kEsw);

    CHECK_THROWS_CODE(host.processEmm(emm), ErrorCode::EmmTargetMismatch);
    CHECK_FALSE(host.hasSessionKey());
    CHECK_FALSE(host.receiverRevoked());
}

TEST_CASE("emm revocation bitmap rejects revoked receiver") {
    CaHost host = makeHost();
    ReceiverIdentity me = fixtures::receiver();
    CHECK_EQ(me.index, static_cast<uint32_t>(7));

    Bytes bitmap(16, 0x00);
    bitmapSetBit(bitmap, me.index); // MSB-first bit for index 7 -> 0x01 in byte 0
    CHECK(bitmapBitSet(bitmap, 7));
    CHECK_FALSE(bitmapBitSet(bitmap, 6));
    CHECK_EQ(bitmap[0], static_cast<uint8_t>(0x01));

    Bytes emm = makeEmm(me, /*seq=*/3, bitmap, kEsw, 888);
    CHECK_THROWS_CODE(host.processEmm(emm), ErrorCode::ReceiverRevoked);
    CHECK(host.receiverRevoked());
    CHECK_FALSE(host.hasSessionKey()); // revoked EMM must not install ESW

    // Fail-closed latch blocks the rest of the control/data plane.
    CHECK_THROWS_CODE(host.processEcm(Bytes(148, 0x00)), ErrorCode::ReceiverRevoked);
    Bytes dummyPacket = ts::buildPacket(0x0100, /*tsc=*/0, /*cc=*/0, Bytes(184, 0x00));
    CHECK_THROWS_CODE(host.processPacket(dummyPacket), ErrorCode::ReceiverRevoked);
}

TEST_CASE("emm revocation of a different index does not revoke us") {
    CaHost host = makeHost();
    Bytes bitmap(16, 0x00);
    bitmapSetBit(bitmap, 3); // receiver index 3 is revoked; we are index 7
    CHECK(bitmapBitSet(bitmap, 3));
    CHECK_FALSE(bitmapBitSet(bitmap, 7));

    Bytes emm = makeEmm(fixtures::receiver(), /*seq=*/4, bitmap, kEsw, 999);
    EmmAcceptance accepted = host.processEmm(emm);
    CHECK_BYTES_EQ(accepted.esw, kEsw);
    CHECK_FALSE(host.receiverRevoked());
}

TEST_CASE("emm corrupt oaep ciphertext fails unwrap") {
    CaHost host = makeHost();
    Bytes bitmap(16, 0x00);
    Bytes emm = makeEmm(fixtures::receiver(), /*seq=*/5, bitmap, kEsw, 31337);
    ParsedEmm parsed = parseEmm(emm);
    parsed.oaepCiphertext[100] ^= 0xFF;

    // Rebuild a message with the corrupted ciphertext by splicing the EMM body.
    Bytes corrupted = emm;
    size_t ctOffset = 12 + 32 + 2 + bitmap.size();
    corrupted[ctOffset + 100] ^= 0xFF;
    CHECK_THROWS_CODE(host.processEmm(corrupted), ErrorCode::OaepDecodeFailed);
    (void)parsed;
}

TEST_CASE("emm malformed envelopes are rejected") {
    CaHost host = makeHost();
    Bytes bitmap(16, 0x00);
    Bytes emm = makeEmm(fixtures::receiver(), 6, bitmap, kEsw);

    Bytes badMagic = emm;
    badMagic[0] = 0x00;
    CHECK_THROWS_CODE(host.processEmm(badMagic), ErrorCode::BadMagic);

    Bytes badVersion = emm;
    badVersion[2] = 9;
    CHECK_THROWS_CODE(host.processEmm(badVersion), ErrorCode::BadVersion);

    CHECK_THROWS_CODE(host.processEmm(Bytes(10, 0x42)), ErrorCode::MessageTooShort);
    CHECK_THROWS_CODE(host.processEmm(Bytes(0)), ErrorCode::MessageTooShort);

    Bytes truncated = emm;
    truncated.resize(emm.size() - 5);
    CHECK_THROWS_CODE(host.processEmm(truncated), ErrorCode::LengthMismatch);
}
