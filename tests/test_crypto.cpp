#include "test_helpers.hpp"

using namespace nfcsec;
using namespace nfctest;

namespace {

Bytes hex(const char* s) { return bytes_from_hex(s); }

}  // namespace

NFC_TEST(sha256_known_answer_vectors) {
    NFC_CHECK_BYTES(sha256(as_bytes("")),
                    hex("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    NFC_CHECK_BYTES(sha256(as_bytes("abc")),
                    hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    // Two-block padding case ("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq").
    NFC_CHECK_BYTES(
        sha256(as_bytes("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")),
        hex("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));

    Sha256 hasher;
    hasher.update(as_bytes("abc"));
    NFC_CHECK_BYTES(hasher.finalize(),
                    hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
}

NFC_TEST(hmac_sha256_rfc4231_case1) {
    Bytes key(20, 0x0b);
    NFC_CHECK_BYTES(hmac_sha256(key, as_bytes("Hi There")),
                    hex("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));

    // RFC 4231 case 2: key "Jefe", data "what do ya want for nothing?".
    NFC_CHECK_BYTES(
        hmac_sha256(as_bytes("Jefe"),
                    as_bytes("what do ya want for nothing?")),
        hex("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
}

NFC_TEST(hkdf_sha256_rfc5869_case1) {
    Bytes ikm(22, 0x0b);
    Bytes salt = hex("000102030405060708090a0b0c");
    Bytes info = hex("f0f1f2f3f4f5f6f7f8f9");
    Bytes prk = hkdf_extract(salt, ikm);
    NFC_CHECK_BYTES(prk,
                    hex("077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5"));
    Bytes okm = hkdf_expand(prk, info, 42);
    NFC_CHECK_EQ(okm.size(), 42u);
    NFC_CHECK_BYTES(
        okm,
        hex("3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf"
            "34007208d5b887185865"));
}

NFC_TEST(aes128_fips197_appendix_c1_block_vector) {
    Aes128 aes(hex("000102030405060708090a0b0c0d0e0f"));
    Bytes input = hex("00112233445566778899aabbccddeeff");
    Bytes output(16);
    aes.encrypt_block(input.data(), output.data());
    NFC_CHECK_BYTES(output, hex("69c4e0d86a7b0430d8cdb78070b4c55a"));

    NFC_CHECK_THROWS_CODE(Aes128(hex("000102030405060708090a0b0c0d0e")),
                          ErrorCode::CryptoError);
}

NFC_TEST(gcm_nist_case1_zero_key_empty_plaintext) {
    Bytes key(16, 0);
    Bytes iv(12, 0);
    GcmSealed sealed = aes128gcm_seal(key, iv, Bytes{}, Bytes{});
    NFC_CHECK_EQ(sealed.ciphertext.size(), 0u);
    NFC_CHECK_BYTES(sealed.tag,
                    hex("58e2fccefa7e3061367f1d57a4e7455a"));
    Bytes opened = aes128gcm_open(key, iv, sealed.ciphertext, sealed.tag,
                                   Bytes{});
    NFC_CHECK_EQ(opened.size(), 0u);
}

NFC_TEST(gcm_nist_case2_known_answer) {
    Bytes key = hex("feffe9928665731c6d6a8f9467308308");
    Bytes iv = hex("cafebabefacedbaddecaf888");
    Bytes plaintext = hex(
        "d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a72"
        "1c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b391aafd255");
    Bytes expected_ct = hex(
        "42831ec2217774244b7221b784d0d49ce3aa212f2c02a4e035c17e2329aca12e"
        "21d514b25466931c7d8f6a5aac84aa051ba30b396a0aac973d58e091473f5985");
    Bytes expected_tag = hex("4d5c2af327cd64a62cf35abd2ba6fab4");

    GcmSealed sealed = aes128gcm_seal(key, iv, plaintext, Bytes{});
    NFC_CHECK_BYTES(sealed.ciphertext, expected_ct);
    NFC_CHECK_BYTES(sealed.tag, expected_tag);

    Bytes opened =
        aes128gcm_open(key, iv, sealed.ciphertext, sealed.tag, Bytes{});
    NFC_CHECK_BYTES(opened, plaintext);
}

NFC_TEST(gcm_custom_vector_with_aad_matches_independent_oracle) {
    Bytes key = hex("000102030405060708090a0b0c0d0e0f");
    Bytes iv = hex("000000000000000000000001");
    Bytes aad = hex("aabbccddeeff001122334455");
    Bytes plaintext =
        hex("48656c6c6f2c204e46432d5345432121"
            "00112233445566778899aabbccddeeff"
            "ffeeddccbbaa99887766554433221100");
    Bytes expected_ct = hex(
        "f2b0c30fa2c5ea60080769af66e62f05dca64b08b30261a03649b371e60f4bc"
        "db64d6b1b84a8253336051f81bc7e400a");
    Bytes expected_tag = hex("df3bca4c3663ca3e10fd2c69a194ed60");

    GcmSealed sealed = aes128gcm_seal(key, iv, plaintext, aad);
    NFC_CHECK_BYTES(sealed.ciphertext, expected_ct);
    NFC_CHECK_BYTES(sealed.tag, expected_tag);
    NFC_CHECK_BYTES(aes128gcm_open(key, iv, sealed.ciphertext, sealed.tag, aad),
                    plaintext);

    // Empty plaintext with AAD only.
    Bytes key2 = hex("2b7e151628aed2a6abf7158809cf4f3c");
    Bytes iv2 = hex("000102030405060708090a0b");
    Bytes aad2 = hex("deadbeef");
    GcmSealed only_aad = aes128gcm_seal(key2, iv2, Bytes{}, aad2);
    NFC_CHECK_BYTES(only_aad.tag, hex("636337cd074ee8e33c2e2a3fcc1ebf27"));
    NFC_CHECK_BYTES(aes128gcm_open(key2, iv2, only_aad.ciphertext,
                                    only_aad.tag, aad2),
                    Bytes{});
}

NFC_TEST(gcm_roundtrip_across_block_boundaries_and_tamper) {
    Bytes key = hex("0f0e0d0c0b0a09080706050403020100");
    Bytes iv = hex("101112131415161718191a1b");
    Bytes aad = as_bytes("nfcsec-aad");

    const std::size_t sizes[] = {0, 1, 15, 16, 17, 31, 32, 33, 63, 64, 65,
                                 100, 4096};
    for (std::size_t size : sizes) {
        Bytes plaintext(size);
        for (std::size_t i = 0; i < size; ++i) {
            plaintext[i] = static_cast<std::uint8_t>(i * 31 + size);
        }
        GcmSealed sealed = aes128gcm_seal(key, iv, plaintext, aad);
        NFC_CHECK_EQ(sealed.ciphertext.size(), size);
        NFC_CHECK_EQ(sealed.tag.size(), 16u);
        Bytes opened =
            aes128gcm_open(key, iv, sealed.ciphertext, sealed.tag, aad);
        NFC_CHECK_BYTES(opened, plaintext);

        Bytes wrong_key = key;
        wrong_key[0] ^= 0x01;
        NFC_CHECK_THROWS_CODE(
            aes128gcm_open(wrong_key, iv, sealed.ciphertext, sealed.tag, aad),
            ErrorCode::AuthenticationFailed);

        Bytes tampered_tag = sealed.tag;
        tampered_tag[0] ^= 0x80;
        NFC_CHECK_THROWS_CODE(
            aes128gcm_open(key, iv, sealed.ciphertext, tampered_tag, aad),
            ErrorCode::AuthenticationFailed);

        if (!sealed.ciphertext.empty()) {
            Bytes tampered_ct = sealed.ciphertext;
            tampered_ct[0] ^= 0x01;
            NFC_CHECK_THROWS_CODE(
                aes128gcm_open(key, iv, tampered_ct, sealed.tag, aad),
                ErrorCode::AuthenticationFailed);
        }

        Bytes wrong_aad = aad;
        wrong_aad[0] ^= 0x01;
        NFC_CHECK_THROWS_CODE(
            aes128gcm_open(key, iv, sealed.ciphertext, sealed.tag, wrong_aad),
            ErrorCode::AuthenticationFailed);
    }

    NFC_CHECK_THROWS_CODE(aes128gcm_seal(Bytes(15, 0), iv, Bytes{}, Bytes{}),
                          ErrorCode::CryptoError);
    NFC_CHECK_THROWS_CODE(aes128gcm_seal(key, Bytes(11, 0), Bytes{}, Bytes{}),
                          ErrorCode::CryptoError);
    NFC_CHECK_THROWS_CODE(
        aes128gcm_open(key, iv, Bytes{}, Bytes(15, 0), Bytes{}),
        ErrorCode::CryptoError);
}
