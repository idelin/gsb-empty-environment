#include <cstring>

#include "gsb/auth/gsb_auth.hpp"
#include "test_util.hpp"

using namespace gsb::auth;

namespace {

Bytes hex(const char* text) { return hexToBytes(text); }

void test_sha256_known_answers() {
  GSB_CHECK_EQ(toHex(Sha256::hash(ByteSpan::fromCString(""))),
               "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  GSB_CHECK_EQ(toHex(Sha256::hash(ByteSpan::fromCString("abc"))),
               "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  const char* two_block =
      "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
  GSB_CHECK_EQ(toHex(Sha256::hash(ByteSpan::fromCString(two_block))),
               "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

  // Streaming update must equal one-shot hash.
  Sha256 hasher;
  hasher.update(ByteSpan::fromCString("ab"));
  hasher.update(ByteSpan::fromCString("c"));
  GSB_CHECK_EQ(toHex(hasher.finalize()),
               "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

void test_hmac_sha256_rfc4231() {
  const Bytes key(20, 0x0b);
  const auto mac = hmacSha256(ByteSpan(key), ByteSpan::fromCString("Hi There"));
  GSB_CHECK_EQ(toHex(mac),
               "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
}

void test_aes128_fips197_vector() {
  const Bytes key = hex("000102030405060708090a0b0c0d0e0f");
  const Bytes plain = hex("00112233445566778899aabbccddeeff");
  const Aes128 cipher{ByteSpan{key}};
  std::array<std::uint8_t, 16> block{};
  std::memcpy(block.data(), plain.data(), 16);
  const auto encrypted = cipher.encryptBlock(block);
  GSB_CHECK_EQ(toHex(ByteSpan(encrypted)),
               "69c4e0d86a7b0430d8cdb78070b4c55a");
}

struct GcmVector {
  const char* key;
  const char* iv;
  const char* aad;
  const char* plaintext;
  const char* ciphertext;
  const char* tag;
};

void test_gcm_known_vectors() {
  // Vectors 1-2 are the classic NIST/SP800-38D cases; V3-V4 were generated
  // independently with Node's OpenSSL-backed crypto and cover AAD and
  // non-block-aligned plaintext lengths.
  const GcmVector vectors[] = {
      {"00000000000000000000000000000000", "000000000000000000000000", "", "",
       "", "58e2fccefa7e3061367f1d57a4e7455a"},
      {"00000000000000000000000000000000", "000000000000000000000000", "",
       "00000000000000000000000000000000", "0388dace60b6a392f328c2b971b2fe78",
       "ab6e47d42cec13bdf53a67b21257bddf"},
      {"2b7e151628aed2a6abf7158809cf4f3c", "000000000000000000000000",
       "4753422d4141442d7631", "48656c6c6f204753422d4175746821",
       "df5a429f2759a5513d3a75454b9a3e", "af532eb837d92c6ebadb19f04ec13779"},
      {"feffe9928665731c6d6a8f9467308308", "cafebabefacedbaddecaf888",
       "feedface", "d9313225f88406e5a55909c8aff0c61d85e1a70834d0c87c60",
       "42831ec2217774244b7221ba84d5341be0ec2f740de69b467b",
       "be9cb5fa88028a2aa813db9c53ede694"},
  };

  for (const GcmVector& v : vectors) {
    const Bytes key = hex(v.key);
    const Bytes iv = hex(v.iv);
    const Bytes aad = hex(v.aad);
    const Bytes plaintext = hex(v.plaintext);
    Bytes expected = hex(v.ciphertext);
    const Bytes expected_tag = hex(v.tag);
    expected.insert(expected.end(), expected_tag.begin(), expected_tag.end());

    Result<Bytes> sealed = gcmSeal(ByteSpan(key), ByteSpan(iv), ByteSpan(aad),
                                  ByteSpan(plaintext));
    GSB_CHECK_MSG(sealed.ok(), v.tag);
    if (sealed.ok()) {
      GSB_CHECK_EQ(toHex(ByteSpan(sealed.value())), toHex(ByteSpan(expected)));
      Result<Bytes> opened = gcmOpen(ByteSpan(key), ByteSpan(iv), ByteSpan(aad),
                                    ByteSpan(sealed.value()));
      GSB_CHECK_MSG(opened.ok(), v.tag);
      if (opened.ok()) {
        GSB_CHECK_EQ(toHex(ByteSpan(opened.value())),
                     toHex(ByteSpan(plaintext)));
      }
    }
  }
}

void test_gcm_tamper_and_truncation() {
  const Bytes key = hex("2b7e151628aed2a6abf7158809cf4f3c");
  const Bytes iv = hex("000000000000000000000000");
  const Bytes aad = hex("01020304");
  const Bytes plaintext = hex("00112233445566778899aabbccddeeff00");

  Result<Bytes> sealed = gcmSeal(ByteSpan(key), ByteSpan(iv), ByteSpan(aad),
                                ByteSpan(plaintext));
  GSB_CHECK(sealed.ok());
  Bytes blob = sealed.take();

  Bytes flipped_ct = blob;
  flipped_ct[0] ^= 0x01;
  GSB_CHECK_ERROR(gcmOpen(ByteSpan(key), ByteSpan(iv), ByteSpan(aad),
                          ByteSpan(flipped_ct)),
                  AuthError::CryptoFailure);

  Bytes flipped_tag = blob;
  flipped_tag[flipped_tag.size() - 1] ^= 0x80;
  GSB_CHECK_ERROR(gcmOpen(ByteSpan(key), ByteSpan(iv), ByteSpan(aad),
                          ByteSpan(flipped_tag)),
                  AuthError::CryptoFailure);

  GSB_CHECK_ERROR(gcmOpen(ByteSpan(key), ByteSpan(iv),
                          ByteSpan(hex("01020305")), ByteSpan(blob)),
                  AuthError::CryptoFailure);
  GSB_CHECK_ERROR(gcmOpen(ByteSpan(hex("00000000000000000000000000000001")),
                          ByteSpan(iv), ByteSpan(aad), ByteSpan(blob)),
                  AuthError::CryptoFailure);

  GSB_CHECK_ERROR(gcmOpen(ByteSpan(key), ByteSpan(iv), ByteSpan(aad),
                          ByteSpan(blob.data(), 10)),
                  AuthError::CryptoFailure);
  GSB_CHECK_ERROR(gcmOpen(ByteSpan(key), ByteSpan(iv), ByteSpan(aad), ByteSpan()),
                  AuthError::CryptoFailure);

  // Wrong IV length is a configuration error, not a tag failure.
  GSB_CHECK_ERROR(gcmSeal(ByteSpan(key), ByteSpan(hex("0000")), ByteSpan(aad),
                          ByteSpan(plaintext)),
                  AuthError::InvalidConfig);
}

void test_gcm_random_roundtrip() {
  DeterministicRng rng(0x1234);
  for (std::size_t length = 0; length <= 40; ++length) {
    Bytes key(16), iv(12), aad(0), plaintext(length);
    rng.generate(key.data(), key.size());
    rng.generate(iv.data(), iv.size());
    if (length % 3 == 0) {
      aad.resize(7);
      rng.generate(aad.data(), aad.size());
    }
    rng.generate(plaintext.data(), plaintext.size());
    Result<Bytes> sealed = gcmSeal(ByteSpan(key), ByteSpan(iv), ByteSpan(aad),
                                  ByteSpan(plaintext));
    GSB_CHECK(sealed.ok());
    Result<Bytes> opened = gcmOpen(ByteSpan(key), ByteSpan(iv), ByteSpan(aad),
                                  ByteSpan(sealed.value()));
    GSB_CHECK(opened.ok());
    GSB_CHECK(opened.value() == plaintext);
  }
}

void test_hkdf_rfc5869_case1() {
  const Bytes ikm(22, 0x0b);  // RFC 5869 TC1 IKM: 22 octets of 0x0b
  const Bytes salt = hex("000102030405060708090a0b0c");
  const Bytes info = hex("f0f1f2f3f4f5f6f7f8f9");
  const Bytes okm = hkdfSha256(ByteSpan(salt), ByteSpan(ikm), ByteSpan(info), 42);
  GSB_CHECK_EQ(
      toHex(ByteSpan(okm)),
      "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34"
      "007208d5b887185865");
}

void test_constant_time_compare() {
  const Bytes a = hex("00112233");
  const Bytes b = hex("00112233");
  const Bytes c = hex("00112234");
  GSB_CHECK(constantTimeEqual(ByteSpan(a), ByteSpan(b)));
  GSB_CHECK(!constantTimeEqual(ByteSpan(a), ByteSpan(c)));
  GSB_CHECK(!constantTimeEqual(ByteSpan(a), ByteSpan(ByteSpan(a.data(), 3))));
}

}  // namespace

int main() {
  GSB_RUN(test_sha256_known_answers);
  GSB_RUN(test_hmac_sha256_rfc4231);
  GSB_RUN(test_aes128_fips197_vector);
  GSB_RUN(test_gcm_known_vectors);
  GSB_RUN(test_gcm_tamper_and_truncation);
  GSB_RUN(test_gcm_random_roundtrip);
  GSB_RUN(test_hkdf_rfc5869_case1);
  GSB_RUN(test_constant_time_compare);
  return gsb::test::runSummary("test_crypto");
}
