// SPDX-License-Identifier: MIT
// Full RFC 9635-style flow driven through the JSON wire codec and the public
// engine API, including the client-side interaction hash check and the three
// headline attack classes.
#include <string>

#include "gnap/codec.hpp"
#include "gnap/gnap_server.hpp"
#include "gnap/interaction.hpp"
#include "gnap/json.hpp"
#include "mini_test.hpp"
#include "test_support.hpp"

using namespace gnap;
using namespace gnap_test_support;

GNAP_TEST("e2e.gnap_flow", "create -> interaction hash callback -> continue -> multi-token management") {
  HmacKeyVerifier verifier;
  DeterministicRng rng;
  FakeClock clock;
  ServerOptions options = testOptions(rng, clock);
  GnapAuthorizationServer server(verifier, options);

  // Build the request through the JSON wire layer, exactly as an HTTP core
  // would receive a GNAP grant body.
  GrantRequest authored = interactiveRequest(verifier);
  const std::string wire_body = codec::grantRequestToWireJson(authored).dump();
  codec::GrantBody body;
  std::string parse_error;
  CHECK(codec::parseGrantBody(wire_body, body, parse_error));

  GrantRequest request;
  request.grant_endpoint = authored.grant_endpoint;
  request.client_key = body.client_key;
  request.tokens = body.tokens;
  request.interaction = body.interaction;
  request.key_proof = verifier.proof(
      request.client_key.key_id,
      proofMessage({"grant-create", request.grant_endpoint,
                    request.client_key.key_id}));

  auto created = server.createGrant(request);
  CHECK(created.ok());
  const std::string grant_id = created->grant_id;
  CHECK_EQ(created->state, GrantState::Pending);

  // AS completes the user interaction and produces the client redirect.
  auto callback_result = server.completeInteraction(grant_id, true);
  CHECK(callback_result.ok());
  const InteractionCallback& callback = *callback_result;

  // The browser lands on the client finish URI with interact_ref + hash.
  std::string callback_ref;
  std::string callback_hash;
  CHECK(parseInteractionCallback(callback.callback_url, callback_ref,
                               callback_hash));
  CHECK_EQ(callback_ref, callback.interact_ref);

  // Client independently recomputes the hash from its session values and does
  // a constant-time comparison before touching the continue endpoint.
  const InteractionHashInput client_hash_input{
      request.interaction.client_nonce, created->server_nonce, callback_ref,
      request.grant_endpoint};
  CHECK(verifyInteractionHash(client_hash_input, callback_hash));

  // A forged callback hash is rejected by the client validator.
  std::string forged_hash = callback_hash;
  forged_hash[forged_hash.size() - 1] =
      (forged_hash.back() == 'A') ? 'B' : 'A';
  CHECK(!verifyInteractionHash(client_hash_input, forged_hash));

  // Client calls the continue endpoint with the first-generation token.
  ContinueRequest continue_request;
  continue_request.endpoint_url = created->continue_credential.uri;
  continue_request.continue_token = created->continue_credential.token;
  continue_request.interact_ref = callback_ref;
  continue_request.key_proof = continueProof(
      verifier, "client-key-1", grant_id, continue_request.endpoint_url,
      continue_request.continue_token, callback_ref);
  auto approved = server.continueGrant(continue_request);
  CHECK(approved.ok());
  CHECK_EQ(approved->state, GrantState::Approved);

  // Serialize the token bundle exactly as the AS would over HTTP.
  const json::Value wire_response = codec::continueResponseToJson(*approved);
  const json::Value* wire_tokens = wire_response.find("access_token");
  CHECK(wire_tokens != nullptr);
  CHECK_EQ(wire_tokens->arrayItems().size(), 3u);

  // Find the payments token in the wire document and rotate it using the
  // independent manage handle carried in the JSON.
  const json::Value* payments_json = nullptr;
  for (const json::Value& token_json : wire_tokens->arrayItems()) {
    if (token_json.find("label")->stringValue() == "payments") {
      payments_json = &token_json;
    }
  }
  CHECK(payments_json != nullptr);
  const json::Value* manage_json = payments_json->find("manage");
  const std::string manage_uri = manage_json->find("uri")->stringValue();
  const std::string manage_handle =
      manage_json->find("access_token")->stringValue();

  ManageRequest rotate_request{
      manage_uri, manage_handle,
      manageProof(verifier, "client-key-1", grant_id, "payments",
                  manage_uri)};
  auto rotated = server.rotateToken(rotate_request);
  CHECK(rotated.ok());
  CHECK_EQ(rotated->value_generation, 2u);

  // The rotated value is usable at the resource boundary with the bound key.
  CHECK(server
            .authenticateAccessToken(
                rotated->value,
                tokenUseProof(verifier, "client-key-1", grant_id,
                              "payments", rotated->value))
            .ok());

  // The original continue token is now a replay attack.
  ContinueRequest replay = continue_request;
  replay.key_proof = continueProof(
      verifier, "client-key-1", grant_id, replay.endpoint_url,
      replay.continue_token, replay.interact_ref);
  CHECK_EQ(server.continueGrant(replay).status.code,
           ErrorCode::ContinueTokenReplayed);

  // The other two named tokens are still valid and independent.
  CHECK(server
            .authenticateAccessToken(approved->tokens[1].value,
                                     tokenUseProof(verifier, "client-key-1",
                                                   grant_id, "read",
                                                   approved->tokens[1].value))
            .ok());
  CHECK(server
            .authenticateAccessToken(approved->tokens[2].value, KeyProof{})
            .ok());

  // The anomaly log recorded the replay (and no spurious hash anomalies on
  // the honest path).
  CHECK(server.hasAnomaly(anomaly::kContinueReplay));
  bool hash_forgery_logged = false;
  for (const Anomaly& anomaly : server.anomalies()) {
    if (anomaly.code == anomaly::kInteractionHashForgery) {
      hash_forgery_logged = true;
    }
  }
  CHECK(!hash_forgery_logged);
}

