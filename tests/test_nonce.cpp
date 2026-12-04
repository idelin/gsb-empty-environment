#include "test_util.hpp"

using namespace acme;
using namespace acme_test;

ACME_TEST(sha256_known_answer_vectors) {
  CHECK_STR_EQ(sha256Hex(""),
               "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  CHECK_STR_EQ(sha256Hex("abc"),
               "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  CHECK_STR_EQ(sha256Hex("The quick brown fox jumps over the lazy dog"),
               "d7a8fbb307d7809469ca9abcb0082e4f8d5651e46d3cdb762d02d0bf37c9e592");

  // HMAC-SHA256 RFC 4231 case 1 style sanity (key=0x0b*20, data="Hi There").
  std::string key(20, '\x0b');
  std::vector<uint8_t> mac =
      hmacSha256(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                 reinterpret_cast<const uint8_t*>("Hi There"), 8);
  std::string hex;
  static const char* hx = "0123456789abcdef";
  for (uint8_t b : mac) {
    hex.push_back(hx[b >> 4]);
    hex.push_back(hx[b & 0xF]);
  }
  CHECK_STR_EQ(hex,
               "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
}

ACME_TEST(base64url_roundtrip_and_alphabet) {
  Bytes raw = {0x00, 0x01, 0xFE, 0xFF, 0x10, 0x20};
  std::string encoded = encodeBase64Url(raw);
  CHECK(encoded.find('+') == std::string::npos);
  CHECK(encoded.find('/') == std::string::npos);
  CHECK(encoded.find('=') == std::string::npos);
  auto decoded = decodeBase64Url(encoded);
  CHECK_OK(decoded);
  CHECK(decoded.value() == raw);

  auto bad = decodeBase64Url("not base64!!");
  CHECK(!bad.ok());
  CHECK_EQ(static_cast<int>(bad.code()), static_cast<int>(Err::BadBase64));
}

ACME_TEST(nonce_pool_issue_consume_replay_and_forgery) {
  FakeClock clock(1000);
  DeterministicRng rng;
  NoncePool pool(clock, rng.callback(), NonceConfig{});

  std::string first = pool.issue();
  std::string second = pool.issue();
  CHECK(first != second);
  CHECK_EQ(first.size(), 22u);  // 16 random bytes -> unpadded base64url
  CHECK_EQ(pool.activeSize(), 2u);

  CHECK(pool.consume(first).ok());
  CHECK_EQ(pool.activeSize(), 1u);
  CHECK_EQ(pool.tombstoneSize(), 1u);

  // Replay of an already consumed token is explicitly classified.
  Status replay = pool.consume(first);
  CHECK(!replay.ok());
  CHECK_EQ(static_cast<int>(replay.code()), static_cast<int>(Err::NonceReplay));

  // A token never issued is a forged/spoofed nonce.
  Status forged = pool.consume("AAAAAAAAAAAAAAAAAAAAAA");
  CHECK(!forged.ok());
  CHECK_EQ(static_cast<int>(forged.code()), static_cast<int>(Err::NonceUnknown));

  // The other live token still works.
  CHECK(pool.consume(second).ok());
}

ACME_TEST(nonce_pool_expiry) {
  FakeClock clock(0);
  DeterministicRng rng;
  NonceConfig cfg;
  cfg.ttlSeconds = 600;
  NoncePool pool(clock, rng.callback(), cfg);

  std::string token = pool.issue();  // expires at 600
  clock.advance(599);
  CHECK(pool.consume(token).ok());  // consumed within window; tombstone to 600

  // Tombstone past its window is no longer classified as a live replay.
  clock.advance(2);  // now 601 (> tombstone expiry 600)
  Status tombstoneExpired = pool.consume(token);
  CHECK(!tombstoneExpired.ok());
  CHECK_EQ(static_cast<int>(tombstoneExpired.code()),
           static_cast<int>(Err::NonceExpired));

  // A fresh token issued at t=601 expires 600s later while still active.
  std::string late = pool.issue();  // expiry 1201
  clock.advance(600);                // now 1201
  Status lateExpired = pool.consume(late);
  CHECK(!lateExpired.ok());
  CHECK_EQ(static_cast<int>(lateExpired.code()),
           static_cast<int>(Err::NonceExpired));
}

ACME_TEST(nonce_pool_issues_many_unique_tokens) {
  FakeClock clock(1);
  DeterministicRng rng;
  NonceConfig cfg;
  cfg.maxActive = 5000;
  NoncePool pool(clock, rng.callback(), cfg);
  std::map<std::string, int> seen;
  for (int i = 0; i < 2000; ++i) {
    std::string token = pool.issue();
    CHECK(seen.emplace(token, 1).second);
  }
  CHECK_EQ(pool.activeSize(), 2000u);
  CHECK_EQ(pool.purgeExpired(), 0u);
}
