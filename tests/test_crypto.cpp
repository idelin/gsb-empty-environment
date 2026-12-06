#include <cstring>
#include <string>
#include <vector>

#include "mini_test.hpp"
#include "test_fixtures.hpp"
#include "protvirt/aes_gcm.hpp"
#include "protvirt/sha512.hpp"

using namespace protvirt;

namespace {

ByteBuffer hex_bytes(const std::string& text) {
    ByteBuffer bytes;
    CHECK(from_hex(text, bytes));
    return bytes;
}

Aes256KeyBytes key_from_hex(const std::string& text) {
    ByteBuffer bytes = hex_bytes(text);
    CHECK_EQ(bytes.size(), AES256_KEY_SIZE);
    Aes256KeyBytes key{};
    std::memcpy(key.data(), bytes.data(), AES256_KEY_SIZE);
    return key;
}

void check_gcm_vector(const std::string& name, const std::string& key_hex,
                      const std::string& iv_hex, const std::string& aad_text,
                      const std::string& plaintext,
                      const std::string& want_ct, const std::string& want_tag) {
    (void)name;
    const Aes256KeyBytes key = key_from_hex(key_hex);
    const ByteBuffer iv = hex_bytes(iv_hex);
    const ByteBuffer aad(aad_text.begin(), aad_text.end());
    const ByteSpan plain_span(
        reinterpret_cast<const uint8_t*>(plaintext.data()), plaintext.size());

    Aes256Gcm gcm(key);
    GcmSealed sealed;
    CHECK(gcm.seal(ByteSpan(iv), ByteSpan(aad), plain_span, sealed));
    CHECK_EQ(to_hex(sealed.ciphertext), want_ct);
    CHECK_EQ(to_hex(sealed.tag), want_tag);

    ByteBuffer recovered;
    CHECK(gcm.open(ByteSpan(iv), ByteSpan(aad), ByteSpan(sealed.ciphertext),
                   sealed.tag, recovered));
    CHECK_EQ(recovered.size(), plaintext.size());
    CHECK(std::memcmp(recovered.data(), plaintext.data(), plaintext.size()) == 0);

    // Tampering with any ciphertext byte or the tag must fail authentication.
    GcmTagBytes bad_tag = sealed.tag;
    bad_tag[0] ^= 0x01;
    ByteBuffer ignored;
    CHECK(!gcm.open(ByteSpan(iv), ByteSpan(aad), ByteSpan(sealed.ciphertext),
                    bad_tag, ignored));
    if (!sealed.ciphertext.empty()) {
        ByteBuffer tampered = sealed.ciphertext;
        tampered[0] ^= 0x80;
        CHECK(!gcm.open(ByteSpan(iv), ByteSpan(aad), ByteSpan(tampered),
                        sealed.tag, ignored));
    }
    // AAD binds the context: changing AAD breaks verification (only for vectors
    // that actually carry AAD).
    if (!aad.empty()) {
        ByteBuffer wrong_aad = aad;
        wrong_aad[0] ^= 0x01;
        CHECK(!gcm.open(ByteSpan(iv), ByteSpan(wrong_aad),
                        ByteSpan(sealed.ciphertext), sealed.tag, ignored));
    }
}

}  // namespace

TEST_CASE("sha512 matches FIPS/OpenSSL known-answer vectors") {
    CHECK_EQ(to_hex(Sha512::hash(ByteSpan{})),
             std::string("cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc"
                         "83f4a921d36ce9ce47d0d13c5d85f2b0ff8318d2877eec2f63"
                         "b931bd47417a81a538327af927da3e"));
    const char* abc = "abc";
    CHECK_EQ(to_hex(Sha512::hash(reinterpret_cast<const uint8_t*>(abc), 3)),
             std::string("ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a"
                         "9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d"
                         "4423643ce80e2a9ac94fa54ca49f"));

    std::vector<uint8_t> m130(130);
    for (std::size_t i = 0; i < m130.size(); ++i) m130[i] = static_cast<uint8_t>(i % 251);
    CHECK_EQ(to_hex(Sha512::hash(m130)),
             std::string("90272b89212c81b9700897f611f13ac1d291c33a437000c1423"
                         "336b4d962dd39ce23413160f023963e12f4ccf90d2762b31bf"
                         "c6818ef865e8a7cbf918a94c1db"));

    std::vector<uint8_t> m1000(1000);
    for (std::size_t i = 0; i < m1000.size(); ++i)
        m1000[i] = static_cast<uint8_t>((i * 37 + 11) % 256);
    CHECK_EQ(to_hex(Sha512::hash(m1000)),
             std::string("bef824658455c75d8ed438db9b1c2c26c705f5f0423c3b42834"
                         "e0a5aded3123efc6be2da589e55e43f3d1d03e6a83134bb978"
                         "1333bc63f72a0e2559d1263209d"));
}

