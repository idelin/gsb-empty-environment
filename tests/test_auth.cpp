#include "pana_test.hpp"

#include "pana/auth.hpp"
#include "pana/sha256.hpp"

using namespace pana;

namespace {

Bytes testMsk() { return fromHex("0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20"); }

PanaMessage signedPar(const Bytes& key) {
    PanaMessage message;
    message.type = MessageType::PanaAuthRequest;
    message.flags = FLAG_R;
    message.sessionId = 0xdeadbeefu;
    message.sequence = 5;
    message.avps.push_back(Avp::octetValue(AVP_CODE_EAP_PAYLOAD, Bytes{'E', 'A', 'P'}));
    message.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, 1));
    auth::attachAuth(message, key);
    return message;
}

}  // namespace

PANA_TEST(derive_auth_key_uses_rfc5191_seed_layout) {
    const Bytes msk = testMsk();
    const Bytes pacNonce(32, 0x11);
    const Bytes paaNonce(32, 0x22);
    const std::uint32_t sid = 0x12345678u;
    const std::uint32_t keyId = 0x00000007u;

    Bytes seed = pacNonce;
    seed.insert(seed.end(), paaNonce.begin(), paaNonce.end());
    writeBe32(seed, sid);
    writeBe32(seed, keyId);
    const Bytes expected = prfPlusHmacSha256(msk, seed, 32);

    const Bytes actual = auth::deriveAuthKey(msk, pacNonce, paaNonce, sid, keyId);
    PANA_CHECK_EQ(actual.size(), 32u);
    PANA_CHECK(constantTimeEqual(actual, expected));
}

PANA_TEST(derive_auth_key_rejects_empty_inputs) {
    const Bytes key(32, 0x01);
    PANA_CHECK_THROWS(auth::deriveAuthKey(Bytes{}, key, key, 1, 1), PanaException);
    PANA_CHECK_THROWS(auth::deriveAuthKey(key, Bytes{}, key, 1, 1), PanaException);
    PANA_CHECK_THROWS(auth::deriveAuthKey(key, key, Bytes{}, 1, 1), PanaException);
}

PANA_TEST(auth_attach_and_verify_roundtrip) {
    const Bytes key(32, 0x33);
    PanaMessage message;
    message.type = MessageType::PanaNotificationRequest;
    message.flags = FLAG_R | FLAG_P;
    message.sessionId = 9;
    message.sequence = 2;
    message.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, 1));

    PANA_CHECK(!message.hasAuth());
    auth::attachAuth(message, key);
    PANA_CHECK(message.hasAuth());
    PANA_CHECK_EQ(auth::authAvp(message)->value.size(), 32u);
    PANA_CHECK(auth::verifyAuth(message, key));

    // Verification survives a wire encode/decode round trip.
    const Bytes wire = message.encode();
    const PanaMessage decoded = decodeMessage(wire);
    PANA_CHECK(auth::verifyAuth(decoded, key));
}

PANA_TEST(auth_verify_fails_with_wrong_key) {
    const Bytes keyA(32, 0x44);
    const Bytes keyB(32, 0x55);
    const PanaMessage message = signedPar(keyA);
    PANA_CHECK(auth::verifyAuth(message, keyA));
    PANA_CHECK(!auth::verifyAuth(message, keyB));
}

PANA_TEST(auth_verify_fails_when_auth_absent_or_truncated) {
    const Bytes key(32, 0x66);
    PanaMessage noAuth;
    noAuth.type = MessageType::PanaAuthAnswer;
    noAuth.flags = 0;
    noAuth.sessionId = 1;
    noAuth.sequence = 1;
    PANA_CHECK(!auth::verifyAuth(noAuth, key));

    PanaMessage truncated;
    truncated.type = MessageType::PanaAuthAnswer;
    truncated.flags = 0;
    truncated.sessionId = 1;
    truncated.sequence = 1;
    truncated.avps.push_back(Avp::octetValue(AVP_CODE_AUTH, Bytes(16, 0x00)));
    PANA_CHECK(!auth::verifyAuth(truncated, key));
}

PANA_TEST(auth_detects_tampered_header_and_avp_bytes) {
    const Bytes key(32, 0x77);
    const PanaMessage signedMsg = signedPar(key);
    const Bytes wire = signedMsg.encode();

    // Tamper a header Sequence Number byte (offset 15).
    Bytes tamperedHeader = wire;
    tamperedHeader[15] ^= 0x01;
    const PanaMessage decodedHeader = decodeMessage(tamperedHeader);
    PANA_CHECK(!auth::verifyAuth(decodedHeader, key));

    // Tamper an EAP-Payload value byte. Locate the EAP AVP: first AVP starts
    // at offset 16; code(4)+flags(1)+reserved(1)+len(2)+value(3) => value at 24.
    Bytes tamperedAvp = wire;
    PANA_CHECK_EQ(readBe32(tamperedAvp.data() + 16), AVP_CODE_EAP_PAYLOAD);
    tamperedAvp[24] ^= 0xFF;
    const PanaMessage decodedAvp = decodeMessage(tamperedAvp);
    PANA_CHECK(!auth::verifyAuth(decodedAvp, key));

    // Tamper the AUTH MAC value itself (AUTH is the last AVP).
    Bytes tamperedMac = wire;
    const PanaMessage original = decodeMessage(wire);
    const Avp* auth = auth::authAvp(original);
    PANA_CHECK(auth != nullptr);
    // AUTH AVP header is 8 bytes + 32 value; find its start by scanning from
    // the end: total length - (8 + 32) (AUTH is last and exactly aligned).
    const std::size_t authStart = wire.size() - 40;
    PANA_CHECK_EQ(readBe32(wire.data() + authStart), AVP_CODE_AUTH);
    tamperedMac[authStart + 8] ^= 0x01;
    const PanaMessage decodedMac = decodeMessage(tamperedMac);
    PANA_CHECK(!auth::verifyAuth(decodedMac, key));
}

PANA_TEST(auth_mac_binds_sequence_and_session) {
    const Bytes key(32, 0x88);
    PanaMessage a = signedPar(key);
    PanaMessage b = a;
    b.sequence = a.sequence + 1;
    auth::attachAuth(b, key);
    PANA_CHECK(!constantTimeEqual(auth::authAvp(a)->value, auth::authAvp(b)->value));

    PanaMessage c = a;
    c.sessionId = a.sessionId + 1;
    auth::attachAuth(c, key);
    PANA_CHECK(!constantTimeEqual(auth::authAvp(a)->value, auth::authAvp(c)->value));
}

PANA_TEST(auth_canonical_bytes_zero_auth_value) {
    const Bytes key(32, 0x99);
    const PanaMessage message = signedPar(key);
    const Bytes canonical = auth::canonicalAuthenticatedBytes(message);
    // The placeholder AUTH value region (last 32 bytes of the canonical wire,
    // AUTH being the final AVP) must be all zero.
    PANA_CHECK_EQ(canonical.size(), message.encode().size());
    for (std::size_t i = canonical.size() - 32; i < canonical.size(); ++i) {
        PANA_CHECK_EQ(canonical[i], Byte{0x00});
    }
    // The MAC is HMAC over those canonical bytes.
    PANA_CHECK(constantTimeEqual(auth::computeMac(message, key),
                                 hmacSha256(key, canonical)));
}
