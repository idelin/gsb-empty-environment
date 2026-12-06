#include "test_helpers.hpp"

using namespace s2;

void test_aes128_known_answer() {
    Aes128Key key = s2_test::hexArray<16>("000102030405060708090a0b0c0d0e0f");
    AesBlock plaintext = s2_test::hexArray<16>("00112233445566778899aabbccddeeff");
    AesBlock expected = s2_test::hexArray<16>("69c4e0d86a7b0430d8cdb78070b4c55a");

    Aes128Cipher cipher(key);
    AesBlock ciphertext{};
    cipher.encryptBlock(plaintext, ciphertext);
    S2_CHECK(ciphertext == expected);

    AesBlock recovered{};
    cipher.decryptBlock(ciphertext, recovered);
    S2_CHECK(recovered == plaintext);
}

void test_aes_ecb_blocks() {
    Aes128Key key = s2_test::hexArray<16>("000102030405060708090a0b0c0d0e0f");
    ByteVector plaintext = s2_test::fromHex(
        "00112233445566778899aabbccddeeff"
        "112233445566778899aabbccddeeff00");
    ByteVector ciphertext;
    S2_CHECK_STATUS(aesEcbEncrypt(key, ByteSpan(plaintext), ciphertext), S2Status::Ok);
    S2_CHECK_EQ(ciphertext.size(), static_cast<std::size_t>(32));
    S2_CHECK_EQ(ciphertext[0], static_cast<Byte>(0x69));
    S2_CHECK_EQ(ciphertext[15], static_cast<Byte>(0x5a));

    ByteVector recovered;
    S2_CHECK_STATUS(aesEcbDecrypt(key, ByteSpan(ciphertext), recovered), S2Status::Ok);
    S2_CHECK(recovered == plaintext);

    ByteVector bad_length = plaintext;
    bad_length.pop_back();
    ByteVector unused;
    S2_CHECK_STATUS(aesEcbEncrypt(key, ByteSpan(bad_length), unused),
                    S2Status::InvalidArgument);
}

void test_ccm_rfc3610_vector() {
    Aes128Key key = s2_test::hexArray<16>("c0c1c2c3c4c5c6c7c8c9cacbcccdcecf");
    CcmNonce nonce = s2_test::hexArray<13>("00000003020100a0a1a2a3a4a5");
    ByteVector aad = s2_test::fromHex("0001020304050607");
    ByteVector plaintext = s2_test::fromHex(
        "08090a0b0c0d0e0f10111213141516171819");
    ByteVector expected_ciphertext = s2_test::fromHex(
        "588c979a61c663d2f066d0c2c0f989806d5f");
    CcmTag expected_tag = s2_test::hexArray<8>("9c46e70e69111318");

    ByteVector ciphertext;
    CcmTag tag{};
    S2_CHECK_STATUS(ccmSeal(key, nonce, ByteSpan(aad), ByteSpan(plaintext), ciphertext, tag),
                    S2Status::Ok);
    S2_CHECK(ciphertext == expected_ciphertext);
    S2_CHECK(tag == expected_tag);

    ByteVector recovered;
    S2_CHECK_STATUS(ccmOpen(key, nonce, ByteSpan(aad), ByteSpan(ciphertext), tag, recovered),
                    S2Status::Ok);
    S2_CHECK(recovered == plaintext);
}

void test_ccm_tamper_and_aad() {
    Aes128Key key = s2_test::testKey(0x55);
    CcmNonce nonce = s2_test::hexArray<13>("0102030405060708090a0b0c0d");
    ByteVector aad = s2_test::asBytes("s2-aad-binding");
    ByteVector plaintext = s2_test::asBytes("secure-frame-payload");
    ByteVector ciphertext;
    CcmTag tag{};
    S2_CHECK_STATUS(ccmSeal(key, nonce, ByteSpan(aad), ByteSpan(plaintext), ciphertext, tag),
                    S2Status::Ok);

    ByteVector recovered;
    S2_CHECK_STATUS(ccmOpen(key, nonce, ByteSpan(aad), ByteSpan(ciphertext), tag, recovered),
                    S2Status::Ok);
    S2_CHECK(recovered == plaintext);

    ByteVector bad_ciphertext = ciphertext;
    bad_ciphertext[0] ^= 0x01;
    S2_CHECK_STATUS(ccmOpen(key, nonce, ByteSpan(aad), ByteSpan(bad_ciphertext), tag, recovered),
                    S2Status::AuthenticationFailed);

    CcmTag bad_tag = tag;
    bad_tag[0] ^= 0x01;
    S2_CHECK_STATUS(ccmOpen(key, nonce, ByteSpan(aad), ByteSpan(ciphertext), bad_tag, recovered),
                    S2Status::AuthenticationFailed);

    ByteVector bad_aad = aad;
    bad_aad[0] ^= 0x01;
    S2_CHECK_STATUS(ccmOpen(key, nonce, ByteSpan(bad_aad), ByteSpan(ciphertext), tag, recovered),
                    S2Status::AuthenticationFailed);

    Aes128Key wrong_key = s2_test::testKey(0x56);
    S2_CHECK_STATUS(ccmOpen(wrong_key, nonce, ByteSpan(aad), ByteSpan(ciphertext), tag, recovered),
                    S2Status::AuthenticationFailed);
}

void test_ctr_drbg_known_output_and_rollback() {
    ByteVector seed = s2_test::fromHex("000102030405060708090a0b0c0d0e0f"
                                        "101112131415161718191a1b1c1d1e1f");
    ByteVector expected = s2_test::fromHex(
        "1686ffcf9f358be74452e647ba156aab"
        "05135797117fd1ab317d318c660e3d18");

    CtrDrbgAes128 drbg;
    S2_CHECK_STATUS(drbg.instantiate(ByteSpan(seed)), S2Status::Ok);
    ByteVector output = drbg.generate(32);
    S2_CHECK(output == expected);

    CtrDrbgAes128 twin;
    S2_CHECK_STATUS(twin.instantiate(ByteSpan(seed)), S2Status::Ok);
    CtrDrbgAes128 fresh;
    S2_CHECK_STATUS(fresh.instantiate(ByteSpan(seed)), S2Status::Ok);
    ByteVector first = fresh.generate(16);
    ByteVector twin_first = twin.generate(16);
    S2_CHECK(first == twin_first);

    CtrDrbgAes128::State snapshot = fresh.snapshot();
    ByteVector discarded = fresh.generate(16);
    fresh.restore(snapshot);
    ByteVector restored = fresh.generate(16);
    ByteVector twin_second = twin.generate(16);
    S2_CHECK(restored == twin_second);
    S2_CHECK(restored == discarded);

    S2_CHECK_STATUS(drbg.reseed(ByteSpan(seed)), S2Status::Ok);
    ByteVector after_reseed = drbg.generate(16);
    S2_CHECK_EQ(after_reseed.size(), static_cast<std::size_t>(16));
    S2_CHECK(!after_reseed.empty());
}

S2_TEST_MAIN()
