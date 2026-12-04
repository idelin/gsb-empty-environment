#include "test_framework.hpp"

#include <string>

using namespace krb_fast;

namespace {

Bytes fromHex(const std::string& hex) {
    Bytes out;
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        auto nibble = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            return c - 'A' + 10;
        };
        out.push_back(static_cast<std::uint8_t>((nibble(hex[i]) << 4) | nibble(hex[i + 1])));
    }
    return out;
}

Bytes patternData(std::size_t length) {
    Bytes data(length);
    for (std::size_t i = 0; i < length; ++i) data[i] = static_cast<std::uint8_t>((i * 7 + 3) & 0xFF);
    return data;
}

}  // namespace

KF_TEST(crypto_sha1_known_answers) {
    CHECK(toHex(SoftwareCrypto::sha1(ByteSpan(Bytes{}))) ==
          "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    CHECK(toHex(SoftwareCrypto::sha1(ByteSpan(bytesFromString("abc")))) ==
          "a9993e364706816aba3e25717850c26c9cd0d89d");
    const std::string two_block =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK(toHex(SoftwareCrypto::sha1(ByteSpan(bytesFromString(two_block)))) ==
          "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
}

KF_TEST(crypto_hmac_sha1_rfc2202_vectors) {
    Bytes key1(20, 0x0b);
    CHECK(toHex(SoftwareCrypto::hmacSha1(ByteSpan(key1),
                                         ByteSpan(bytesFromString("Hi There")))) ==
          "b617318655057264e28bc0b6fb378c8ef146be00");
    CHECK(toHex(SoftwareCrypto::hmacSha1(ByteSpan(bytesFromString("Jefe")),
                                         ByteSpan(bytesFromString("what do ya want for nothing?")))) ==
          "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79");
}

KF_TEST(crypto_aes_fips197_block_vectors) {
    Bytes key128 = fromHex("000102030405060708090a0b0c0d0e0f");
    Bytes plain = fromHex("00112233445566778899aabbccddeeff");
    Bytes cipher(16);
    SoftwareCrypto::aes128EncryptBlock(key128.data(), plain.data(), cipher.data());
    CHECK(toHex(cipher) == "69c4e0d86a7b0430d8cdb78070b4c55a");
    Bytes recovered(16);
    SoftwareCrypto::aes128DecryptBlock(key128.data(), cipher.data(), recovered.data());
    CHECK(toHex(recovered) == "00112233445566778899aabbccddeeff");

    Bytes key256 = fromHex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    SoftwareCrypto::aes256EncryptBlock(key256.data(), plain.data(), cipher.data());
    CHECK(toHex(cipher) == "8ea2b7ca516745bfeafc49904b496089");
    SoftwareCrypto::aes256DecryptBlock(key256.data(), cipher.data(), recovered.data());
    CHECK(toHex(recovered) == "00112233445566778899aabbccddeeff");
}

KF_TEST(crypto_aes_cts_matches_independent_vectors) {
    Bytes key = fromHex("2b7e151628aed2a6abf7158809cf4f3c");
    struct Vector { std::size_t length; const char* expected; };
    const Vector vectors[] = {
        {16, "f62b909bc6d610f195f04af12586fcc4"},
        {17, "838847baf1b8344552d09d66697232a4f6"},
        {20, "b77bc422d03c824d3e42cf24a9e7db0df62b909b"},
        {31, "48836cedb1c40a800d45bdb8ed106b65f62b909bc6d610f195f04af12586fc"},
        {32, "f62b909bc6d610f195f04af12586fcc471d77da0336ac900a0e6cb3f096fc517"},
        {33, "f62b909bc6d610f195f04af12586fcc45aa65253fe27e93b56c4019af0b0c16071"},
        {48, "f62b909bc6d610f195f04af12586fcc471d77da0336ac900a0e6cb3f096fc517"
             "1a99ff35b0a29609920edd8798402bac"},
    };
    for (const Vector& vector : vectors) {
        Bytes data = patternData(vector.length);
        Bytes ct = SoftwareCrypto::aesCtsEncrypt(kEtypeAes128CtsHmacSha196,
                                                  ByteSpan(key), ByteSpan(data));
        CHECK_EQ(ct.size(), vector.length);
        CHECK(toHex(ct) == vector.expected);
        Bytes pt = SoftwareCrypto::aesCtsDecrypt(kEtypeAes128CtsHmacSha196,
                                                 ByteSpan(key), ByteSpan(ct));
        CHECK(pt == data);
    }
}

KF_TEST(crypto_cts_roundtrips_all_lengths_and_aes256) {
    Bytes key128 = fromHex("000102030405060708090a0b0c0d0e0f");
    Bytes key256 = fromHex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    for (std::size_t length = 16; length <= 80; ++length) {
        Bytes data = patternData(length);
        Bytes ct128 = SoftwareCrypto::aesCtsEncrypt(17, ByteSpan(key128), ByteSpan(data));
        CHECK(SoftwareCrypto::aesCtsDecrypt(17, ByteSpan(key128), ByteSpan(ct128)) == data);
        Bytes ct256 = SoftwareCrypto::aesCtsEncrypt(18, ByteSpan(key256), ByteSpan(data));
        CHECK(SoftwareCrypto::aesCtsDecrypt(18, ByteSpan(key256), ByteSpan(ct256)) == data);
    }
}

KF_TEST(crypto_checksum_usage_separation_and_vector) {
    SoftwareCrypto engine;
    Key key{18, Bytes(32, 0xAA)};
    Bytes body = fromHex("3006020105");
    Bytes mac50;
    CryptoStatus status = engine.checksum(kCksumHmacSha196Aes256, key,
                                          KeyUsage::FastReqChecksum, ByteSpan(body), mac50);
    CHECK(status.ok);
    CHECK_EQ(mac50.size(), 12u);
    CHECK(toHex(mac50) == "4cf51782320f504a662321be");

    Bytes mac53;
    status = engine.checksum(kCksumHmacSha196Aes256, key, KeyUsage::FastFinished,
                             ByteSpan(body), mac53);
    CHECK(status.ok);
    CHECK(!constantTimeEqual(ByteSpan(mac50), ByteSpan(mac53)));

    Bytes mac50_again;
    engine.checksum(kCksumHmacSha196Aes256, key, KeyUsage::FastReqChecksum,
                    ByteSpan(body), mac50_again);
    CHECK(constantTimeEqual(ByteSpan(mac50), ByteSpan(mac50_again)));

    // Wrong cksum/key pairing is rejected.
    Bytes bad;
    CHECK(!engine.checksum(kCksumHmacSha196Aes128, key, KeyUsage::FastReqChecksum,
                           ByteSpan(body), bad).ok);
}

KF_TEST(crypto_aes_seal_open_and_tamper_detection) {
    SoftwareCrypto engine;
    Key key{18, fromHex("0102030405060708090a0b0c0d0e0f10"
                         "1112131415161718191a1b1c1d1e1f20")};
    Bytes plaintext = bytesFromString("KrbFastReq inner DER payload for sealing");
    Bytes cipher;
    CHECK(engine.aesEncrypt(key, KeyUsage::FastEncReq, ByteSpan(plaintext), cipher).ok);
    CHECK(cipher.size() == 16 + plaintext.size() + 12);

    Bytes opened;
    CHECK(engine.aesDecrypt(key, KeyUsage::FastEncReq, ByteSpan(cipher), opened).ok);
    CHECK(opened == plaintext);

    // Wrong usage must fail the integrated MAC.
    Bytes wrong_usage;
    CHECK(!engine.aesDecrypt(key, KeyUsage::FastEncRep, ByteSpan(cipher), wrong_usage).ok);

    // Flip a ciphertext byte -> decryption or MAC verification fails.
    Bytes tampered = cipher;
    if (cipher.size() > 10) {
        tampered[10] ^= 0x01;
        Bytes out;
        CHECK(!engine.aesDecrypt(key, KeyUsage::FastEncReq, ByteSpan(tampered), out).ok);
    } else {
        CHECK(false);
    }
}

KF_TEST(crypto_cf2_matches_independent_prf_vector) {
    SoftwareCrypto engine;
    Key k1{18, Bytes(32, 0x11)};
    Key k2{18, Bytes(32, 0x22)};
    Key out;
    CryptoStatus status = engine.cf2(k1, ByteSpan(bytesFromString("subkeyarmor")),
                                      k2, ByteSpan(bytesFromString("ticketarmor")),
                                      18, out);
    CHECK(status.ok);
    CHECK_EQ(out.etype, 18);
    CHECK_EQ(out.material.size(), 32u);
    CHECK(toHex(out.material) ==
          "764fd5dad8492b046b2e4077899e9624d61188663ddea20f1de0ee3efbd8dced");

    Key s{17, Bytes(16, 0x33)};
    Key b{17, Bytes(16, 0x44)};
    Key reply;
    status = engine.cf2(s, ByteSpan(bytesFromString("strengthenkey")),
                        b, ByteSpan(bytesFromString("replykey")), 17, reply);
    CHECK(status.ok);
    CHECK_EQ(toHex(reply.material), "90677a53c071854a9c216c786af32892");

    // Distinct peppers/keys yield distinct outputs.
    Key other;
    engine.cf2(k1, ByteSpan(bytesFromString("otherpepper1")),
               k2, ByteSpan(bytesFromString("otherpepper2")), 18, other);
    CHECK(!constantTimeEqual(ByteSpan(out.material), ByteSpan(other.material)));
}
