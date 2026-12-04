#include "test_framework.hpp"

#include "bigint.hpp"
#include "nvme_dhchap/nvme_dhchap.hpp"
#include "reference_vectors.hpp"

#include <cstring>

using namespace nvme_dhchap;
using namespace nvme_dhchap::test_vectors;

namespace {

Bytes hex_bytes(const char* hex) { return from_hex(hex); }

Bytes sha_via_provider(SoftwareCryptoProvider& crypto, HashId alg,
                       const Bytes& data) {
  return crypto.hash(alg, data.data(), data.size());
}

Bytes hmac_via_provider(SoftwareCryptoProvider& crypto, HashId alg,
                        const Bytes& key, const Bytes& msg) {
  return crypto.hmac(alg, key.data(), key.size(), msg.data(), msg.size());
}

Bytes repeated_byte(std::size_t count, std::uint8_t value) {
  return Bytes(count, value);
}

Bytes text_bytes(const char* text) {
  return Bytes(reinterpret_cast<const std::uint8_t*>(text),
               reinterpret_cast<const std::uint8_t*>(text) + std::strlen(text));
}

} // namespace

TEST_CASE("sha256 known-answer vectors from OpenSSL") {
  SoftwareCryptoProvider crypto;
  CHECK_EQ(to_hex(sha_via_provider(crypto, HashId::Sha256, Bytes{})),
           std::string(kSha_sha256_empty));
  CHECK_EQ(to_hex(sha_via_provider(crypto, HashId::Sha256,
                                   Bytes{'a', 'b', 'c'})),
           std::string(kSha_sha256_abc));
  CHECK_EQ(to_hex(sha_via_provider(
               crypto, HashId::Sha256, repeated_byte(1000, 'a'))),
           std::string(kSha_sha256_a1000));
}

TEST_CASE("sha384 and sha512 known-answer vectors from OpenSSL") {
  SoftwareCryptoProvider crypto;
  CHECK_EQ(to_hex(sha_via_provider(crypto, HashId::Sha384, Bytes{})),
           std::string(kSha_sha384_empty));
  CHECK_EQ(to_hex(sha_via_provider(crypto, HashId::Sha384,
                                   Bytes{'a', 'b', 'c'})),
           std::string(kSha_sha384_abc));
  CHECK_EQ(to_hex(sha_via_provider(
               crypto, HashId::Sha384, repeated_byte(1000, 'a'))),
           std::string(kSha_sha384_a1000));
  CHECK_EQ(to_hex(sha_via_provider(crypto, HashId::Sha512, Bytes{})),
           std::string(kSha_sha512_empty));
  CHECK_EQ(to_hex(sha_via_provider(crypto, HashId::Sha512,
                                   Bytes{'a', 'b', 'c'})),
           std::string(kSha_sha512_abc));
  CHECK_EQ(to_hex(sha_via_provider(
               crypto, HashId::Sha512, repeated_byte(1000, 'a'))),
           std::string(kSha_sha512_a1000));
}

TEST_CASE("hmac RFC4231-style vectors for sha256/384/512") {
  SoftwareCryptoProvider crypto;

  struct Case {
    const char* suffix;
    Bytes key;
    Bytes msg;
  };
  const Case cases[] = {
      {"rfc4231_1", repeated_byte(20, 0x0b), text_bytes("Hi There")},
      {"rfc4231_2", text_bytes("Jefe"),
       text_bytes("what do ya want for nothing?")},
      {"rfc4231_3", repeated_byte(20, 0xaa), repeated_byte(50, 0xdd)},
      {"rfc4231_4",
       Bytes{0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
             0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10},
       repeated_byte(50, 0xcd)},
      {"ascii_key_msg", text_bytes("dhchap-host-psk"),
       text_bytes("NVMe-DH-HMAC-CHAP-transcript")},
  };

  const char* expected[5][3] = {
      {kHmac_rfc4231_1_sha256, kHmac_rfc4231_1_sha384,
       kHmac_rfc4231_1_sha512},
      {kHmac_rfc4231_2_sha256, kHmac_rfc4231_2_sha384,
       kHmac_rfc4231_2_sha512},
      {kHmac_rfc4231_3_sha256, kHmac_rfc4231_3_sha384,
       kHmac_rfc4231_3_sha512},
      {kHmac_rfc4231_4_sha256, kHmac_rfc4231_4_sha384,
       kHmac_rfc4231_4_sha512},
      {kHmac_ascii_key_msg_sha256, kHmac_ascii_key_msg_sha384,
       kHmac_ascii_key_msg_sha512},
  };
  const HashId algs[3] = {HashId::Sha256, HashId::Sha384, HashId::Sha512};

  for (std::size_t i = 0; i < 5; ++i) {
    for (std::size_t a = 0; a < 3; ++a) {
      Bytes mac = hmac_via_provider(crypto, algs[a], cases[i].key,
                                   cases[i].msg);
      CHECK_EQ(mac.size(), hash_length(algs[a]));
      CHECK_EQ(to_hex(mac), std::string(expected[i][a]));
    }
  }
}

