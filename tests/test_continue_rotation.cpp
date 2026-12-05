// SPDX-License-Identifier: MIT
// Covers the single-use continue token rotation contract (RFC 9635
// continue.access_token): every continue consumes the presented generation and
// issues a fresh one; replaying an old generation or mixing tokens across
// grant instances is rejected and flagged as an anomaly.
#include <memory>
#include <string>

#include "gnap/gnap_server.hpp"
#include "gnap/interaction.hpp"
#include "mini_test.hpp"
#include "test_support.hpp"

using namespace gnap;
using namespace gnap_test_support;

namespace {

struct RotationFixture {
  HmacKeyVerifier verifier;
  DeterministicRng rng;
  FakeClock clock;
  ServerOptions options = testOptions(rng, clock);
  GnapAuthorizationServer server{verifier, options};

  GrantRequest requestFor(const std::string& key_id = "client-key-1",
                         const std::string& client_nonce =
                             "LKLTI25DK82FX4T4QFZC") {
    return interactiveRequest(verifier, key_id, client_nonce);
  }

  ContinueRequest pollRequest(const GrantCreated& created,
                             const KeyProof& proof) {
    ContinueRequest request;
    request.endpoint_url = created.continue_credential.uri;
    request.continue_token = created.continue_credential.token;
    request.key_proof = proof;
    return request;
  }
};

}  // namespace

GNAP_TEST("continue.create", "rejects an invalid key-proof signature and logs anomaly") {
  RotationFixture fx;
  GrantRequest request = fx.requestFor();
  request.key_proof.signature = "aW52YWxpZC1zaWduYXR1cmU";

  auto result = fx.server.createGrant(request);
  CHECK(!result.ok());
  CHECK_EQ(static_cast<int>(result.status.code),
           static_cast<int>(ErrorCode::KeyProofInvalid));
  CHECK(result.status.anomaly);
  CHECK_EQ(fx.server.anomalyCount(), 1u);
  CHECK(fx.server.hasAnomaly(anomaly::kInvalidKeyProof));
  CHECK_EQ(fx.server.grantState("grt_does-not-exist").status.code,
           ErrorCode::UnknownGrant);
}

GNAP_TEST("continue.rotation", "poll rotates generation and old token becomes replay") {
  RotationFixture fx;
  GrantRequest request = fx.requestFor();
  auto created = fx.server.createGrant(request);
  CHECK(created.ok());
  CHECK_EQ(created->state, GrantState::Pending);
  CHECK_EQ(created->continue_credential.generation, 1u);
  const std::string token_v1 = created->continue_credential.token;
  const std::string endpoint = created->continue_credential.uri;
  const std::string grant_id = created->grant_id;
  CHECK(!token_v1.empty());
  CHECK(endpoint.find(grant_id) != std::string::npos);

  // First continue (pending poll): v1 is consumed, v2 issued with `wait`.
  KeyProof poll_proof = continueProof(fx.verifier, "client-key-1", grant_id,
                                       endpoint, token_v1, "");
  auto poll = fx.server.continueGrant(
      fx.pollRequest(*created, poll_proof));
  CHECK(poll.ok());
  CHECK_EQ(poll->state, GrantState::Pending);
  CHECK(poll->rotated);
  CHECK(poll->has_next_continue);
  CHECK_EQ(poll->wait_seconds, 5);
  CHECK_EQ(poll->next_continue.generation, 2u);
  const std::string token_v2 = poll->next_continue.token;
  CHECK_NE(token_v1, token_v2);
  CHECK_EQ(poll->next_continue.uri, endpoint);

  // Replaying v1 is directly rejected and flagged.
  KeyProof replay_proof = continueProof(fx.verifier, "client-key-1", grant_id,
                                        endpoint, token_v1, "");
  auto replay = fx.server.continueGrant(
      fx.pollRequest(*created, replay_proof));
  CHECK(!replay.ok());
  CHECK_EQ(static_cast<int>(replay.status.code),
           static_cast<int>(ErrorCode::ContinueTokenReplayed));
  CHECK(replay.status.anomaly);
  CHECK(fx.server.hasAnomaly(anomaly::kContinueReplay));

  // A second replay of the same dead token is still rejected and counted.
  auto replay_again = fx.server.continueGrant(
      fx.pollRequest(*created, replay_proof));
  CHECK_EQ(replay_again.status.code, ErrorCode::ContinueTokenReplayed);
  std::size_t replay_anomalies = 0;
  for (const Anomaly& a : fx.server.anomalies()) {
    if (a.code == anomaly::kContinueReplay) ++replay_anomalies;
  }
  CHECK_EQ(replay_anomalies, 2u);

  // Complete the interaction server-side, then finish with the live v2.
  auto completed = fx.server.completeInteraction(grant_id, true);
  CHECK(completed.ok());
  CHECK(!completed->hash.empty());
  const InteractionHashInput hash_input{
      request.interaction.client_nonce, completed->server_nonce,
      completed->interact_ref, request.grant_endpoint};
  CHECK(verifyInteractionHash(hash_input, completed->hash));

  ContinueRequest final_request;
  final_request.endpoint_url = endpoint;
  final_request.continue_token = token_v2;
  final_request.interact_ref = completed->interact_ref;
  final_request.key_proof = continueProof(
      fx.verifier, "client-key-1", grant_id, endpoint, token_v2,
      completed->interact_ref);
  auto approved = fx.server.continueGrant(final_request);
  CHECK(approved.ok());
  CHECK_EQ(approved->state, GrantState::Approved);
  CHECK_EQ(approved->tokens.size(), 3u);

  // Both consumed generations are now replayable attacks.
  ContinueRequest replay_v2;
  replay_v2.endpoint_url = endpoint;
  replay_v2.continue_token = token_v2;
  replay_v2.key_proof = continueProof(fx.verifier, "client-key-1", grant_id,
                                     endpoint, token_v2, "");
  CHECK_EQ(fx.server.continueGrant(replay_v2).status.code,
           ErrorCode::ContinueTokenReplayed);
  ContinueRequest replay_v1_after;
  replay_v1_after.endpoint_url = endpoint;
  replay_v1_after.continue_token = token_v1;
  replay_v1_after.key_proof = replay_proof;
  CHECK_EQ(fx.server.continueGrant(replay_v1_after).status.code,
           ErrorCode::ContinueTokenReplayed);
}

