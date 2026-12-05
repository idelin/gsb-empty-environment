// SPDX-License-Identifier: MIT
//
// Self-contained GNAP RFC 9635 core walkthrough built on the public API.
// It simulates the AS core, an injected HMAC key-proof verifier (a stand-in
// for JWS / RFC 9421 signature verification), a redirect interaction with
// hash validation, continue-token rotation/replay, cross-grant mixing and
// per-token isolation. Exit code is 0 only when every check holds.
#include <cstdio>
#include <string>
#include <vector>

#include "gnap/gnap_server.hpp"
#include "gnap/interaction.hpp"
#include "gnap/sha256.hpp"

using namespace gnap;

namespace {

int g_failures = 0;

void check(bool condition, const std::string& label) {
  std::printf("  [%s] %s\n", condition ? "ok" : "FAIL", label.c_str());
  if (!condition) ++g_failures;
}

// Injected signature-verification callback. In a real AS this verifies the
// client's JWS / HTTP Message Signature against the registered public key.
struct DemoKeyVerifier {
  static constexpr const char* kSecret = "demo-client-secret";

  KeyProofVerdict operator()(const KeyProofRequest& req) const {
    const auto mac = hmacSha256(kSecret, req.message);
    const std::string expected = base64UrlDigest(mac);
    if (!constantTimeEquals(expected, req.signature)) {
      return {false, "", "demo verifier: bad signature"};
    }
    return {true, "fp-demo-client-key", "verified"};
  }

  KeyProof sign(const std::string& context_parts) const {
    return {"demo-client-key", "jws", context_parts,
            base64UrlDigest(hmacSha256(kSecret, context_parts))};
  }
};

TokenRequest namedToken(const std::string& label,
                        std::vector<std::string> scope, bool bearer) {
  TokenRequest token;
  token.label = label;
  token.scope = std::move(scope);
  token.bearer = bearer;
  return token;
}

KeyProof continueProof(const DemoKeyVerifier& signer,
                        const std::string& grant_id,
                        const std::string& endpoint,
                        const std::string& token,
                        const std::string& ref) {
  return signer.sign(
      proofMessage({"continue", grant_id, endpoint, token, ref}));
}

KeyProof manageProof(const DemoKeyVerifier& signer,
                     const std::string& grant_id, const std::string& label,
                     const std::string& manage_uri) {
  return signer.sign(
      proofMessage({"token-manage", grant_id, label, manage_uri}));
}

KeyProof useProof(const DemoKeyVerifier& signer, const std::string& grant_id,
                   const std::string& label, const std::string& value) {
  return signer.sign(proofMessage({"token-use", grant_id, label, value}));
}

}  // namespace