TEST_CASE("bigint FFDHE-sized modexp matches OpenSSL DH vectors") {
  for (std::size_t i = 0; i < kDhVectorCount; ++i) {
    const DhVector& v = kDhVectors[i];
    BigInt prime = BigInt::from_hex(v.prime_hex);
    BigInt generator = BigInt::from_hex(v.generator_hex);
    BigInt priv_a = BigInt::from_hex(v.priv_a_hex);
    BigInt priv_b = BigInt::from_hex(v.priv_b_hex);
    BigInt pub_a_expected = BigInt::from_hex(v.pub_a_hex);
    BigInt pub_b = BigInt::from_hex(v.pub_b_hex);
    BigInt shared_expected = BigInt::from_hex(v.shared_hex);

    CHECK_EQ(prime.bit_length(),
             static_cast<std::size_t>(v.prime_bytes) * 8);

    BigInt pub_a_actual = BigInt::pow_mod(generator, priv_a, prime);
    CHECK_EQ(pub_a_actual, pub_a_expected);

    BigInt shared_from_a = BigInt::pow_mod(pub_b, priv_a, prime);
    Bytes shared_fixed = shared_from_a.to_bytes_be(v.prime_bytes);
    CHECK_EQ(to_hex(shared_fixed), std::string(v.shared_hex));

    BigInt pub_b_actual = BigInt::pow_mod(generator, priv_b, prime);
    CHECK_EQ(pub_b_actual, BigInt::from_hex(v.pub_b_hex));
    BigInt shared_from_b = BigInt::pow_mod(pub_a_expected, priv_b, prime);
    CHECK_EQ(shared_from_b, shared_expected);
  }
}

TEST_CASE("software FFDHE provider key agreement on ffdhe2048 slot") {
  SoftwareCryptoProvider crypto;
  Bytes pub_a;
  Bytes priv_a = crypto.dh_generate(DhGroupId::Ffdhe2048, pub_a);
  Bytes pub_b;
  Bytes priv_b = crypto.dh_generate(DhGroupId::Ffdhe2048, pub_b);
  CHECK_EQ(pub_a.size(), 256u);
  CHECK_EQ(priv_a.size(), 256u);
  CHECK_EQ(pub_b.size(), 256u);

  Bytes shared_a = crypto.dh_shared(DhGroupId::Ffdhe2048, priv_a, pub_b);
  Bytes shared_b = crypto.dh_shared(DhGroupId::Ffdhe2048, priv_b, pub_a);
  CHECK_EQ(shared_a.size(), 256u);
  CHECK_EQ(shared_a, shared_b);
  CHECK_FALSE(shared_a.empty());

  // NULL group must not produce DH material.
  Bytes unused;
  CHECK_TRUE(crypto.dh_generate(DhGroupId::Null, unused).empty());
  CHECK_TRUE(crypto.dh_shared(DhGroupId::Null, priv_a, pub_b).empty());
}

TEST_CASE("full DH-HMAC-CHAP transcript matches OpenSSL reference vector") {
  SoftwareCryptoProvider crypto;

  const Bytes c1 = hex_bytes(kProtoC1);
  const Bytes c2 = hex_bytes(kProtoC2);
  const Bytes dhv = hex_bytes(kProtoDhv);
  const Bytes host_key = hex_bytes(kProtoHostKey);
  const Bytes ctrl_key = hex_bytes(kProtoCtrlKey);

  Bytes joined_c1 = c1;
  joined_c1.insert(joined_c1.end(), dhv.begin(), dhv.end());
  Bytes ca1 = crypto.hash(HashId::Sha256, joined_c1.data(),
                          joined_c1.size());
  CHECK_EQ(to_hex(ca1), std::string(kProtoCa1));

  Bytes joined_c2 = c2;
  joined_c2.insert(joined_c2.end(), dhv.begin(), dhv.end());
  Bytes ca2 = crypto.hash(HashId::Sha256, joined_c2.data(), joined_c2.size());
  CHECK_EQ(to_hex(ca2), std::string(kProtoCa2));

  TranscriptParams host_params;
  host_params.hash = HashId::Sha256;
  host_params.augmented_challenge = ca1;
  host_params.t_id = kProtoTid;
  host_params.sc_c = kProtoScC;
  host_params.seqnum = kProtoSeq1;
  host_params.host_nqn = kProtoHostNqn;
  host_params.controller_nqn = kProtoCtrlNqn;
  host_params.direction = Direction::HostToController;

  Bytes transcript = build_response_transcript(host_params);
  CHECK_EQ(to_hex(transcript), std::string(kProtoMR));

  Bytes r = compute_response(crypto, host_key, host_params);
  CHECK_EQ(to_hex(r), std::string(kProtoR));

  TranscriptParams ctrl_params = host_params;
  ctrl_params.augmented_challenge = ca2;
  ctrl_params.seqnum = kProtoSeq2;
  ctrl_params.direction = Direction::ControllerToHost;
  Bytes r2 = compute_response(crypto, ctrl_key, ctrl_params);
  CHECK_EQ(to_hex(r2), std::string(kProtoR2));

  // NULL-DH variant: C_a is the raw challenge C1.
  TranscriptParams null_params = host_params;
  null_params.augmented_challenge = c1;
  Bytes r_null = compute_response(crypto, host_key, null_params);
  CHECK_EQ(to_hex(r_null), std::string(kProtoRNull));

  // Direction separation: using the host->controller tag for R2 changes it.
  TranscriptParams wrong_dir = ctrl_params;
  wrong_dir.direction = Direction::HostToController;
  Bytes r2_wrong = compute_response(crypto, ctrl_key, wrong_dir);
  CHECK_EQ(to_hex(r2_wrong), std::string(kProtoR2WrongDir));
  CHECK_NE(r2_wrong, r2);
}

TEST_CASE("constant-time comparison semantics") {
  Bytes a{1, 2, 3, 4};
  Bytes b{1, 2, 3, 4};
  Bytes c{1, 2, 3, 5};
  Bytes d{1, 2, 3};
  CHECK_TRUE(constant_time_equal(a, b));
  CHECK_FALSE(constant_time_equal(a, c));
  CHECK_FALSE(constant_time_equal(a, d));
  CHECK_TRUE(constant_time_equal(Bytes{}, Bytes{}));
}
