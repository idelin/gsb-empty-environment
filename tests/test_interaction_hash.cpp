// SPDX-License-Identifier: MIT
// Covers RFC 9635 section 4.2.3 interaction hash: canonical construction,
// known vectors (independently computed with OpenSSL), constant-time
// verification and forgery/tamper rejection.
#include <string>

#include "gnap/interaction.hpp"
#include "gnap/sha256.hpp"
#include "mini_test.hpp"

using namespace gnap;

namespace {

InteractionHashInput specVectorA() {
  return InteractionHashInput{
      "LKLTI25DK82FX4T4QFZC",
      "MBDOFXG4Y5CVJCX821LH",
      "4IFWWIKYBC2PQ6U56NL1",
      "https://server.example.com/gnap"};
}

InteractionHashInput simpleVectorB() {
  return InteractionHashInput{"client-nonce-0001", "server-nonce-0002",
                              "interact-ref-0003",
                              "https://auth.example.com/grant"};
}

}  // namespace

GNAP_TEST("interaction_hash.vectors", "matches OpenSSL-derived vector A") {
  const InteractionHashInput input = specVectorA();
  const std::string base = interactionHashBase(input);
  CHECK_EQ(sha256Hex(base),
           std::string("aa6a48aa20a0b2ab104361a695587f923cb8c4434b19da38cd6f407f027346d9"));
  CHECK_EQ(computeInteractionHash(input),
           std::string("qmpIqiCgsqsQQ2GmlVh_kjy4xENLGdo4zW9AfwJzRtk"));
}

GNAP_TEST("interaction_hash.vectors", "matches OpenSSL-derived vector B") {
  const InteractionHashInput input = simpleVectorB();
  CHECK_EQ(sha256Hex(interactionHashBase(input)),
           std::string("ca45af7d4f9b5719af13cd1d5eab24d61d748008a8bb15809e3e4f8320456dd6"));
  CHECK_EQ(computeInteractionHash(input),
           std::string("ykWvfU-bVxmvE80dXqsk1h10gAiouxWAnj5PgyBFbdY"));
}

GNAP_TEST("interaction_hash.construction", "uses single LF separators and no trailing newline") {
  const InteractionHashInput input = simpleVectorB();
  const std::string base = interactionHashBase(input);
  const std::string expected =
      "client-nonce-0001\n"
      "server-nonce-0002\n"
      "interact-ref-0003\n"
      "https://auth.example.com/grant";
  CHECK_EQ(base, expected);
  CHECK(base.back() != '\n');
  int newline_count = 0;
  for (char c : base) newline_count += (c == '\n');
  CHECK_EQ(newline_count, 3);
}

GNAP_TEST("interaction_hash.verify", "accepts the genuine hash") {
  const InteractionHashInput input = specVectorA();
  CHECK(verifyInteractionHash(input, computeInteractionHash(input)));
}

GNAP_TEST("interaction_hash.verify", "accepts padded base64 encoding too") {
  const InteractionHashInput input = simpleVectorB();
  const auto digest = sha256(interactionHashBase(input));
  const std::string padded = base64Encode(digest.data(), digest.size(), true);
  CHECK(verifyInteractionHash(input, padded));
}

GNAP_TEST("interaction_hash.forgery", "rejects a flipped hash character") {
  const InteractionHashInput input = specVectorA();
  std::string forged = computeInteractionHash(input);
  forged[0] = (forged[0] == 'A') ? 'B' : 'A';
  CHECK(!verifyInteractionHash(input, forged));
}

GNAP_TEST("interaction_hash.forgery", "rejects an empty or malformed hash") {
  const InteractionHashInput input = specVectorA();
  CHECK(!verifyInteractionHash(input, ""));
  CHECK(!verifyInteractionHash(input, "not-a-valid-hash!!!"));
  CHECK(!verifyInteractionHash(input, "AAAA"));  // wrong digest length
}

GNAP_TEST("interaction_hash.tamper", "client nonce swap breaks verification (session fixation)") {
  const InteractionHashInput honest = specVectorA();
  const std::string hash = computeInteractionHash(honest);
  InteractionHashInput attacker = honest;
  attacker.client_nonce = "attacker-chosen-nonce";
  CHECK(!verifyInteractionHash(attacker, hash));
}

GNAP_TEST("interaction_hash.tamper", "server nonce swap breaks verification") {
  const InteractionHashInput honest = specVectorA();
  const std::string hash = computeInteractionHash(honest);
  InteractionHashInput tampered = honest;
  tampered.server_nonce = "MBDOFXG4Y5CVJCX821LH-EVIL";
  CHECK(!verifyInteractionHash(tampered, hash));
}

GNAP_TEST("interaction_hash.tamper", "interact_ref tampering breaks verification") {
  const InteractionHashInput honest = specVectorA();
  const std::string hash = computeInteractionHash(honest);
  InteractionHashInput tampered = honest;
  tampered.interact_ref = "4IFWWIKYBC2PQ6U56NL2";  // one-char tweak
  CHECK(!verifyInteractionHash(tampered, hash));
  // And a callback carrying the tampered ref + original hash is rejected by
  // the client-side check.
  std::string ref;
  std::string supplied;
  const std::string url = buildInteractionCallbackUrl(
      "https://client.example.net/return/123455", tampered.interact_ref, hash);
  CHECK(parseInteractionCallback(url, ref, supplied));
  CHECK_EQ(ref, std::string("4IFWWIKYBC2PQ6U56NL2"));
  // The client rebuilds the base with the ref it received from the callback;
  // the tampered ref makes the original hash fail constant-time comparison.
  const InteractionHashInput client_view{honest.client_nonce,
                                         honest.server_nonce, ref,
                                         honest.grant_endpoint};
  CHECK(!verifyInteractionHash(client_view, supplied));
}

GNAP_TEST("interaction_hash.tamper", "wrong grant endpoint URL breaks verification") {
  const InteractionHashInput honest = specVectorA();
  const std::string hash = computeInteractionHash(honest);
  InteractionHashInput wrong_endpoint = honest;
  wrong_endpoint.grant_endpoint = "https://evil.example.com/gnap";
  CHECK(!verifyInteractionHash(wrong_endpoint, hash));
}

GNAP_TEST("interaction_hash.callback_url", "builds and parses callback parameters") {
  const std::string url = buildInteractionCallbackUrl(
      "https://client.example/finish", "ref-123", "hash_ABC-xyz");
  CHECK(url.find("interact_ref=ref-123") != std::string::npos);
  CHECK(url.find("hash=hash_ABC-xyz") != std::string::npos);
  std::string ref;
  std::string hash;
  CHECK(parseInteractionCallback(url, ref, hash));
  CHECK_EQ(ref, std::string("ref-123"));
  CHECK_EQ(hash, std::string("hash_ABC-xyz"));
}

GNAP_TEST("interaction_hash.callback_url", "preserves existing query parameters") {
  const std::string url = buildInteractionCallbackUrl(
      "https://client.example/finish?state=abc", "ref", "h");
  CHECK(url.find("state=abc&") != std::string::npos);
  CHECK(url.find("interact_ref=ref") != std::string::npos);
}

GNAP_TEST("interaction_hash.methods", "only sha-256 family is supported") {
  CHECK(supportedInteractionHashMethod(""));
  CHECK(supportedInteractionHashMethod("sha-256"));
  CHECK(supportedInteractionHashMethod("sha256"));
  CHECK(!supportedInteractionHashMethod("sha3-512"));
}
