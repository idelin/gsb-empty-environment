// SPDX-License-Identifier: MIT
// Strict processing/pending/approved/finalized transition constraints.
#include <string>

#include "gnap/gnap_server.hpp"
#include "mini_test.hpp"
#include "test_support.hpp"

using namespace gnap;
using namespace gnap_test_support;

GNAP_TEST("state_machine.table", "legal transitions match the mandated lifecycle") {
  CHECK(canTransition(GrantState::Processing, GrantState::Pending));
  CHECK(canTransition(GrantState::Processing, GrantState::Approved));
  CHECK(canTransition(GrantState::Processing, GrantState::Finalized));
  CHECK(canTransition(GrantState::Pending, GrantState::Approved));
  CHECK(canTransition(GrantState::Pending, GrantState::Finalized));
  CHECK(canTransition(GrantState::Approved, GrantState::Finalized));

  CHECK(!canTransition(GrantState::Processing, GrantState::Processing));
  CHECK(!canTransition(GrantState::Pending, GrantState::Processing));
  CHECK(!canTransition(GrantState::Pending, GrantState::Pending));
  CHECK(!canTransition(GrantState::Approved, GrantState::Pending));
  CHECK(!canTransition(GrantState::Approved, GrantState::Processing));
  CHECK(!canTransition(GrantState::Approved, GrantState::Approved));
  CHECK(!canTransition(GrantState::Finalized, GrantState::Processing));
  CHECK(!canTransition(GrantState::Finalized, GrantState::Pending));
  CHECK(!canTransition(GrantState::Finalized, GrantState::Approved));
  CHECK(!canTransition(GrantState::Finalized, GrantState::Finalized));
}

GNAP_TEST("state_machine.names", "states render with the protocol vocabulary") {
  CHECK_EQ(std::string(toString(GrantState::Processing)), "processing");
  CHECK_EQ(std::string(toString(GrantState::Pending)), "pending");
  CHECK_EQ(std::string(toString(GrantState::Approved)), "approved");
  CHECK_EQ(std::string(toString(GrantState::Finalized)), "finalized");
}

GNAP_TEST("state_machine.denied_interaction", "owner denial terminates the grant and blocks continuation") {
  HmacKeyVerifier verifier;
  DeterministicRng rng;
  FakeClock clock;
  ServerOptions options = testOptions(rng, clock);
  GnapAuthorizationServer server(verifier, options);

  auto created = server.createGrant(interactiveRequest(verifier));
  CHECK(created.ok());
  CHECK_EQ(created->state, GrantState::Pending);

  auto completed = server.completeInteraction(created->grant_id, false,
                                              "user declined consent");
  CHECK(completed.ok());
  CHECK(!completed->approved);
  CHECK(completed->callback_url.empty());
  CHECK_EQ(server.grantState(created->grant_id).value,
           GrantState::Finalized);

  ContinueRequest cont;
  cont.endpoint_url = created->continue_credential.uri;
  cont.continue_token = created->continue_credential.token;
  cont.interact_ref = created->interact_ref;
  cont.key_proof = continueProof(verifier, "client-key-1",
                                 created->grant_id, cont.endpoint_url,
                                 cont.continue_token, cont.interact_ref);
  auto result = server.continueGrant(cont);
  CHECK_EQ(result.status.code, ErrorCode::GrantFinalized);
}

GNAP_TEST("state_machine.interaction_guards", "completion requires a real interactive grant") {
  HmacKeyVerifier verifier;
  DeterministicRng rng;
  FakeClock clock;
  ServerOptions options = testOptions(rng, clock);
  GnapAuthorizationServer server(verifier, options);

  CHECK_EQ(server.completeInteraction("grt-nope", true).status.code,
           ErrorCode::UnknownGrant);

  GrantRequest direct;
  direct.grant_endpoint = "https://as.example.com/gnap";
  direct.client_key = {"client-key-1", "jws", "{}"};
  direct.key_proof = verifier.proof(
      "client-key-1",
      proofMessage({"grant-create", direct.grant_endpoint, "client-key-1"}));
  direct.tokens = defaultTokens();
  auto created = server.createGrant(direct);
  CHECK(created.ok());
  CHECK_EQ(server.completeInteraction(created->grant_id, true).status.code,
           ErrorCode::InteractionNotStarted);
}

GNAP_TEST("state_machine.completion_idempotent", "repeated completion returns the same callback") {
  HmacKeyVerifier verifier;
  DeterministicRng rng;
  FakeClock clock;
  ServerOptions options = testOptions(rng, clock);
  GnapAuthorizationServer server(verifier, options);

  auto created = server.createGrant(interactiveRequest(verifier));
  auto first = server.completeInteraction(created->grant_id, true);
  auto second = server.completeInteraction(created->grant_id, true);
  CHECK(first.ok());
  CHECK(second.ok());
  CHECK_EQ(first->callback_url, second->callback_url);
  CHECK_EQ(first->hash, second->hash);
}

GNAP_TEST("state_machine.expiry", "expired interaction window is rejected") {
  HmacKeyVerifier verifier;
  DeterministicRng rng;
  FakeClock clock;
  ServerOptions options = testOptions(rng, clock);
  options.interaction_ttl_seconds = 10;
  GnapAuthorizationServer server(verifier, options);

  auto created = server.createGrant(interactiveRequest(verifier));
  clock.advance(11);
  auto completed = server.completeInteraction(created->grant_id, true);
  CHECK_EQ(completed.status.code, ErrorCode::InteractionExpired);
  CHECK(completed.status.anomaly);
}
