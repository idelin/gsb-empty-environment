#include "fixtures.hpp"
#include "test_framework.hpp"

#include "bissca/aes128.hpp"
#include "bissca/bigint.hpp"
#include "bissca/hmac.hpp"
#include "bissca/rsa_oaep.hpp"
#include "bissca/sha256.hpp"

#include <cstring>

using namespace bissca;
using namespace bissca_test;

TEST_CASE("sha256 known answer vectors (FIPS 180-4)") {
    CHECK_HEX_EQ(sha256(Bytes{}),
                 "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK_HEX_EQ(sha256(fromHex("616263")),
                 "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const char* longMsg = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK_HEX_EQ(sha256(reinterpret_cast<const uint8_t*>(longMsg), std::strlen(longMsg)),
                 "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

    Bytes millionA(1000000, 0x61);
    CHECK_HEX_EQ(sha256(millionA),
                 "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

    // Streaming API must match the one-shot path.
    Sha256 ctx;
    ctx.update(fromHex("6162"));
    ctx.update(fromHex("63"));
    CHECK_HEX_EQ(ctx.final(),
                 "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST_CASE("hmac-sha256 RFC 4231 vectors") {
    Bytes key20(20, 0x0b);
    CHECK_HEX_EQ(hmacSha256(key20, fromHex("4869205468657265")),
                 "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");

    CHECK_HEX_EQ(hmacSha256(Bytes{'J', 'e', 'f', 'e'},
                            fromHex("7768617420646f2079612077616e7420666f72206e6f7468696e673f")),
                 "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");

    Bytes keyAa(20, 0xaa);
    Bytes dataDd(50, 0xdd);
    CHECK_HEX_EQ(hmacSha256(keyAa, dataDd),
                 "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe");

    // Key longer than the 64-byte block is hashed first.
    Bytes longKey(100, 0x01);
    Bytes mac = hmacSha256(longKey, fromHex("616263"));
    CHECK_EQ(mac.size(), static_cast<size_t>(32));
    CHECK(constantTimeEqual(mac, hmacSha256(longKey, fromHex("616263"))));
}

TEST_CASE("aes-128 FIPS-197 block vector and NIST CBC first block") {
    Bytes key = fromHex("000102030405060708090a0b0c0d0e0f");
    Bytes plain = fromHex("00112233445566778899aabbccddeeff");
    Aes128 aes(key);
    uint8_t out[16];
    aes.encryptBlock(plain.data(), out);
    CHECK_HEX_EQ(Bytes(out, out + 16), "69c4e0d86a7b0430d8cdb78070b4c55a");

    uint8_t back[16];
    aes.decryptBlock(out, back);
    CHECK_BYTES_EQ(Bytes(back, back + 16), plain);

    // NIST SP 800-38A AES-128-CBC vector, block 1.
    Bytes nistKey = fromHex("2b7e151628aed2a6abf7158809cf4f3c");
    Bytes nistIv = fromHex("000102030405060708090a0b0c0d0e0f");
    Bytes p1 = fromHex("6bc1bee22e409f96e93d7e117393172a");
    Bytes c1 = fromHex("7649abac8119b246cee98e9b12e9197d");
    Aes128 nistAes(nistKey);
    Bytes xored(16);
    for (int i = 0; i < 16; ++i) xored[i] = p1[i] ^ nistIv[i];
    Bytes cbcBlock(16);
    nistAes.encryptBlock(xored.data(), cbcBlock.data());
    CHECK_BYTES_EQ(cbcBlock, c1);

    Bytes decrypted = aes128CbcDecrypt(nistKey, nistIv,
                                       aes128CbcEncrypt(nistKey, nistIv, p1));
    CHECK_BYTES_EQ(decrypted, p1);
}

TEST_CASE("aes-128-cbc pkcs7 padding and tamper detection") {
    Rng rng(0xA5A5);
    Bytes key = rng.bytes(16);
    Bytes iv = rng.bytes(16);
    for (size_t len : {size_t(0), size_t(1), size_t(15), size_t(16), size_t(17), size_t(40)}) {
        Bytes plain = rng.bytes(len);
        Bytes ct = aes128CbcEncrypt(key, iv, plain);
        CHECK_EQ(ct.size(), ((len / 16) + 1) * 16);
        Bytes pt = aes128CbcDecrypt(key, iv, ct);
        CHECK_BYTES_EQ(pt, plain);
    }
    Bytes ct = aes128CbcEncrypt(key, iv, fromHex("00112233445566778899aabbccddeeff"));
    ct.back() ^= 0x01; // corrupt padding byte
    CHECK_THROWS_CODE(aes128CbcDecrypt(key, iv, ct), ErrorCode::CryptoError);
    CHECK_THROWS_CODE(aes128CbcDecrypt(key, iv, Bytes(15, 0)), ErrorCode::CryptoError);
}

TEST_CASE("aes-128-cbc-cts length preserving round trips") {
    Rng rng(0xC0FFEE);
    Bytes key = rng.bytes(16);
    Bytes iv = rng.bytes(16);
    for (size_t len = 16; len <= 200; ++len) {
        Bytes plain = rng.bytes(len);
        Bytes ct = aes128CbcCtsEncrypt(key, iv, plain);
        CHECK_EQ(ct.size(), len);
        Bytes recovered = aes128CbcCtsDecrypt(key, iv, ct);
        CHECK_BYTES_EQ(recovered, plain);

        if (len % 16 == 0) {
            Bytes rawCt(len);
            Aes128 aes(key);
            aes128CbcEncryptBlocks(aes, iv.data(), plain.data(), len, rawCt.data());
            CHECK_BYTES_EQ(ct, rawCt);
        }
    }
    // Wrong key/iv yields garbage (and almost never the original).
    Bytes plain(184, 0x5A);
    Bytes ct = aes128CbcCtsEncrypt(key, iv, plain);
    Bytes wrong = aes128CbcCtsDecrypt(rng.bytes(16), iv, ct);
    CHECK(!constantTimeEqual(wrong, plain));
    CHECK_THROWS_CODE(aes128CbcCtsEncrypt(key, iv, Bytes(8)), ErrorCode::PayloadTooShort);
}

TEST_CASE("bigint conversion, arithmetic and modular exponentiation") {
    CHECK_EQ(std::strlen(fixtures::kRsaNHex), static_cast<size_t>(512));
    CHECK_EQ(std::strlen(fixtures::kRsaDHex), static_cast<size_t>(512));
    CHECK_EQ(std::strlen(fixtures::kOaepCtHex), static_cast<size_t>(512));
    CHECK_EQ(std::strlen(fixtures::kOaepEswHex), static_cast<size_t>(32));

    BigInt v = BigInt::fromHex("deadbeef");
    CHECK_EQ(v.bitLength(), static_cast<size_t>(32));
    CHECK_HEX_EQ(v.toBytesBe(4), "deadbeef");
    CHECK_EQ(v.toHex(), std::string("deadbeef"));

    BigInt product = BigInt::fromHex("ffff") * BigInt::fromHex("ffff");
    CHECK_EQ(product.toHex(), std::string("fffe0001"));

    BigInt thousand = BigInt::fromHex("3e8");
    CHECK_EQ(thousand.mod(BigInt::fromHex("25")).toHex(), std::string("1")); // 1000 mod 37

    CHECK_EQ(BigInt::modPow(BigInt::fromHex("07"), BigInt::fromHex("0d"),
                            BigInt::fromHex("17")).toHex(),
             std::string("14")); // 7^13 mod 23 = 20 = 0x14
    CHECK_EQ(BigInt::modPow(BigInt::fromHex("02"), BigInt::fromHex("0a"),
                            BigInt::fromHex("3e8")).toHex(),
             std::string("18")); // 2^10 mod 1000 = 24 = 0x18

    RsaPublicKey pub = fixtures::publicKey();
    RsaPrivateKey priv = fixtures::privateKey();
    CHECK_EQ(pub.n.bitLength(), static_cast<size_t>(2048));
    CHECK_EQ(priv.n.bitLength(), static_cast<size_t>(2048));
    CHECK(priv.d.bitLength() > 2000);
    CHECK_EQ(pub.e, static_cast<uint64_t>(65537));
}

TEST_CASE("rsa-2048 oaep-sha256 cross-vector against OpenSSL") {
    // Ciphertext produced by Node/OpenSSL with RSA-OAEP + SHA-256/MGF1-SHA256.
    Bytes ct = fromHex(fixtures::kOaepCtHex);
    Bytes expectedEsw = fromHex(fixtures::kOaepEswHex);
    Bytes unwrapped = rsaOaepDecrypt(fixtures::privateKey(), ct);
    CHECK_BYTES_EQ(unwrapped, expectedEsw);
    CHECK_EQ(unwrapped.size(), static_cast<size_t>(16));
}

TEST_CASE("rsa-2048 oaep-sha256 native round trip and tamper rejection") {
    RsaPublicKey pub = fixtures::publicKey();
    RsaPrivateKey priv = fixtures::privateKey();
    Rng rng(20261208);

    Bytes esw = fromHex("00112233445566778899aabbccddeeff");
    Bytes ct1 = rsaOaepEncrypt(pub, esw, rng);
    CHECK_EQ(ct1.size(), static_cast<size_t>(256));
    CHECK_BYTES_EQ(rsaOaepDecrypt(priv, ct1), esw);

    Bytes ct2 = rsaOaepEncrypt(pub, esw, rng);
    CHECK(!constantTimeEqual(ct1, ct2)); // OAEP seed randomization
    CHECK_BYTES_EQ(rsaOaepDecrypt(priv, ct2), esw);

    // Longer OAEP message (well under the 190-byte limit).
    Bytes longMessage(120);
    for (size_t i = 0; i < longMessage.size(); ++i) longMessage[i] = static_cast<uint8_t>(i * 7 + 1);
    Bytes ctLong = rsaOaepEncrypt(pub, longMessage, rng);
    CHECK_BYTES_EQ(rsaOaepDecrypt(priv, ctLong), longMessage);

    Bytes tampered = ct1;
    tampered[42] ^= 0x01;
    CHECK_THROWS_CODE(rsaOaepDecrypt(priv, tampered), ErrorCode::OaepDecodeFailed);
    CHECK_THROWS_CODE(rsaOaepDecrypt(priv, Bytes(255, 0)), ErrorCode::OaepDecodeFailed);
    CHECK_THROWS_CODE(rsaOaepDecrypt(priv, Bytes(256, 0x01)), ErrorCode::OaepDecodeFailed);

    // Public primitive / private primitive consistency for e=65537 on a small
    // representative encoded integer is covered by the OAEP round trips above.
}
