#include <algorithm>
#include <array>
#include <cstring>

#include "ldacs/aes128.hpp"
#include "ldacs/gcm128.hpp"
#include "ldacs/hmac_sha256.hpp"
#include "ldacs/nonce.hpp"
#include "ldacs/hkdf.hpp"
#include "ldacs/sha256.hpp"

#include "ldacs_test.hpp"

using namespace ldacs;
using ldacs::test::fromHex;
using ldacs::test::toHex;
using ldacs::test::hexArray;

namespace {

Bytes asciiBytes(const char* text) {
    return Bytes(reinterpret_cast<const uint8_t*>(text),
                 reinterpret_cast<const uint8_t*>(text) + std::strlen(text));
}

} // namespace

LDACS_TEST(crypto_sha256_known_answers) {
    LDACS_CHECK_BYTES_EQ(Sha256::hashBytes(Bytes{}),
                         "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

    const Bytes abc = fromHex("616263");
    LDACS_CHECK_BYTES_EQ(Sha256::hashBytes(abc),
                         "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    const Bytes longMessage = fromHex(
        "6162636462636465636465666465666765666768666768696768696a68696a6b"
        "696a6b6c6a6b6c6d6b6c6d6e6c6d6e6f6d6e6f706e6f7071");
    LDACS_CHECK_BYTES_EQ(Sha256::hashBytes(longMessage),
                         "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

    // Streaming and one-shot must agree for a multi-block message.
    Sha256 hasher;
    for (size_t i = 0; i < longMessage.size(); i += 7) {
        size_t chunk = std::min(size_t{7}, longMessage.size() - i);
        hasher.update(longMessage.data() + i, chunk);
    }
    std::array<uint8_t, 32> digest{};
    hasher.finish(digest.data());
    LDACS_CHECK(toHex(digest.data(), digest.size()) ==
                "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

LDACS_TEST(crypto_hmac_sha256_rfc4231_vectors) {
    {
        Bytes key(20, 0x0b);
        Bytes message = fromHex("4869205468657265"); // "Hi There"
        MacTag tag{};
        hmacSha256(key.data(), key.size(), message.data(), message.size(), tag.data());
        LDACS_CHECK(toHex(tag.data(), tag.size()) ==
                    "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
        LDACS_CHECK(hmacSha256Verify(key.data(), key.size(), message.data(),
                                     message.size(), tag.data(), tag.size()));

        tag[0] ^= 0x01;
        LDACS_CHECK(!hmacSha256Verify(key.data(), key.size(), message.data(),
                                       message.size(), tag.data(), tag.size()));
    }
    {
        Bytes key = fromHex("4a656665"); // "Jefe"
        Bytes message = fromHex("7768617420646f2079612077616e7420666f72206e6f7468696e673f");
        MacTag tag{};
        hmacSha256(key.data(), key.size(), message.data(), message.size(), tag.data());
        LDACS_CHECK(toHex(tag.data(), tag.size()) ==
                    "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    }
    {
        Bytes key(20, 0xAA);
        Bytes message(50, 0xDD);
        MacTag tag{};
        hmacSha256(key.data(), key.size(), message.data(), message.size(), tag.data());
        LDACS_CHECK(toHex(tag.data(), tag.size()) ==
                    "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe");
    }
}

LDACS_TEST(crypto_hkdf_sha256_rfc5869_case1) {
    // RFC 5869 Test Case 1 (SHA-256).
    Bytes ikm(22, 0x0b);
    Bytes salt = fromHex("000102030405060708090a0b0c");
    Bytes info = fromHex("f0f1f2f3f4f5f6f7f8f9");

    Key32 prk = hkdfSha256Extract(salt, ikm);
    LDACS_CHECK(toHex(prk.data(), prk.size()) ==
                "077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5");

    Bytes okm = hkdfSha256Expand(prk, info, 42);
    LDACS_CHECK(toHex(okm.data(), okm.size()) ==
                "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf"
                "34007208d5b887185865");

    // The protocol convenience wrapper must yield stable 16/32-byte keys and
    // distinct outputs for distinct info labels.
    Key32 root = hexArray<32>("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    Bytes macKey = hkdfSha256(root, asciiBytes("LDACS-AUTH-KDF/v1|CTRL|DL"), 32);
    Bytes dataKey = hkdfSha256(root, asciiBytes("LDACS-AUTH-KDF/v1|DATA|DL"), 16);
    LDACS_CHECK(macKey.size() == 32);
    LDACS_CHECK(dataKey.size() == 16);
    LDACS_CHECK(macKey != dataKey);
    LDACS_CHECK(hkdfSha256(root, asciiBytes("label-a"), 32) !=
                hkdfSha256(root, asciiBytes("label-b"), 32));
}

LDACS_TEST(crypto_aes128_fips197_vector) {
    Key16 key = hexArray<16>("000102030405060708090a0b0c0d0e0f");
    Bytes plaintext = fromHex("00112233445566778899aabbccddeeff");
    Bytes expectedCipher = fromHex("69c4e0d86a7b0430d8cdb78070b4c55a");

    Aes128 cipher(key);
    uint8_t ciphertext[16];
    cipher.encryptBlock(plaintext.data(), ciphertext);
    LDACS_CHECK(toHex(ciphertext, 16) == "69c4e0d86a7b0430d8cdb78070b4c55a");

    uint8_t recovered[16];
    cipher.decryptBlock(ciphertext, recovered);
    LDACS_CHECK(std::memcmp(recovered, plaintext.data(), 16) == 0);

    uint8_t decrypted[16];
    cipher.decryptBlock(expectedCipher.data(), decrypted);
    LDACS_CHECK(std::memcmp(decrypted, plaintext.data(), 16) == 0);
}

LDACS_TEST(crypto_aes_gcm_nist_vector) {
    Key16 key{}; // all-zero key
    Nonce iv{};  // all-zero 12-byte IV
    Bytes plaintext(16, 0x00);

    Bytes ciphertext;
    GcmTag tag{};
    LDACS_CHECK(aesGcmSeal(key, iv.data(), nullptr, 0,
                           plaintext.data(), plaintext.size(), ciphertext, tag));
    LDACS_CHECK(toHex(ciphertext.data(), ciphertext.size()) ==
                "0388dace60b6a392f328c2b971b2fe78");
    LDACS_CHECK(toHex(tag.data(), tag.size()) ==
                "ab6e47d42cec13bdf53a67b21257bddf");

    Bytes opened;
    LDACS_CHECK(aesGcmOpen(key, iv.data(), nullptr, 0,
                            ciphertext.data(), ciphertext.size(), tag.data(), opened));
    LDACS_CHECK(opened == plaintext);
}

LDACS_TEST(crypto_aes_gcm_roundtrip_lengths_and_tamper) {
    Key16 key = hexArray<16>("2b7e151628aed2a6abf7158809cf4f3c");
    Nonce iv = hexArray<12>("cafebabedeadbeef00010203");
    Bytes aad = fromHex("4c444143532d414144"); // "LDACS-AAD"

    const size_t lengths[] = {0, 1, 15, 16, 17, 31, 32, 33, 128, 1000};
    for (size_t length : lengths) {
        Bytes plaintext(length);
        for (size_t i = 0; i < length; ++i) {
            plaintext[i] = static_cast<uint8_t>(i * 31u + length);
        }

        Bytes ciphertext;
        GcmTag tag{};
        LDACS_CHECK(aesGcmSeal(key, iv.data(), aad.data(), aad.size(),
                               plaintext.data(), plaintext.size(), ciphertext, tag));
        LDACS_CHECK(ciphertext.size() == length);

        Bytes opened;
        LDACS_CHECK(aesGcmOpen(key, iv.data(), aad.data(), aad.size(),
                                ciphertext.data(), ciphertext.size(), tag.data(), opened));
        LDACS_CHECK(opened == plaintext);

        // Wrong AAD must fail tag verification.
        Bytes wrongAad = aad;
        wrongAad[0] ^= 0xFF;
        Bytes rejected;
        LDACS_CHECK(!aesGcmOpen(key, iv.data(), wrongAad.data(), wrongAad.size(),
                                 ciphertext.data(), ciphertext.size(), tag.data(), rejected));

        // Flipping a ciphertext byte must fail.
        if (length > 0) {
            Bytes tampered = ciphertext;
            tampered[length / 2] ^= 0x01;
            LDACS_CHECK(!aesGcmOpen(key, iv.data(), aad.data(), aad.size(),
                                     tampered.data(), tampered.size(), tag.data(), rejected));
        }

        // Flipping a tag byte must fail.
        GcmTag badTag = tag;
        badTag[0] ^= 0x80;
        LDACS_CHECK(!aesGcmOpen(key, iv.data(), aad.data(), aad.size(),
                                 ciphertext.data(), ciphertext.size(), badTag.data(), rejected));

        // Wrong key must fail.
        Key16 otherKey = key;
        otherKey[0] ^= 0x01;
        LDACS_CHECK(!aesGcmOpen(otherKey, iv.data(), aad.data(), aad.size(),
                                ciphertext.data(), ciphertext.size(), tag.data(), rejected));
    }
}
