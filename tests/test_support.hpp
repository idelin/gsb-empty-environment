// SPDX-License-Identifier: MIT
// Shared deterministic fixtures and an HMAC stand-in for the injected
// asymmetric key-proof verifier. The HMAC callback exercises the exact
// injection boundary used by real JWS / RFC 9421 verifiers.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "gnap/gnap_server.hpp"
#include "gnap/sha256.hpp"

#include "mini_test.hpp"

namespace gnap_test_support {

/// Deterministic CSPRNG stand-in: every call produces a distinct byte stream.
struct DeterministicRng {
  std::uint64_t call = 0;

  void operator()(std::uint8_t* out, std::size_t len) {
    for (std::size_t i = 0; i < len; ++i) {
      std::uint64_t x = call * 0x9e3779b97f4a7c15ULL +
                        static_cast<std::uint64_t>(i + 1) *
                            0xbf58476d1ce4e5b9ULL;
      x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
      x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
      x ^= x >> 31;
      out[i] = static_cast<std::uint8_t>(x & 0xffu);
    }
    ++call;
  }
};

struct FakeClock {
  std::int64_t now_seconds = 1'700'000'000;

  std::int64_t operator()() const { return now_seconds; }
  void advance(std::int64_t seconds) { now_seconds += seconds; }
};

/// Test key-proof verifier: maps key ids to HMAC secrets (simulating trusted
/// public keys) and returns a stable fingerprint per key id.
struct HmacKeyVerifier {
  std::map<std::string, std::string> secrets;
  std::map<std::string, std::string> fingerprints;

  HmacKeyVerifier() {
    secrets["client-key-1"] = "secret-client-key-1";
    secrets["client-key-2"] = "secret-client-key-2";
    fingerprints["client-key-1"] = "fp-client-key-1";
    fingerprints["client-key-2"] = "fp-client-key-2";
  }

  gnap::KeyProofVerdict operator()(const gnap::KeyProofRequest& req) const {
    auto secret_it = secrets.find(req.key_id);
    if (secret_it == secrets.end()) {
      return gnap::KeyProofVerdict{false, "", "unknown key id " + req.key_id};
    }
    const auto mac = gnap::hmacSha256(secret_it->second, req.message);
    const std::string signature =
        gnap::base64UrlEncode(mac.data(), mac.size(), false);
    if (!gnap::constantTimeEquals(signature, req.signature)) {
      return gnap::KeyProofVerdict{false, "", "signature mismatch"};
    }
    gnap::KeyProofVerdict verdict;
    verdict.valid = true;
    auto fp_it = fingerprints.find(req.key_id);
    verdict.key_fingerprint =
        fp_it != fingerprints.end() ? fp_it->second : "fp-" + req.key_id;
    return verdict;
  }

  std::string sign(const std::string& key_id,
                   const std::string& message) const {
    return gnap::base64UrlDigest(
        gnap::hmacSha256(secrets.at(key_id), message));
  }

