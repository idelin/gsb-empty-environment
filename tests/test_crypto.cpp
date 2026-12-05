// SPDX-License-Identifier: MIT
// Primitive vectors cross-checked against the system OpenSSL digest oracle
// and published FIPS 180-4 vectors.
#include <string>
#include <vector>

#include "gnap/sha256.hpp"
#include "mini_test.hpp"
#include "test_support.hpp"

using namespace gnap;

GNAP_TEST("crypto.sha256", "empty input vector") {
  CHECK_EQ(sha256Hex(""),
           std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
}

GNAP_TEST("crypto.sha256", "abc vector") {
  CHECK_EQ(sha256Hex("abc"),
           std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
}

GNAP_TEST("crypto.sha256", "two-block vector") {
  const std::string msg = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
  CHECK_EQ(sha256Hex(msg),
           std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
}

GNAP_TEST("crypto.sha256", "streaming update matches one-shot") {
  Sha256 hasher;
  hasher.update("ab");
  hasher.update("c");
  CHECK_EQ(toHex(hasher.finalize()), sha256Hex("abc"));
}

GNAP_TEST("crypto.base64", "standard and url alphabet round trips") {
  const std::string raw =
      std::string("\xfb\xff\x00\x01\x02\xfe\xfd", 7);
  const std::string standard = base64Encode(raw, true);
  CHECK_EQ(standard, std::string("+/8AAQL+/Q=="));
  const std::string url = base64UrlEncode(raw, false);
  CHECK_EQ(url, std::string("-_8AAQL-_Q"));
  const std::vector<std::uint8_t> decoded = base64Decode(url);
  CHECK_EQ(decoded.size(), raw.size());
  CHECK(constantTimeEquals(decoded.data(), decoded.size(),
                           reinterpret_cast<const std::uint8_t*>(raw.data()),
                           raw.size()));
  // Padded standard encoding decodes through the same tolerant decoder.
  const std::vector<std::uint8_t> decoded_padded = base64Decode(standard);
  CHECK(decoded_padded == decoded);
}

GNAP_TEST("crypto.base64", "known text vectors") {
  CHECK_EQ(base64UrlEncode(std::string("hello"), false),
           std::string("aGVsbG8"));
  CHECK_EQ(base64UrlEncode(std::string("f"), false), std::string("Zg"));
  CHECK_EQ(base64UrlEncode(std::string("fo"), false), std::string("Zm8"));
  CHECK_EQ(base64UrlEncode(std::string("foo"), false), std::string("Zm9v"));
}

GNAP_TEST("crypto.ct_compare", "constant-time equality semantics") {
  CHECK(constantTimeEquals("same-value", "same-value"));
  CHECK(!constantTimeEquals("same-value", "same-valux"));
  CHECK(!constantTimeEquals("short", "longer-value"));
  const std::array<std::uint8_t, 32> a = sha256("abc");
  std::array<std::uint8_t, 32> b = a;
  CHECK(constantTimeEquals(a.data(), a.size(), b.data(), b.size()));
  b[0] ^= 0x01;
  CHECK(!constantTimeEquals(a.data(), a.size(), b.data(), b.size()));
}

GNAP_TEST("crypto.hmac_sha256", "openssl cross-check vector") {
  const auto mac = hmacSha256("gnap-test-key", "proof-message");
  CHECK_EQ(toHex(mac),
           std::string("61dc6473771d4bb3cd9146543c1e2accdf316e1c1b9d7fa941d9ac68da665b63"));
  CHECK_EQ(base64UrlDigest(mac),
           std::string("Ydxkc3cdS7PNkUZUPB4qzN8xbhwbnX-pQdmsaNpmW2M"));
}

GNAP_TEST("crypto.random", "tokens are unique and url-safe") {
  std::string first = randomToken(32);
  std::string second = randomToken(32);
  CHECK_NE(first, second);
  CHECK_EQ(first.size(), 43u);  // 32 bytes -> 43 unpadded base64url chars
  for (char c : first) {
    const bool safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                      (c >= '0' && c <= '9') || c == '-' || c == '_';
    CHECK(safe);
  }
}

GNAP_TEST("crypto.deterministic_rng", "fixture streams are distinct") {
  gnap_test_support::DeterministicRng rng;
  std::uint8_t a[16]{};
  std::uint8_t b[16]{};
  rng(a, sizeof(a));
  rng(b, sizeof(b));
  bool differs = false;
  for (std::size_t i = 0; i < sizeof(a); ++i) differs |= (a[i] != b[i]);
  CHECK(differs);
}