GNAP_TEST("e2e.attack_matrix", "replay, cross-grant mixing, hash forgery and key mismatch all flagged") {
  HmacKeyVerifier verifier;
  DeterministicRng rng;
  FakeClock clock;
  ServerOptions options = testOptions(rng, clock);
  GnapAuthorizationServer server(verifier, options);

  auto grant_a = server.createGrant(interactiveRequest(verifier, "client-key-1",
                                                       "nonce-A"));
  auto grant_b = server.createGrant(interactiveRequest(verifier, "client-key-1",
                                                       "nonce-B"));
  CHECK(grant_a.ok());
  CHECK(grant_b.ok());

  // Cross-instance continue token mixing.
  ContinueRequest cross;
  cross.endpoint_url = grant_b->continue_credential.uri;
  cross.continue_token = grant_a->continue_credential.token;
  cross.key_proof = continueProof(verifier, "client-key-1", grant_a->grant_id,
                                 cross.endpoint_url, cross.continue_token, "");
  CHECK_EQ(server.continueGrant(cross).status.code,
           ErrorCode::ContinueTokenCrossGrant);

  // Hash forgery is a client-side check; the library rejects it constantly.
  const InteractionHashInput input{
      "nonce-A", grant_a->server_nonce, grant_a->interact_ref,
      "https://server.example.com/gnap"};
  CHECK(!verifyInteractionHash(input, "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"));

  // Key mismatch on grant A's continuation.
  auto done_a = server.completeInteraction(grant_a->grant_id, true);
  CHECK(done_a.ok());
  ContinueRequest key_attack;
  key_attack.endpoint_url = grant_a->continue_credential.uri;
  key_attack.continue_token = grant_a->continue_credential.token;
  key_attack.interact_ref = done_a->interact_ref;
  key_attack.key_proof = continueProof(
      verifier, "client-key-2", grant_a->grant_id, key_attack.endpoint_url,
      key_attack.continue_token, key_attack.interact_ref);
  CHECK_EQ(server.continueGrant(key_attack).status.code,
           ErrorCode::KeyMismatch);

  // Every attack class left an auditable anomaly.
  CHECK(server.hasAnomaly(anomaly::kContinueCrossGrant));
  CHECK(server.hasAnomaly(anomaly::kKeyMismatch));
  CHECK(server.anomalyCount() >= 2u);
}
