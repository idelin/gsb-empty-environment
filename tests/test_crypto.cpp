#include "test_framework.hpp"

#include "cmc_verify/hmac.hpp"
#include "cmc_verify/sha256.hpp"

using namespace cmc_verify;

TEST(sha256_known_answer_vectors) {
  CHECK_HEX_EQ(Sha256::hash(ByteSpan{}),
               "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  CHECK_HEX_EQ(Sha256::hash(utf8Bytes("abc")),
               "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  const std::string longInput =
      "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
  CHECK_HEX_EQ(Sha256::hash(utf8Bytes(longInput)),
               "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

  // Streaming update split across block boundaries must match one-shot.
  Sha256 hasher;
  const Bytes message = hexDecode(
      "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
      "202122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f"
      "404142434445464748494a4b4c4d4e4f505152535455565758595a5b5c5d5e5f"
      "6061626364656667");
  hasher.update(ByteSpan(message.data(), 17));
  hasher.update(ByteSpan(message.data() + 17, 40));
  hasher.update(ByteSpan(message.data() + 57, message.size() - 57));
  const Bytes streamedDigest = hasher.finalize();
  CHECK(streamedDigest == Sha256::hash(message));
}

TEST(hmac_sha256_rfc4231_vectors) {
  // Case 1: key = 0x0b repeated 20, data = "Hi There"
  const Bytes key1(20, 0x0b);
  CHECK_HEX_EQ(HmacSha256::compute(key1, utf8Bytes("Hi There")),
               "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");

  // Case 2: key = "Jefe", data = "what do ya want for nothing?"
  CHECK_HEX_EQ(HmacSha256::compute(utf8Bytes("Jefe"),
                                  utf8Bytes("what do ya want for nothing?")),
               "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");

  // Case 4: key = 0x0102...0x19 (25 bytes), data = 0xcd repeated 50
  Bytes key4;
  for (int i = 1; i <= 25; ++i) key4.push_back(static_cast<Byte>(i));
  const Bytes data4(50, 0xcd);
  CHECK_HEX_EQ(HmacSha256::compute(key4, data4),
               "82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b");

  // Long key (> 64 bytes) is hashed first.
  const Bytes longKey(100, 0xAA);
  const Bytes msg(50, 0xDD);
  Bytes mac = HmacSha256::compute(longKey, msg);
  CHECK_EQ(mac.size(), 32u);
  // Determinism and sensitivity.
  CHECK(cmc_verify::constantTimeEqual(mac, HmacSha256::compute(longKey, msg)));
  Bytes mutated = msg;
  mutated[0] ^= 0x01;
  CHECK(!cmc_verify::constantTimeEqual(mac, HmacSha256::compute(longKey, mutated)));
}

TEST(hmac_matches_independent_node_vector) {
  // Generated independently with Node crypto (scripts/gen_fixtures.mjs).
  const Bytes key = utf8Bytes("0123456789abcdef0123456789abcdef");
  CHECK_HEX_EQ(HmacSha256::compute(key, utf8Bytes("abc")),
               "a60c859a6827c5ea576a48d8d368672fbfe4667c6a927428284a0cb3859cc1d6");
}