  gnap::KeyProof proof(const std::string& key_id,
                      const std::string& message) const {
    return gnap::KeyProof{key_id, "jws", message, sign(key_id, message)};
  }
};

inline gnap::ServerOptions testOptions(DeterministicRng& rng,
                                       FakeClock& clock) {
  gnap::ServerOptions options;
  options.issuer_base_url = "https://as.example.com";
  options.continue_ttl_seconds = 600;
  options.interaction_ttl_seconds = 300;
  options.token_ttl_seconds = 3600;
  options.poll_wait_seconds = 5;
  options.random_bytes = [&rng](std::uint8_t* out, std::size_t len) {
    rng(out, len);
  };
  options.now = [&clock]() { return clock.now_seconds; };
  return options;
}

inline std::vector<gnap::TokenRequest> defaultTokens() {
  gnap::TokenRequest payments;
  payments.label = "payments";
  payments.scope = {"payments:read", "payments:write"};
  payments.bearer = false;
  payments.expires_in = 3600;

  gnap::TokenRequest read;
  read.label = "read";
  read.scope = {"profile:read"};
  read.bearer = false;

  gnap::TokenRequest metrics;
  metrics.label = "metrics";
  metrics.scope = {"metrics:read"};
  metrics.bearer = true;

  return {payments, read, metrics};
}

/// Standard interactive grant request using the spec-style fixed client nonce.
inline gnap::GrantRequest interactiveRequest(
    const HmacKeyVerifier& verifier,
    const std::string& key_id = "client-key-1",
    const std::string& client_nonce = "LKLTI25DK82FX4T4QFZC",
    const std::string& grant_endpoint = "https://server.example.com/gnap",
    const std::string& finish_uri = "https://client.example.net/return/123455",
    const std::vector<gnap::TokenRequest>& tokens = defaultTokens()) {
  gnap::GrantRequest request;
  request.grant_endpoint = grant_endpoint;
  request.client_key = {key_id, "jws",
                        "{\"kty\":\"OKP\",\"kid\":\"" + key_id + "\"}"};
  const std::string message =
      gnap::proofMessage({"grant-create", grant_endpoint, key_id});
  request.key_proof = verifier.proof(key_id, message);
  request.tokens = tokens;
  request.interaction = {
      "redirect", finish_uri, client_nonce, "sha-256"};
  return request;
}

/// Build a key proof for a continue request over the canonical framing that
/// binds grant id, endpoint, generation token and interact ref.
inline gnap::KeyProof continueProof(const HmacKeyVerifier& verifier,
                                    const std::string& key_id,
                                    const std::string& grant_id,
                                    const std::string& endpoint_url,
                                    const std::string& continue_token,
                                    const std::string& interact_ref = "") {
  const std::string message = gnap::proofMessage(
      {"continue", grant_id, endpoint_url, continue_token, interact_ref});
  return verifier.proof(key_id, message);
}

inline gnap::KeyProof manageProof(const HmacKeyVerifier& verifier,
                                   const std::string& key_id,
                                   const std::string& grant_id,
                                   const std::string& label,
                                   const std::string& manage_uri) {
  const std::string message = gnap::proofMessage(
      {"token-manage", grant_id, label, manage_uri});
  return verifier.proof(key_id, message);
}

inline gnap::KeyProof tokenUseProof(const HmacKeyVerifier& verifier,
                                    const std::string& key_id,
                                    const std::string& grant_id,
                                    const std::string& label,
                                    const std::string& token_value) {
  const std::string message = gnap::proofMessage(
      {"token-use", grant_id, label, token_value});
  return verifier.proof(key_id, message);
}

/// Drive the full happy path up to Approved and return the key artifacts.
struct HappyPath {
  std::string grant_id;
  gnap::GrantCreated created;
  gnap::InteractionCallback callback;
  gnap::ContinueResponse approved;
  std::string client_nonce;
};

inline HappyPath runInteractiveHappyPath(gnap::GnapAuthorizationServer& server,
                                        const HmacKeyVerifier& verifier,
                                        const gnap::GrantRequest& request) {
  HappyPath path;
  path.client_nonce = request.interaction.client_nonce;
  auto created = server.createGrant(request);
  if (!created.ok()) {
    throw gnap_test::Failure("createGrant failed: " +
                             created.status.message);
  }
  path.created = *created;
  path.grant_id = created->grant_id;

  auto completed = server.completeInteraction(path.grant_id, true);
  if (!completed.ok()) {
    throw gnap_test::Failure("completeInteraction failed: " +
                             completed.status.message);
  }
  path.callback = *completed;

  gnap::ContinueRequest continue_request;
  continue_request.endpoint_url = path.created.continue_credential.uri;
  continue_request.continue_token = path.created.continue_credential.token;
  continue_request.interact_ref = path.callback.interact_ref;
  continue_request.key_proof =
      continueProof(verifier, "client-key-1", path.grant_id,
                     continue_request.endpoint_url,
                     continue_request.continue_token,
                     continue_request.interact_ref);
  auto continued = server.continueGrant(continue_request);
  if (!continued.ok()) {
    throw gnap_test::Failure("continueGrant failed: " +
                             continued.status.message);
  }
  path.approved = *continued;
  return path;
}

}  // namespace gnap_test_support