int main() {
  std::printf("gnap-cpp RFC 9635 core demo\n");

  DemoKeyVerifier verifier;
  GnapAuthorizationServer server(verifier);

  const std::string grant_endpoint = "https://as.example.com/gnap";
  const std::string client_nonce = "demo-client-nonce-0001";

  GrantRequest request;
  request.grant_endpoint = grant_endpoint;
  request.client_key = {"demo-client-key", "jws",
                        "{\"kty\":\"OKP\",\"crv\":\"Ed25519\"}"};
  request.key_proof = verifier.sign(
      proofMessage({"grant-create", grant_endpoint, "demo-client-key"}));
  request.tokens = {
      namedToken("payments", {"payments:read", "payments:write"}, false),
      namedToken("profile", {"profile:read"}, false),
      namedToken("metrics", {"metrics:read"}, true)};
  request.interaction = {"redirect", "https://client.example.com/finish",
                        client_nonce, "sha-256"};

  std::printf("\n1) createGrant binds the client key proof\n");
  auto created = server.createGrant(request);
  check(created.ok(), "grant created after injected key-proof verification");
  if (!created.ok()) {
    std::printf("    error: %s\n", created.status.message.c_str());
    return 1;
  }
  const std::string grant_id = created->grant_id;
  const std::string continue_uri = created->continue_credential.uri;
  std::printf("    grant=%s state=%s continue_gen=%llu\n", grant_id.c_str(),
              toString(created->state),
              static_cast<unsigned long long>(
                  created->continue_credential.generation));
  check(created->state == GrantState::Pending,
        "redirect interaction opens the pending state");
  check(!created->server_nonce.empty() && !created->interact_ref.empty(),
        "AS issued server nonce and interact_ref");

  std::printf("\n2) interaction callback hash (SHA-256, constant-time verify)\n");
  auto callback = server.completeInteraction(grant_id, true);
  check(callback.ok(), "resource owner approved the interaction");
  std::string cb_ref, cb_hash;
  check(parseInteractionCallback(callback->callback_url, cb_ref, cb_hash),
        "callback URL carries interact_ref and hash");
  const InteractionHashInput hash_input{client_nonce, callback->server_nonce,
                                        cb_ref, grant_endpoint};
  check(verifyInteractionHash(hash_input, cb_hash),
        "client recomputes and accepts the interaction hash");
  std::string forged = cb_hash;
  forged[0] = (forged[0] == 'A') ? 'B' : 'A';
  check(!verifyInteractionHash(hash_input, forged),
        "forged hash is rejected");

  std::printf("\n3) continue token single-use rotation and replay\n");
  const std::string token_v1 = created->continue_credential.token;
  ContinueRequest poll;
  poll.endpoint_url = continue_uri;
  poll.continue_token = token_v1;
  poll.key_proof = continueProof(verifier, grant_id, continue_uri, token_v1,
                                 "");
  auto poll_response = server.continueGrant(poll);
  check(poll_response.ok() && poll_response->has_next_continue,
        "pending poll rotates to generation 2 with wait hint");
  const std::string token_v2 = poll_response->next_continue.token;

  auto replay_v1 = server.continueGrant(poll);
  check(!replay_v1.ok() &&
            replay_v1.status.code == ErrorCode::ContinueTokenReplayed,
        "replaying the old generation is rejected as replay");
  check(replay_v1.status.anomaly, "replay is flagged as an anomaly");

  ContinueRequest finish;
  finish.endpoint_url = continue_uri;
  finish.continue_token = token_v2;
  finish.interact_ref = cb_ref;
  finish.key_proof = continueProof(verifier, grant_id, continue_uri, token_v2,
                                   cb_ref);
  auto approved = server.continueGrant(finish);
  check(approved.ok() && approved->state == GrantState::Approved,
        "valid rotated token + interact_ref reaches approved");
  check(approved->tokens.size() == 3, "three named tokens issued");

  auto replay_v2 = server.continueGrant(finish);
  check(replay_v2.status.code == ErrorCode::ContinueTokenReplayed,
        "final-generation token is also single-use");

  std::printf("\n4) cross-grant instance mixing\n");
  auto other = server.createGrant(request);
  check(other.ok(), "second independent grant created");
  ContinueRequest cross;
  cross.endpoint_url = other->continue_credential.uri;
  cross.continue_token = token_v2;
  cross.key_proof = continueProof(verifier, grant_id, cross.endpoint_url,
                                 cross.continue_token, "");
  auto cross_result = server.continueGrant(cross);
  check(cross_result.status.code == ErrorCode::ContinueTokenCrossGrant,
        "token from grant 1 used at grant 2 endpoint is rejected");

  std::printf("\n5) per-token isolated rotation and precise revocation\n");
  const TokenView* payments = nullptr;
  const TokenView* profile = nullptr;
  const TokenView* metrics = nullptr;
  for (const TokenView& t : approved->tokens) {
    if (t.label == "payments") payments = &t;
    if (t.label == "profile") profile = &t;
    if (t.label == "metrics") metrics = &t;
  }
  check(payments != nullptr && profile != nullptr && metrics != nullptr,
        "all named tokens present");
  const std::string profile_value_before = profile->value;
  const std::string metrics_value_before = metrics->value;

  ManageRequest rotate_payments{
      payments->manage_uri, payments->manage_handle,
      manageProof(verifier, grant_id, "payments", payments->manage_uri)};
  auto rotated = server.rotateToken(rotate_payments);
  check(rotated.ok() && rotated->value_generation == 2,
        "payments token rotated through its independent manage handle");
  check(server.authenticateAccessToken(payments->value,
                                        useProof(verifier, grant_id,
                                                 "payments", payments->value))
            .status.code == ErrorCode::TokenRotated,
        "old payments value is invalid after rotation");
  check(server.authenticateAccessToken(
                rotated->value,
                useProof(verifier, grant_id, "payments", rotated->value))
            .ok(),
        "new payments value works with the bound key");
  check(server.authenticateAccessToken(profile_value_before,
                                       useProof(verifier, grant_id, "profile",
                                                profile_value_before))
            .ok(),
        "profile token unaffected by payments rotation");
  check(server.authenticateAccessToken(metrics_value_before, KeyProof{})
            .ok(),
        "bearer metrics token unaffected");

  ManageRequest revoke_profile{
      profile->manage_uri, profile->manage_handle,
      manageProof(verifier, grant_id, "profile", profile->manage_uri)};
  auto revoked = server.revokeToken(revoke_profile);
  check(revoked.ok() && revoked->lifecycle == TokenLifecycle::Revoked,
        "profile token precisely revoked");
  check(server.authenticateAccessToken(profile_value_before,
                                        useProof(verifier, grant_id, "profile",
                                                 profile_value_before))
            .status.code == ErrorCode::TokenRevoked,
        "revoked profile value is refused");
  auto rotate_revoked = server.rotateToken(revoke_profile);
  check(rotate_revoked.status.code == ErrorCode::TokenRevoked,
        "post-revocation ticket exchange is intercepted");
  check(server.authenticateAccessToken(metrics_value_before, KeyProof{})
            .ok(),
        "metrics still works after profile revocation");
  check(server.rotateToken(rotate_payments).ok(),
        "payments can rotate again independently");

  std::printf("\n6) anomaly audit log\n");
  const std::vector<Anomaly> anomalies = server.anomalies();
  std::printf("    %zu anomaly record(s):\n", anomalies.size());
  for (const Anomaly& a : anomalies) {
    std::printf("      - %s grant=%s\n", a.code.c_str(), a.grant_id.c_str());
  }
  check(server.hasAnomaly(anomaly::kContinueReplay), "replay anomaly logged");
  check(server.hasAnomaly(anomaly::kContinueCrossGrant),
        "cross-grant anomaly logged");
  check(server.hasAnomaly(anomaly::kTokenRotateRevoked),
        "revoked-rotation anomaly logged");

  std::printf("\n%s (%d check failure(s))\n", g_failures == 0 ? "DEMO OK" : "DEMO FAILED",
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
