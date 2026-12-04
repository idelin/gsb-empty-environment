#pragma once

#include "acme/gateway.hpp"
#include "acme/jws.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace acme_test {

// ---- Minimal test registry / assertion macros ----

struct TestCase {
  const char* name;
  std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> cases;
  return cases;
}

inline int register_test(const char* name, std::function<void()> fn) {
  registry().push_back(TestCase{name, std::move(fn)});
  return 0;
}

struct RunStats {
  int checks = 0;
  int failures = 0;
};

inline RunStats& stats() {
  static RunStats s;
  return s;
}

inline void reportFailure(const char* file, int line, const std::string& message) {
  ++stats().failures;
  std::printf("    FAIL %s:%d: %s\n", file, line, message.c_str());
}

// ---- Self-contained SHA-256 / HMAC-SHA256 (test crypto only) ----

inline uint32_t rotl32(uint32_t x, uint32_t n) { return (x << n) | (x >> (32 - n)); }
inline uint32_t rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

inline void sha256Digest(const uint8_t* data, size_t length, uint8_t out[32]) {
  static const uint32_t k[64] = {
      0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
      0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
      0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
      0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
      0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
      0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
      0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
      0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
      0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
      0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
      0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                   0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};

  uint64_t bitLength = static_cast<uint64_t>(length) * 8ULL;
  size_t padded = length + 1 + 8;  // 0x80 marker + 8-byte length suffix
  while (padded % 64 != 0) ++padded;
  std::vector<uint8_t> buffer(padded, 0);
  std::memcpy(buffer.data(), data, length);
  buffer[length] = 0x80;
  for (int i = 0; i < 8; ++i) {
    buffer[padded - 1 - i] =
        static_cast<uint8_t>((bitLength >> (8 * i)) & 0xFFu);
  }

  for (size_t block = 0; block < padded; block += 64) {
    uint32_t w[64];
    for (int t = 0; t < 16; ++t) {
      w[t] = (static_cast<uint32_t>(buffer[block + 4 * t]) << 24) |
             (static_cast<uint32_t>(buffer[block + 4 * t + 1]) << 16) |
             (static_cast<uint32_t>(buffer[block + 4 * t + 2]) << 8) |
             static_cast<uint32_t>(buffer[block + 4 * t + 3]);
    }
    for (int t = 16; t < 64; ++t) {
      uint32_t s0 = rotr32(w[t - 15], 7) ^ rotr32(w[t - 15], 18) ^ (w[t - 15] >> 3);
      uint32_t s1 = rotr32(w[t - 2], 17) ^ rotr32(w[t - 2], 19) ^ (w[t - 2] >> 10);
      w[t] = w[t - 16] + s0 + w[t - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int t = 0; t < 64; ++t) {
      uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
      uint32_t ch = (e & f) ^ (~e & g);
      uint32_t t1 = hh + s1 + ch + k[t] + w[t];
      uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
      uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      uint32_t t2 = s0 + maj;
      hh = g; g = f; f = e; e = d + t1;
      d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
  }
  for (int i = 0; i < 8; ++i) {
    out[4 * i] = static_cast<uint8_t>((h[i] >> 24) & 0xFF);
    out[4 * i + 1] = static_cast<uint8_t>((h[i] >> 16) & 0xFF);
    out[4 * i + 2] = static_cast<uint8_t>((h[i] >> 8) & 0xFF);
    out[4 * i + 3] = static_cast<uint8_t>(h[i] & 0xFF);
  }
}

inline std::array<uint8_t, 32> sha256Bytes(const std::string& input) {
  std::array<uint8_t, 32> digest{};
  sha256Digest(reinterpret_cast<const uint8_t*>(input.data()), input.size(),
               digest.data());
  return digest;
}

inline std::string sha256Hex(const std::string& input) {
  std::array<uint8_t, 32> d = sha256Bytes(input);
  static const char* hex = "0123456789abcdef";
  std::string out;
  out.resize(64);
  for (int i = 0; i < 32; ++i) {
    out[2 * i] = hex[d[i] >> 4];
    out[2 * i + 1] = hex[d[i] & 0x0F];
  }
  return out;
}

inline std::string rfc7638Thumb(const acme::Json& jwk) {
  std::string canonical = jwk.canonicalDump();
  std::array<uint8_t, 32> digest = sha256Bytes(canonical);
  return acme::encodeBase64Url(digest.data(), digest.size());
}

inline std::vector<uint8_t> hmacSha256(const uint8_t* key, size_t keyLength,
                                       const uint8_t* message, size_t messageLength) {
  constexpr size_t block = 64;
  std::vector<uint8_t> keyBlock(block, 0);
  if (keyLength > block) {
    auto digest = sha256Bytes(std::string(reinterpret_cast<const char*>(key), keyLength));
    std::memcpy(keyBlock.data(), digest.data(), 32);
  } else {
    std::memcpy(keyBlock.data(), key, keyLength);
  }
  std::vector<uint8_t> ipad(block), opad(block);
  for (size_t i = 0; i < block; ++i) {
    ipad[i] = keyBlock[i] ^ 0x36;
    opad[i] = keyBlock[i] ^ 0x5C;
  }
  std::string inner;
  inner.reserve(block + messageLength + 32);
  inner.append(reinterpret_cast<const char*>(ipad.data()), block);
  inner.append(reinterpret_cast<const char*>(message), messageLength);
  auto innerDigest = sha256Bytes(inner);
  std::string outer;
  outer.reserve(block + 32);
  outer.append(reinterpret_cast<const char*>(opad.data()), block);
  outer.append(reinterpret_cast<const char*>(innerDigest.data()), 32);
  auto outerDigest = sha256Bytes(outer);
  return std::vector<uint8_t>(outerDigest.data(), outerDigest.data() + 32);
}

// ---- Test key / crypto backend (a stand-in for real ES256/RSA verification) ----

struct TestKey {
  std::string label;
  std::array<uint8_t, 32> secret{};
  acme::Json jwk;
  std::string thumb;
};

class TestCrypto {
public:
  std::map<std::string, std::vector<uint8_t>> secretsByX;
  std::vector<TestKey> keys;

  TestKey makeKey(const std::string& label, uint64_t seed = 0) {
    TestKey key;
    key.label = label;
    std::string seedInput = label + "#" + std::to_string(seed);
    key.secret = sha256Bytes(seedInput);

    std::string xInput("x:");
    xInput.append(reinterpret_cast<const char*>(key.secret.data()), key.secret.size());
    std::string yInput("y:");
    yInput.append(reinterpret_cast<const char*>(key.secret.data()), key.secret.size());
    std::array<uint8_t, 32> xDigest = sha256Bytes(xInput);
    std::array<uint8_t, 32> yDigest = sha256Bytes(yInput);
    std::string x = acme::encodeBase64Url(xDigest.data(), xDigest.size());
    std::string y = acme::encodeBase64Url(yDigest.data(), yDigest.size());

    key.jwk = acme::Json::object();
    key.jwk.set("kty", acme::Json("EC"));
    key.jwk.set("crv", acme::Json("P-256"));
    key.jwk.set("x", acme::Json(x));
    key.jwk.set("y", acme::Json(y));
    key.thumb = rfc7638Thumb(key.jwk);

    secretsByX[x] = std::vector<uint8_t>(key.secret.data(), key.secret.data() + 32);
    keys.push_back(key);
    return key;
  }

  std::vector<uint8_t> signMac(const TestKey& key,
                               const std::string& signingInput) const {
    return hmacSha256(key.secret.data(), key.secret.size(),
                      reinterpret_cast<const uint8_t*>(signingInput.data()),
                      signingInput.size());
  }

  bool verify(const acme::JwsVerifyInput& input) const {
    if (input.jwk == nullptr || input.signature == nullptr) return false;
    const acme::Json* x = input.jwk->find("x");
    if (x == nullptr || !x->isString()) return false;
    auto it = secretsByX.find(x->asString());
    if (it == secretsByX.end()) return false;
    std::vector<uint8_t> mac =
        hmacSha256(it->second.data(), it->second.size(),
                   reinterpret_cast<const uint8_t*>(input.signingInput.data()),
                   input.signingInput.size());
    if (mac.size() != input.signature->size()) return false;
    return acme::constantTimeEqual(mac.data(), mac.size(),
                                   input.signature->data(),
                                   input.signature->size());
  }

  acme::JwsVerifier verifierCallback() {
    return [this](const acme::JwsVerifyInput& input) { return verify(input); };
  }

  acme::JwkThumbprinter thumbprintCallback() {
    return [](const acme::Json& jwk) { return rfc7638Thumb(jwk); };
  }
};

// ---- Deterministic RNG so generated tokens/nonces are stable per run ----

struct DeterministicRng {
  uint64_t state = 0x9e3779b97f4a7c15ULL;

  void operator()(uint8_t* out, size_t length) {
    for (size_t i = 0; i < length; ++i) {
      if ((i & 7) == 0) {
        uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        z ^= z >> 31;
        word = z;
      }
      out[i] = static_cast<uint8_t>(word >> (8 * (i & 7)));
    }
  }
  uint64_t word = 0;

  acme::RandomBytes callback() {
    return [this](uint8_t* out, size_t length) { (*this)(out, length); };
  }
};

// ---- JWS construction helpers ----

inline std::string b64(const std::string& bytes) {
  return acme::encodeBase64Url(reinterpret_cast<const uint8_t*>(bytes.data()),
                               bytes.size());
}

inline acme::Json makeProtectedHeader(const std::string& alg,
                                      const std::string& url,
                                      const std::string& nonce) {
  acme::Json header = acme::Json::object();
  header.set("alg", acme::Json(alg));
  header.set("url", acme::Json(url));
  header.set("nonce", acme::Json(nonce));
  return header;
}

inline std::string jwsCompact(const acme::Json& protectedHeader,
                              const std::string& payloadBytes,
                              const TestKey& key, const TestCrypto& crypto) {
  std::string protectedSegment = b64(protectedHeader.dump());
  std::string payloadSegment = b64(payloadBytes);
  std::string signingInput = protectedSegment + "." + payloadSegment;
  std::vector<uint8_t> signature = crypto.signMac(key, signingInput);
  std::string signatureSegment = acme::encodeBase64Url(signature);
  return protectedSegment + "." + payloadSegment + "." + signatureSegment;
}

inline acme::HttpRequest postRequest(const std::string& url,
                                     const std::string& compactBody) {
  acme::HttpRequest request;
  request.method = "POST";
  request.url = url;
  request.body = compactBody;
  return request;
}

// ---- Full gateway harness with injected test crypto and fake clock ----

enum class ProofMode { Ok, Fail, TamperObserved };

struct Harness {
  static constexpr int64_t kStart = 1'700'000'000;
  std::shared_ptr<acme::FakeClock> clock;
  TestCrypto crypto;
  DeterministicRng rng;
  acme::GatewayConfig config;
  std::unique_ptr<acme::Gateway> gw;
  std::string base = "https://acme.test";
  ProofMode proofMode;

  explicit Harness(ProofMode mode = ProofMode::Ok, int64_t start = kStart)
      : clock(std::make_shared<acme::FakeClock>(start)), proofMode(mode) {
    config.baseUrl = base;
    config.clock = clock;
    config.randomBytes = rng.callback();
    config.verifyJws = crypto.verifierCallback();
    config.thumbprint = crypto.thumbprintCallback();
    config.nonce.ttlSeconds = 600;
    config.orderTtl.orderTtlSeconds = 7 * 24 * 3600;
    config.orderTtl.authzTtlSeconds = 7 * 24 * 3600;

    if (mode == ProofMode::Ok) {
      config.checkProof = [](const acme::Challenge& challenge,
                            const std::string& expected) {
        acme::ProofCheckResult result;
        result.ok = true;
        result.observedKeyAuthorization = expected;
        result.detail = "simulated " + challenge.type + " proof satisfied";
        return result;
      };
    } else if (mode == ProofMode::Fail) {
      config.checkProof = [](const acme::Challenge& challenge,
                            const std::string&) {
        acme::ProofCheckResult result;
        result.ok = false;
        result.detail = "simulated " + challenge.type + " validation failure";
        return result;
      };
    } else {
      config.checkProof = [](const acme::Challenge&,
                            const std::string& expected) {
        acme::ProofCheckResult result;
        result.ok = true;
        result.observedKeyAuthorization = expected + "tampered";
        result.detail = "prover observed a wrong binding";
        return result;
      };
    }

    config.issueCert = [](const acme::Order& order, const std::string& csr)
        -> acme::Result<std::string> {
      if (csr.empty()) {
        return acme::Result<std::string>::failure(
            acme::fail(acme::Err::CsrMissing, "empty csr"));
      }
      return acme::Result<std::string>::success(
          "-----BEGIN CERTIFICATE-----\nFAKE-CERT-FOR-" + order.id +
          "\n-----END CERTIFICATE-----\n");
    };

    gw = std::make_unique<acme::Gateway>(config);
  }

  std::string url(const std::string& path) const { return base + path; }
  std::string mintNonce() { return gw->issueNonce(); }
  TestKey key(const std::string& label, uint64_t seed = 0) {
    return crypto.makeKey(label, seed);
  }

  acme::Account bootstrap(const acme::Json& jwk,
                          const std::vector<std::string>& contact = {}) {
    auto result = gw->registerAccount(jwk, contact);
    if (!result.ok()) {
      std::printf("    bootstrap account failed: %s\n", result.detail().c_str());
    }
    return result.value();
  }

  acme::HttpResponse sendKid(const std::string& requestUrl,
                              const std::string& kid,
                              const acme::Json& payload, const TestKey& key,
                              const std::string& nonce = {}) {
    std::string usedNonce = nonce.empty() ? mintNonce() : nonce;
    acme::Json header = makeProtectedHeader("ES256", requestUrl, usedNonce);
    header.set("kid", acme::Json(kid));
    std::string compact = jwsCompact(header, payload.dump(), key, crypto);
    return gw->process(postRequest(requestUrl, compact));
  }

  acme::HttpResponse sendJwk(const std::string& requestUrl,
                             const acme::Json& payload, const TestKey& key,
                             const std::string& nonce = {}) {
    std::string usedNonce = nonce.empty() ? mintNonce() : nonce;
    acme::Json header = makeProtectedHeader("ES256", requestUrl, usedNonce);
    header.set("jwk", key.jwk);
    std::string compact = jwsCompact(header, payload.dump(), key, crypto);
    return gw->process(postRequest(requestUrl, compact));
  }

  acme::HttpResponse sendPostAsGet(const std::string& requestUrl,
                                   const std::string& kid, const TestKey& key,
                                   const std::string& nonce = {}) {
    std::string usedNonce = nonce.empty() ? mintNonce() : nonce;
    acme::Json header = makeProtectedHeader("ES256", requestUrl, usedNonce);
    header.set("kid", acme::Json(kid));
    std::string compact = jwsCompact(header, "", key, crypto);
    return gw->process(postRequest(requestUrl, compact));
  }
};

}  // namespace acme_test

#define ACME_TEST(name)                                                                    \
  static void name##_body();                                                               \
  static int name##_registration =                                                        \
      ::acme_test::register_test(#name, &name##_body);                                   \
  static void name##_body()

#define CHECK(cond)                                                                         \
  do {                                                                                     \
    ++::acme_test::stats().checks;                                                         \
    if (!(cond)) {                                                                         \
      ::acme_test::reportFailure(__FILE__, __LINE__, std::string("CHECK failed: ") + #cond); \
    }                                                                                      \
  } while (0)

#define CHECK_EQ(a, b)                                                                     \
  do {                                                                                     \
    ++::acme_test::stats().checks;                                                         \
    auto checkA_ = (a);                                                                   \
    auto checkB_ = (b);                                                                   \
    if (!(checkA_ == checkB_)) {                                                           \
      char checkBuffer_[256];                                                             \
      std::snprintf(checkBuffer_, sizeof(checkBuffer_),                                    \
                     "CHECK_EQ failed: %s == %s (%.20lld vs %.20lld)", #a, #b,             \
                     static_cast<long long>(checkA_),                                      \
                     static_cast<long long>(checkB_));                                      \
      ::acme_test::reportFailure(__FILE__, __LINE__, checkBuffer_);                        \
    }                                                                                      \
  } while (0)

#define CHECK_STR_EQ(a, b)                                                                 \
  do {                                                                                     \
    ++::acme_test::stats().checks;                                                         \
    std::string checkA_ = (a);                                                             \
    std::string checkB_ = (b);                                                             \
    if (checkA_ != checkB_) {                                                              \
      ::acme_test::reportFailure(                                                          \
          __FILE__, __LINE__,                                                              \
          std::string("CHECK_STR_EQ failed: '") + checkA_ + "' != '" + checkB_ + "'");    \
    }                                                                                      \
  } while (0)

#define CHECK_OK(result)                                                                  \
  do {                                                                                     \
    ++::acme_test::stats().checks;                                                         \
    if (!(result).ok()) {                                                                  \
      ::acme_test::reportFailure(                                                          \
          __FILE__, __LINE__,                                                              \
          std::string("CHECK_OK failed: code=") +                                          \
              std::to_string(static_cast<int>((result).code())) + " detail=" +              \
              (result).detail());                                                          \
    }                                                                                      \
  } while (0)