TEST_CASE("sha512 streaming update equals one-shot hash") {
    std::vector<uint8_t> message(5000);
    for (std::size_t i = 0; i < message.size(); ++i)
        message[i] = static_cast<uint8_t>((i * 13 + 5) % 256);
    const std::array<uint8_t, 64> one_shot = Sha512::hash(message);

    Sha512 hasher;
    for (std::size_t split : {1u, 17u, 128u, 129u, 1000u}) {
        Sha512 streaming;
        std::size_t offset = 0;
        while (offset < message.size()) {
            std::size_t chunk = std::min(split, message.size() - offset);
            streaming.update(message.data() + offset, chunk);
            offset += chunk;
        }
        CHECK_EQ(streaming.finalize(), one_shot);
    }
}

TEST_CASE("aes256 block matches FIPS-197 appendix C.3 vector") {
    const Aes256KeyBytes key = key_from_hex(
        "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    const ByteBuffer plain = hex_bytes("00112233445566778899aabbccddeeff");
    uint8_t cipher[16];
    Aes256 aes(key);
    aes.encrypt_block(plain.data(), cipher);
    CHECK_EQ(to_hex(ByteSpan(cipher, 16)),
             std::string("8ea2b7ca516745bfeafc49904b496089"));
}

TEST_CASE("aes256-gcm matches known-answer vectors including 4KiB page") {
    check_gcm_vector(
        "zero-key empty",
        "0000000000000000000000000000000000000000000000000000000000000000",
        "000000000000000000000000", "", "", "",
        "530f8afbc74536b9a963b4f1c4cb738b");

    check_gcm_vector(
        "mixed aad and partial block",
        "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f",
        "000102030405060708090a0b", "SEHDR-AAD-bind-0001",
        "The quick brown fox jumps over the lazy dog. 0123456789",
        "136ab33bb490ab78e661f5f9de9e164de5b9ff149a0e320c4b478af3781b20c66"
        "9758e90cebb6bb810cb18c3a8b7190add6d55bb6dee9a",
        "59db74a087523777f57ab332fcc57b88");

    // Full 4096-byte page vector generated by the OpenSSL-backed oracle.
    const Aes256KeyBytes key = key_from_hex(
        "030a11181f262d343b424950575e656c737a81888f969da4abb2b9c0c7ced5dc");
    const ByteBuffer iv = hex_bytes("05121f2c394653606d7a8794");
    const ByteBuffer aad = hex_bytes("4753425000000001");
    std::vector<uint8_t> page(4096);
    for (std::size_t i = 0; i < page.size(); ++i) page[i] = static_cast<uint8_t>(i % 256);

    Aes256Gcm gcm(key);
    GcmSealed sealed;
    CHECK(gcm.seal(ByteSpan(iv), ByteSpan(aad), ByteSpan(page), sealed));
    CHECK_EQ(to_hex(ByteSpan(sealed.ciphertext.data(), 32)),
             std::string("30ba48dfde8f56047452899b2165e733a0847851fe96d4c6793"
                         "9edda769d81fd"));
    CHECK_EQ(to_hex(ByteSpan(sealed.ciphertext.data() + 4064, 32)),
             std::string("699b0c3398ce6f44b4434335ba6c2bd2b0db97f877be686c6"
                         "cd2cb50f934a8f7"));
    CHECK_EQ(to_hex(sealed.tag), std::string("85a36725dd91e0dd6354250a42849fdd"));

    ByteBuffer recovered;
    CHECK(gcm.open(ByteSpan(iv), ByteSpan(aad), ByteSpan(sealed.ciphertext),
                   sealed.tag, recovered));
    CHECK_EQ(recovered, page);
}

TEST_CASE("gcm rejects wrong iv length") {
    Aes256Gcm gcm(pvt_test::deterministic_key(0x01));
    GcmSealed out;
    std::array<uint8_t, 11> short_iv{};
    CHECK(!gcm.seal(ByteSpan(short_iv), ByteSpan{}, ByteSpan{}, out));
    ByteBuffer plain;
    GcmTagBytes tag{};
    std::array<uint8_t, 12> iv{};
    CHECK(!gcm.open(ByteSpan(short_iv), ByteSpan{}, ByteSpan{}, tag, plain));
    CHECK(!gcm.open(ByteSpan(iv), ByteSpan{}, ByteSpan{}, tag, plain));  // zero tag invalid
}
