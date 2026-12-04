// Embedding example for the acme_core state-machine library.
//
// It wires the two mandatory injected callbacks with a tiny self-contained
// SHA-256 (RFC 7638 thumbprint). In a production gateway you would replace
// the verifier/thumbprinter with OpenSSL / Security.framework / etc. and drive
// the real http-01/dns-01/tls-alpn-01 provers.
//
// Build: cmake -S . -B build && cmake --build build --target acme_example

#include "acme/gateway.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

uint32_t rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

void sha256(const uint8_t* data, size_t len, uint8_t out[32]) {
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
  uint64_t bits = static_cast<uint64_t>(len) * 8;
  size_t padded = len + 1 + 8;
  while (padded % 64) ++padded;
  std::vector<uint8_t> buf(padded, 0);
  std::memcpy(buf.data(), data, len);
  buf[len] = 0x80;
  for (int i = 0; i < 8; ++i) buf[padded - 1 - i] = (bits >> (8 * i)) & 0xff;
  for (size_t block = 0; block < padded; block += 64) {
    uint32_t w[64];
    for (int t = 0; t < 16; ++t)
      w[t] = (buf[block + 4 * t] << 24) | (buf[block + 4 * t + 1] << 16) |
             (buf[block + 4 * t + 2] << 8) | buf[block + 4 * t + 3];
    for (int t = 16; t < 64; ++t) {
      uint32_t s0 = rotr32(w[t - 15], 7) ^ rotr32(w[t - 15], 18) ^ (w[t - 15] >> 3);
      uint32_t s1 = rotr32(w[t - 2], 17) ^ rotr32(w[t - 2], 19) ^ (w[t - 2] >> 10);
      w[t] = w[t - 16] + s0 + w[t - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5],
             g = h[6], hh = h[7];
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
    out[4 * i] = (h[i] >> 24) & 0xff;
    out[4 * i + 1] = (h[i] >> 16) & 0xff;
    out[4 * i + 2] = (h[i] >> 8) & 0xff;
    out[4 * i + 3] = h[i] & 0xff;
  }
}

std::string thumbprint(const acme::Json& jwk) {
  std::string canonical = jwk.canonicalDump();
  uint8_t digest[32];
  sha256(reinterpret_cast<const uint8_t*>(canonical.data()), canonical.size(), digest);
  return acme::encodeBase64Url(digest, 32);
}

const acme::Challenge* findHttp01(const acme::Order& order) {
  for (const auto& authz : order.authzs)
    for (const auto& challenge : authz.challenges)
      if (challenge.type == acme::kChallengeHttp01) return &challenge;
  return nullptr;
}

}  // namespace

int main() {
  using namespace acme;

  GatewayConfig config;
  config.baseUrl = "https://ca.example.com/acme";
  config.thumbprint = [](const Json& jwk) { return thumbprint(jwk); };
  // A real deployment injects an asymmetric JWS verifier here:
  //   config.verifyJws = [](const JwsVerifyInput& in) { return opensslVerify(in); };
  config.issueCert = [](const Order& order, const std::string& csr)
      -> Result<std::string> {
    if (csr.empty()) return Result<std::string>::failure(fail(Err::CsrMissing));
    return Result<std::string>::success("-----BEGIN CERTIFICATE-----\n...\n" +
                                         order.id + "\n-----END CERTIFICATE-----\n");
  };

  Gateway gateway(config);

  Json jwk = Json::object();
  jwk.set("kty", Json("EC"));
  jwk.set("crv", Json("P-256"));
  jwk.set("x", Json("example-public-x-coordinate"));
  jwk.set("y", Json("example-public-y-coordinate"));

  Account account = gateway.registerAccount(jwk, {"mailto:ca-ops@example.com"}).value();
  std::printf("account kid : %s\n", account.url.c_str());
  std::printf("key thumb   : %s (version %llu)\n", account.thumbprint.c_str(),
              static_cast<unsigned long long>(account.keyVersion));

  Order order = gateway.createOrder(account.url, {"www.example.com"}).value();
  std::printf("order       : %s status=%s\n", order.id.c_str(),
              orderStatusName(order.status));

  const Challenge* challenge = findHttp01(order);
  std::string keyAuthorization =
      challenge->token + "." + account.thumbprint;
  std::printf("http-01 bind: %s\n", keyAuthorization.c_str());

  auto proof = gateway.submitChallengeProof(challenge->id, keyAuthorization);
  if (!proof.ok()) {
    std::printf("challenge rejected: %s\n", proof.detail().c_str());
    return 1;
  }
  Order ready = gateway.getOrder(order.id).value();
  std::printf("after proof : order status=%s\n", orderStatusName(ready.status));

  auto finalized =
      gateway.finalizeOrder(order.id, account.url, encodeBase64Url("der-csr"));
  if (!finalized.ok()) {
    std::printf("finalize blocked: %s\n", toString(finalized.code()));
    return 1;
  }
  std::printf("finalized   : order status=%s cert=%zu bytes\n",
              orderStatusName(finalized.value().status),
              finalized.value().certificate.size());

  // Nonce pool quick demonstration.
  std::string nonce = gateway.issueNonce();
  std::printf("nonce       : %s consumable once=%d replay=%d\n", nonce.c_str(),
              gateway.noncePool().consume(nonce).ok(),
              gateway.noncePool().consume(nonce).code() == Err::NonceReplay);

  std::printf("embedding example completed successfully\n");
  return 0;
}
