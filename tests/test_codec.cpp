#include "test_framework.hpp"
#include "test_helpers.hpp"
#include "handshake_fixture.hpp"

#include "hdcp23/messages.hpp"
#include "hdcp23/srm.hpp"

using namespace hdcp23;
using namespace hdcp23_test;

HDCP_TEST(ake_init_uses_big_endian_fixed_layout) {
    AkeInit message;
    message.r_tx = 0x0102030405060708ULL;
    message.tx_caps = Capabilities{0x09, 0x0a, 0x0b};

    const ByteVector encoded = message.encode();
    CHECK_EQ(encoded, hex_bytes("0102030405060708090a0b"));
    CHECK_EQ(encoded.size(), 11U);

    const AkeInit decoded = AkeInit::decode(encoded);
    CHECK_EQ(decoded.r_tx, message.r_tx);
    CHECK_EQ(decoded.tx_caps, message.tx_caps);
}

HDCP_TEST(all_named_messages_round_trip) {
    const ReceiverId receiver_id = hex_array<5>("0011223344");
    CHECK_EQ(receiver_id_to_u64(receiver_id), 0x0011223344ULL);

    AkeSendCert cert_message;
    cert_message.receiver_id = receiver_id;
    cert_message.certificate.tbs = hex_bytes("aabbccdd");
    cert_message.certificate.signature = hex_bytes("0102030405");
    cert_message.r_rx = 0x5566778899aabbccULL;
    cert_message.rx_caps = Capabilities{0x02, 0x00, 0x03};
    const ByteVector cert_bytes = cert_message.encode();
    const AkeSendCert decoded_cert = AkeSendCert::decode(cert_bytes);
    CHECK_EQ(decoded_cert.receiver_id, receiver_id);
    CHECK_EQ(decoded_cert.certificate.tbs, cert_message.certificate.tbs);
    CHECK_EQ(decoded_cert.certificate.signature, cert_message.certificate.signature);
    CHECK_EQ(decoded_cert.r_rx, cert_message.r_rx);
    CHECK_EQ(decoded_cert.rx_caps, cert_message.rx_caps);
    CHECK_EQ(decoded_cert.encode(), cert_bytes);

    AkeNoStoredKm no_stored;
    no_stored.encrypted_km = hex_bytes("deadbeef00112233");
    const ByteVector no_stored_bytes = no_stored.encode();
    CHECK_EQ(no_stored_bytes, hex_bytes("00000008deadbeef00112233"));
    CHECK_EQ(AkeNoStoredKm::decode(no_stored_bytes).encrypted_km, no_stored.encrypted_km);

    AkeStoredKm stored;
    stored.e_kh_km = hex_array<16>("000102030405060708090a0b0c0d0e0f");
    stored.m = hex_array<16>("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
    CHECK_EQ(stored.encode().size(), 32U);
    CHECK_EQ(AkeStoredKm::decode(stored.encode()).e_kh_km, stored.e_kh_km);
    CHECK_EQ(AkeStoredKm::decode(stored.encode()).m, stored.m);

    AkeSendHPrime h_prime;
    h_prime.h_prime = hex_array<32>(
        "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    CHECK_EQ(AkeSendHPrime::decode(h_prime.encode()).h_prime, h_prime.h_prime);

    LcInit lc_init{0x1020304050607080ULL};
    CHECK_EQ(LcInit::decode(lc_init.encode()).r_n, lc_init.r_n);

    LcSendLPrime l_prime;
    l_prime.l_prime = hex_array<32>(
        "ffeeddccbbaa99887766554433221100ffeeddccbbaa99887766554433221100");
    CHECK_EQ(LcSendLPrime::decode(l_prime.encode()).l_prime, l_prime.l_prime);

    SkeSendEks ske;
    ske.e_ks = hex_array<16>("112233445566778899aabbccddeeff00");
    ske.r_iv = 0xabcdef0123456789ULL;
    const ByteVector ske_bytes = ske.encode();
    CHECK_EQ(ske_bytes, hex_bytes(
                            "112233445566778899aabbccddeeff00"
                            "abcdef0123456789"));
    const SkeSendEks decoded_ske = SkeSendEks::decode(ske_bytes);
    CHECK_EQ(decoded_ske.e_ks, ske.e_ks);
    CHECK_EQ(decoded_ske.r_iv, ske.r_iv);
}

HDCP_TEST(message_codec_rejects_truncation_and_trailing_bytes) {
    const ByteVector valid_init = AkeInit{0x123456789abcdef0ULL, Capabilities{1, 2, 3}}.encode();
    CHECK_THROWS_PROTOCOL(AkeInit::decode(ByteVector(valid_init.begin(), valid_init.end() - 1)));

    ByteVector trailing = valid_init;
    trailing.push_back(0x00);
    CHECK_THROWS_PROTOCOL(AkeInit::decode(trailing));

    CHECK_THROWS_PROTOCOL(AkeSendHPrime::decode(ByteVector(31, 0x01)));
    CHECK_THROWS_PROTOCOL(LcSendLPrime::decode(ByteVector(33, 0x02)));
    CHECK_THROWS_PROTOCOL(SkeSendEks::decode(ByteVector(23, 0x03)));
    CHECK_THROWS_PROTOCOL(AkeStoredKm::decode(ByteVector(31, 0x04)));

    AkeSendCert cert;
    cert.receiver_id = good_receiver_id();
    cert.certificate.tbs = ByteVector{1, 2};
    cert.certificate.signature = ByteVector{3};
    cert.r_rx = 1;
    cert.rx_caps = Capabilities{1, 2, 3};
    ByteVector cert_with_bad_nested_length = cert.encode();
    cert_with_bad_nested_length.insert(cert_with_bad_nested_length.begin() + 5, 0xff);
    CHECK_THROWS_PROTOCOL(AkeSendCert::decode(cert_with_bad_nested_length));
}

HDCP_TEST(srm_v2_header_and_multiple_vrl_generations_round_trip) {
    SrmMessage srm;
    srm.version = 0x2301;
    srm.vrls.push_back(SrmVrl{1, {receiver_id_from_u64(0x1111111111ULL),
                                  receiver_id_from_u64(0x2222222222ULL)}});
    srm.vrls.push_back(SrmVrl{2, {receiver_id_from_u64(0x3333333333ULL)}});
    srm.signature = ByteVector(32, 0x9a);

    const ByteVector raw = srm.encode();
    CHECK_EQ(raw[0], kSrmIdHdcp2);
    CHECK_EQ(raw[1], 0x23);
    CHECK_EQ(raw[2], 0x01);

    const SrmMessage decoded = SrmMessage::decode(raw);
    CHECK_EQ(decoded.srm_id, kSrmIdHdcp2);
    CHECK_EQ(decoded.version, 0x2301U);
    CHECK_EQ(decoded.vrls.size(), 2U);
    CHECK_EQ(decoded.vrls[0].generation, 1U);
    CHECK_EQ(decoded.vrls[0].receiver_ids.size(), 2U);
    CHECK_EQ(decoded.vrls[1].generation, 2U);
    CHECK_EQ(decoded.vrls[1].receiver_ids[0], receiver_id_from_u64(0x3333333333ULL));
    CHECK_EQ(decoded.signature, srm.signature);
    CHECK_EQ(decoded.encode(), raw);
}