GNAP_TEST("continue.cross_grant", "token from grant A used at grant B endpoint is rejected") {
  RotationFixture fx;
  auto created_a = fx.server.createGrant(fx.requestFor("client-key-1", "nonce-A"));
  auto created_b = fx.server.createGrant(fx.requestFor("client-key-1", "nonce-B"));
  CHECK(created_a.ok());
  CHECK(created_b.ok());
  CHECK_NE(created_a->grant_id, created_b->grant_id);

  const std::string token_a = created_a->continue_credential.token;
  const std::string endpoint_a = created_a->continue_credential.uri;
  const std::string endpoint_b = created_b->continue_credential.uri;

  ContinueRequest cross;
  cross.endpoint_url = endpoint_b;  // Grant B's continue endpoint
  cross.continue_token = token_a;    // Grant A's continue token
  cross.key_proof = continueProof(fx.verifier, "client-key-1",
                                  created_a->grant_id, endpoint_b, token_a, "");
  auto result = fx.server.continueGrant(cross);
  CHECK(!result.ok());
  CHECK_EQ(result.status.code, ErrorCode::ContinueTokenCrossGrant);
  CHECK(result.status.anomaly);
  CHECK(fx.server.hasAnomaly(anomaly::kContinueCrossGrant));

  // Symmetric direction.
  ContinueRequest cross_reverse;
  cross_reverse.endpoint_url = endpoint_a;
  cross_reverse.continue_token = created_b->continue_credential.token;
  cross_reverse.key_proof = continueProof(
      fx.verifier, "client-key-1", created_b->grant_id, endpoint_a,
      created_b->continue_credential.token, "");
  CHECK_EQ(fx.server.continueGrant(cross_reverse).status.code,
           ErrorCode::ContinueTokenCrossGrant);

  // Failed cross attempts must not consume A's live token: A still rotates.
  KeyProof valid_proof = continueProof(fx.verifier, "client-key-1",
                                      created_a->grant_id, endpoint_a, token_a,
                                      "");
  auto own_poll = fx.server.continueGrant(
      fx.pollRequest(*created_a, valid_proof));
  CHECK(own_poll.ok());
  CHECK(own_poll->has_next_continue);

  // Unknown endpoint and unknown token are distinct rejections.
  ContinueRequest bad_endpoint;
  bad_endpoint.endpoint_url = "https://as.example.com/continue/grt_unknown";
  bad_endpoint.continue_token = token_a;
  bad_endpoint.key_proof = valid_proof;
  CHECK_EQ(fx.server.continueGrant(bad_endpoint).status.code,
           ErrorCode::ContinueEndpointMismatch);

  ContinueRequest bad_token;
  bad_token.endpoint_url = endpoint_a;
  bad_token.continue_token = "totally-unknown-token";
  bad_token.key_proof = valid_proof;
  CHECK_EQ(fx.server.continueGrant(bad_token).status.code,
           ErrorCode::UnknownContinueToken);
  CHECK(fx.server.hasAnomaly(anomaly::kContinueUnknown));
}

GNAP_TEST("continue.key_binding", "different verified key on continue is a mismatch and does not consume token") {
  RotationFixture fx;
  GrantRequest request = fx.requestFor();
  auto created = fx.server.createGrant(request);
  CHECK(created.ok());
  auto completed = fx.server.completeInteraction(created->grant_id, true);
  CHECK(completed.ok());

  const std::string endpoint = created->continue_credential.uri;
  const std::string token = created->continue_credential.token;

  // Present a different but cryptographically valid registered key.
  ContinueRequest wrong_key;
  wrong_key.endpoint_url = endpoint;
  wrong_key.continue_token = token;
  wrong_key.interact_ref = completed->interact_ref;
  wrong_key.key_proof = continueProof(fx.verifier, "client-key-2",
                                      created->grant_id, endpoint, token,
                                      completed->interact_ref);
  auto mismatch = fx.server.continueGrant(wrong_key);
  CHECK(!mismatch.ok());
  CHECK_EQ(mismatch.status.code, ErrorCode::KeyMismatch);
  CHECK(mismatch.status.anomaly);
  CHECK(fx.server.hasAnomaly(anomaly::kKeyMismatch));

  // Forged signature for the bound key is rejected as proof invalid.
  ContinueRequest bad_sig;
  bad_sig.endpoint_url = endpoint;
  bad_sig.continue_token = token;
  bad_sig.interact_ref = completed->interact_ref;
  bad_sig.key_proof = continueProof(fx.verifier, "client-key-1",
                                    created->grant_id, endpoint, token,
                                    completed->interact_ref);
  bad_sig.key_proof.signature = "forged-signature";
  CHECK_EQ(fx.server.continueGrant(bad_sig).status.code,
           ErrorCode::KeyProofInvalid);

  // The live token was not burned: the correct key completes the grant.
  ContinueRequest correct;
  correct.endpoint_url = endpoint;
  correct.continue_token = token;
  correct.interact_ref = completed->interact_ref;
  correct.key_proof = continueProof(fx.verifier, "client-key-1",
                                   created->grant_id, endpoint, token,
                                   completed->interact_ref);
  auto approved = fx.server.continueGrant(correct);
  CHECK(approved.ok());
  CHECK_EQ(approved->state, GrantState::Approved);
}

GNAP_TEST("continue.interact_ref", "tampered interact_ref is rejected without consuming token") {
  RotationFixture fx;
  auto created = fx.server.createGrant(fx.requestFor());
  auto completed = fx.server.completeInteraction(created->grant_id, true);
  CHECK(completed.ok());

  ContinueRequest tampered;
  tampered.endpoint_url = created->continue_credential.uri;
  tampered.continue_token = created->continue_credential.token;
  tampered.interact_ref = "tampered-interact-ref";
  tampered.key_proof = continueProof(
      fx.verifier, "client-key-1", created->grant_id, tampered.endpoint_url,
      tampered.continue_token, tampered.interact_ref);
  auto result = fx.server.continueGrant(tampered);
  CHECK_EQ(result.status.code, ErrorCode::InteractRefMismatch);
  CHECK(result.status.anomaly);
  CHECK(fx.server.hasAnomaly(anomaly::kInteractRefTamper));

  ContinueRequest correct = tampered;
  correct.interact_ref = completed->interact_ref;
  correct.key_proof = continueProof(
      fx.verifier, "client-key-1", created->grant_id, correct.endpoint_url,
      correct.continue_token, correct.interact_ref);
  CHECK(fx.server.continueGrant(correct).ok());
}

GNAP_TEST("continue.direct", "request without interaction transitions Processing to Approved") {
  RotationFixture fx;
  GrantRequest request;
  request.grant_endpoint = "https://as.example.com/gnap";
  request.client_key = {"client-key-1", "jws", "{\"kty\":\"OKP\"}"};
  request.key_proof = fx.verifier.proof(
      "client-key-1",
      proofMessage({"grant-create", request.grant_endpoint, "client-key-1"}));
  request.tokens = {defaultTokens()[0]};  // single key-bound token

  auto created = fx.server.createGrant(request);
  CHECK(created.ok());
  CHECK_EQ(created->state, GrantState::Processing);
  CHECK(!created->interaction_enabled);

  ContinueRequest cont;
  cont.endpoint_url = created->continue_credential.uri;
  cont.continue_token = created->continue_credential.token;
  cont.key_proof = continueProof(fx.verifier, "client-key-1",
                                 created->grant_id, cont.endpoint_url,
                                 cont.continue_token, "");
  auto approved = fx.server.continueGrant(cont);
  CHECK(approved.ok());
  CHECK_EQ(approved->state, GrantState::Approved);
  CHECK_EQ(approved->tokens.size(), 1u);

  // The approval-time token is single-use as well.
  CHECK_EQ(fx.server.continueGrant(cont).status.code,
           ErrorCode::ContinueTokenReplayed);
}

GNAP_TEST("continue.finalized", "continue against a finalized grant is rejected and flagged") {
  RotationFixture fx;
  auto created = fx.server.createGrant(fx.requestFor());
  CHECK(created.ok());
  CHECK(fx.server.finalizeGrant(created->grant_id, "admin close").ok());
  CHECK_EQ(fx.server.grantState(created->grant_id).value,
           GrantState::Finalized);

  ContinueRequest cont;
  cont.endpoint_url = created->continue_credential.uri;
  cont.continue_token = created->continue_credential.token;
  cont.key_proof = continueProof(fx.verifier, "client-key-1",
                                 created->grant_id, cont.endpoint_url,
                                 cont.continue_token, "");
  auto result = fx.server.continueGrant(cont);
  CHECK_EQ(result.status.code, ErrorCode::GrantFinalized);
  CHECK(result.status.anomaly);
  CHECK(fx.server.hasAnomaly(anomaly::kGrantFinalizedUse));
}
