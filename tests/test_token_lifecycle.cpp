// SPDX-License-Identifier: MIT
// Covers multiple named tokens per grant (key-bound + bearer with independent
// manage handles), per-token isolated rotation and precise revocation, key
// mismatch interception and post-revocation exchange rejection.
#include <string>
#include <vector>

#include "gnap/gnap_server.hpp"
#include "mini_test.hpp"
#include "test_support.hpp"

using namespace gnap;
using namespace gnap_test_support;

namespace {

struct TokenFixture {
  HmacKeyVerifier verifier;
  DeterministicRng rng;
  FakeClock clock;
  ServerOptions options = testOptions(rng, clock);
  GnapAuthorizationServer server{verifier, options};

  HappyPath happy = runInteractiveHappyPath(
      server, verifier, interactiveRequest(verifier));

  const TokenView* token(const std::string& label) const {
    for (const TokenView& t : happy.approved.tokens) {
      if (t.label == label) return &t;
    }
    return nullptr;
  }

  ManageRequest manage(const TokenView& t, const KeyProof& proof) const {
    return ManageRequest{t.manage_uri, t.manage_handle, proof};
  }
};

}  // namespace

GNAP_TEST("tokens.issuance", "three named tokens mix key-bound and bearer with independent manage handles") {
  TokenFixture fx;
  CHECK_EQ(fx.happy.approved.state, GrantState::Approved);
  CHECK_EQ(fx.happy.approved.tokens.size(), 3u);

  const TokenView* payments = fx.token("payments");
  const TokenView* read = fx.token("read");
  const TokenView* metrics = fx.token("metrics");
  CHECK(payments != nullptr);
  CHECK(read != nullptr);
  CHECK(metrics != nullptr);

  CHECK_EQ(payments->kind, TokenKind::KeyBound);
  CHECK_EQ(payments->bound_key_fingerprint, std::string("fp-client-key-1"));
  CHECK_EQ(payments->bound_key_id, std::string("client-key-1"));
  CHECK(payments->flags.empty());
  CHECK_EQ(payments->scope.size(), 2u);

  CHECK_EQ(read->kind, TokenKind::KeyBound);
  CHECK_EQ(read->bound_key_fingerprint, std::string("fp-client-key-1"));

  CHECK_EQ(metrics->kind, TokenKind::Bearer);
  CHECK(metrics->bound_key_fingerprint.empty());
  CHECK_EQ(metrics->flags.size(), 1u);
  CHECK_EQ(metrics->flags[0], std::string("bearer"));

  // Every token has its own secret value and its own independent manage
  // handle / endpoint.
  CHECK_NE(payments->value, read->value);
  CHECK_NE(read->value, metrics->value);
  CHECK_NE(payments->manage_handle, read->manage_handle);
  CHECK_NE(read->manage_handle, metrics->manage_handle);
  CHECK_NE(payments->manage_uri, read->manage_uri);
  CHECK_NE(read->manage_uri, metrics->manage_uri);
  CHECK(payments->manage_uri.find("/manage/" + fx.happy.grant_id +
                                  "/payments") != std::string::npos);
}

GNAP_TEST("tokens.rotation_isolation", "rotating one key-bound token invalidates only its old value") {
  TokenFixture fx;
  const TokenView* payments = fx.token("payments");
  const TokenView* read = fx.token("read");
  const TokenView* metrics = fx.token("metrics");

  const std::string payments_old_value = payments->value;
  const std::string read_value = read->value;
  const std::string metrics_value = metrics->value;
  const std::string payments_manage = payments->manage_handle;

  KeyProof rotate_proof = manageProof(
      fx.verifier, "client-key-1", fx.happy.grant_id, "payments",
      payments->manage_uri);
  auto rotated = fx.server.rotateToken(fx.manage(*payments, rotate_proof));
  CHECK(rotated.ok());
  CHECK_EQ(rotated->label, std::string("payments"));
  CHECK_EQ(rotated->value_generation, 2u);
  CHECK_NE(rotated->value, payments_old_value);
  CHECK_EQ(rotated->manage_handle, payments_manage);  // handle stays per-token
  CHECK_EQ(rotated->lifecycle, TokenLifecycle::Active);

  // The old payments value is now a rotated credential and cannot be used.
  KeyProof old_use_proof = tokenUseProof(
      fx.verifier, "client-key-1", fx.happy.grant_id, "payments",
      payments_old_value);
  auto old_use = fx.server.authenticateAccessToken(payments_old_value,
                                                  old_use_proof);
  CHECK_EQ(old_use.status.code, ErrorCode::TokenRotated);
  CHECK(old_use.status.anomaly);
  CHECK(fx.server.hasAnomaly(anomaly::kTokenRotatedUse));

  // The new payments value authenticates with the matching bound key.
  KeyProof new_use_proof = tokenUseProof(
      fx.verifier, "client-key-1", fx.happy.grant_id, "payments",
      rotated->value);
  auto new_use = fx.server.authenticateAccessToken(rotated->value,
                                                  new_use_proof);
  CHECK(new_use.ok());
  CHECK_EQ(new_use->value, rotated->value);

  // Sibling tokens are byte-for-byte untouched and still authenticate.
  CHECK_EQ(fx.token("read")->value, read_value);
  CHECK_EQ(fx.token("metrics")->value, metrics_value);
  KeyProof read_proof = tokenUseProof(fx.verifier, "client-key-1",
                                      fx.happy.grant_id, "read", read_value);
  CHECK(fx.server.authenticateAccessToken(read_value, read_proof).ok());
  // Bearer metrics needs no key proof at all.
  CHECK(fx.server
            .authenticateAccessToken(metrics_value, KeyProof{})
            .ok());

  // The read manage handle still rotates read independently.
  const TokenView* read_view = fx.token("read");
  KeyProof read_manage = manageProof(fx.verifier, "client-key-1",
                                     fx.happy.grant_id, "read",
                                     read_view->manage_uri);
  auto read_rotated =
      fx.server.rotateToken(fx.manage(*read_view, read_manage));
  CHECK(read_rotated.ok());
  CHECK_EQ(read_rotated->value_generation, 2u);

  // Payments' current server-side value is still its own generation-2 value;
  // rotating a sibling did not touch it.
  auto payments_now = fx.server.tokenView(fx.happy.grant_id, "payments");
  CHECK(payments_now.ok());
  CHECK_EQ(payments_now->value, rotated->value);
  CHECK_EQ(payments_now->value_generation, 2u);

  // Read's original value is superseded and its new value authenticates.
  KeyProof read_old_proof = tokenUseProof(
      fx.verifier, "client-key-1", fx.happy.grant_id, "read", read->value);
  CHECK_EQ(fx.server.authenticateAccessToken(read->value, read_old_proof)
               .status.code,
           ErrorCode::TokenRotated);
  KeyProof read_new_proof = tokenUseProof(
      fx.verifier, "client-key-1", fx.happy.grant_id, "read",
      read_rotated->value);
  CHECK(fx.server
            .authenticateAccessToken(read_rotated->value, read_new_proof)
            .ok());
}

GNAP_TEST("tokens.key_mismatch", "rotate with a different verified key is rejected and leaves the token current") {
  TokenFixture fx;
  const TokenView* payments = fx.token("payments");
  const std::string current_value = payments->value;

  // A valid signature from a different registered key fails the binding.
  KeyProof wrong_key_proof = manageProof(
      fx.verifier, "client-key-2", fx.happy.grant_id, "payments",
      payments->manage_uri);
  auto result = fx.server.rotateToken(fx.manage(*payments, wrong_key_proof));
  CHECK(!result.ok());
  CHECK_EQ(result.status.code, ErrorCode::KeyMismatch);
  CHECK(result.status.anomaly);
  CHECK(fx.server.hasAnomaly(anomaly::kKeyMismatch));

  // The failed mismatch left the server-side current value unchanged.
  auto payments_before = fx.server.tokenView(fx.happy.grant_id, "payments");
  CHECK(payments_before.ok());
  CHECK_EQ(payments_before->value, current_value);

  KeyProof correct_proof = manageProof(
      fx.verifier, "client-key-1", fx.happy.grant_id, "payments",
      payments->manage_uri);
  auto correct_rotate =
      fx.server.rotateToken(fx.manage(*payments, correct_proof));
  CHECK(correct_rotate.ok());

  // Key-bound token use without any proof is rejected.
  CHECK_EQ(fx.server
               .authenticateAccessToken(correct_rotate->value, KeyProof{})
               .status.code,
           ErrorCode::KeyProofMissing);
  // The pre-rotation value is now a superseded (rotated) credential.
  CHECK_EQ(fx.server.authenticateAccessToken(current_value, KeyProof{})
               .status.code,
           ErrorCode::TokenRotated);
}

GNAP_TEST("tokens.precise_revocation", "revoking read kills only read and blocks its rotation exchange") {
  TokenFixture fx;
  const TokenView* read = fx.token("read");
  const TokenView* payments = fx.token("payments");
  const TokenView* metrics = fx.token("metrics");

  const std::string read_value = read->value;
  const std::string payments_value = payments->value;
  const std::string metrics_value = metrics->value;

  KeyProof revoke_proof = manageProof(
      fx.verifier, "client-key-1", fx.happy.grant_id, "read",
      read->manage_uri);
  auto revoked = fx.server.revokeToken(fx.manage(*read, revoke_proof));
  CHECK(revoked.ok());
  CHECK_EQ(revoked->lifecycle, TokenLifecycle::Revoked);

  // The revoked access token is refused at the resource boundary.
  KeyProof use_proof = tokenUseProof(fx.verifier, "client-key-1",
                                     fx.happy.grant_id, "read", read_value);
  auto use = fx.server.authenticateAccessToken(read_value, use_proof);
  CHECK_EQ(use.status.code, ErrorCode::TokenRevoked);
  CHECK(use.status.anomaly);
  CHECK(fx.server.hasAnomaly(anomaly::kTokenRevokedUse));

  // Trying to exchange/rotate the revoked token via its manage handle is the
  // "revoke then continue ticket exchange" attack and must be intercepted.
  KeyProof rotate_after_revoke = manageProof(
      fx.verifier, "client-key-1", fx.happy.grant_id, "read",
      read->manage_uri);
  auto rotate_result =
      fx.server.rotateToken(fx.manage(*fx.token("read"), rotate_after_revoke));
  CHECK_EQ(rotate_result.status.code, ErrorCode::TokenRevoked);
  CHECK(rotate_result.status.anomaly);
  CHECK(fx.server.hasAnomaly(anomaly::kTokenRotateRevoked));

  // Revoking again is a no-op success-ish? Our engine re-runs auth then marks
  // revoked again and returns the view; assert siblings remain unaffected.
  CHECK(fx.server.revokeToken(fx.manage(*fx.token("read"), revoke_proof)).ok());

  // Sibling tokens keep working with their original values and handles.
  CHECK_EQ(fx.token("payments")->value, payments_value);
  CHECK_EQ(fx.token("metrics")->value, metrics_value);
  KeyProof payments_proof = manageProof(
      fx.verifier, "client-key-1", fx.happy.grant_id, "payments",
      fx.token("payments")->manage_uri);
  auto payments_rotate =
      fx.server.rotateToken(fx.manage(*fx.token("payments"), payments_proof));
  CHECK(payments_rotate.ok());
  CHECK(fx.server
            .authenticateAccessToken(metrics_value, KeyProof{})
            .ok());
}

GNAP_TEST("tokens.bearer_management", "bearer token rotates with manage handle and no client key") {
  TokenFixture fx;
  const TokenView* metrics = fx.token("metrics");
  const std::string old_value = metrics->value;

  ManageRequest request{metrics->manage_uri, metrics->manage_handle, {}};
  auto rotated = fx.server.rotateToken(request);
  CHECK(rotated.ok());
  CHECK_EQ(rotated->kind, TokenKind::Bearer);
  CHECK_NE(rotated->value, old_value);
  CHECK_EQ(rotated->value_generation, 2u);

  CHECK_EQ(fx.server.authenticateAccessToken(old_value, KeyProof{})
               .status.code,
           ErrorCode::TokenRotated);
  CHECK(fx.server
            .authenticateAccessToken(rotated->value, KeyProof{})
            .ok());

  // Revoke the bearer token without any key proof.
  ManageRequest revoke{rotated->manage_uri, rotated->manage_handle, {}};
  CHECK(fx.server.revokeToken(revoke).ok());
  CHECK_EQ(fx.server
               .authenticateAccessToken(rotated->value, KeyProof{})
               .status.code,
           ErrorCode::TokenRevoked);
  // Key-bound siblings unaffected.
  CHECK(fx.server
            .authenticateAccessToken(fx.token("payments")->value,
                                     tokenUseProof(fx.verifier, "client-key-1",
                                                   fx.happy.grant_id,
                                                   "payments",
                                                   fx.token("payments")->value))
            .ok());
}

GNAP_TEST("tokens.manage_isolation", "manage handle of one token cannot drive another token endpoint") {
  TokenFixture fx;
  const TokenView* payments = fx.token("payments");
  const TokenView* read = fx.token("read");

  // Read's handle presented at payments' manage URL.
  ManageRequest cross{payments->manage_uri, read->manage_handle, KeyProof{}};
  auto result = fx.server.rotateToken(cross);
  CHECK_EQ(result.status.code, ErrorCode::ManageEndpointMismatch);
  CHECK(result.status.anomaly);
  CHECK(fx.server.hasAnomaly(anomaly::kManageEndpointMismatch));

  // Unknown handle.
  ManageRequest unknown{payments->manage_uri, "no-such-handle", KeyProof{}};
  CHECK_EQ(fx.server.rotateToken(unknown).status.code,
           ErrorCode::ManageHandleInvalid);
  CHECK(fx.server.hasAnomaly(anomaly::kManageHandleInvalid));

  // Empty fields are invalid requests.
  CHECK_EQ(fx.server.rotateToken(ManageRequest{}).status.code,
           ErrorCode::InvalidRequest);
}

GNAP_TEST("tokens.grant_finalization", "finalizing the grant revokes every token and closes management") {
  TokenFixture fx;
  const std::string grant_id = fx.happy.grant_id;
  const std::string payments_value = fx.token("payments")->value;
  const TokenView* payments = fx.token("payments");

  CHECK(fx.server.finalizeGrant(grant_id, "policy shutdown").ok());
  CHECK_EQ(fx.server.grantState(grant_id).value, GrantState::Finalized);

  CHECK_EQ(fx.server
               .authenticateAccessToken(payments_value, KeyProof{})
               .status.code,
           ErrorCode::GrantFinalized);

  KeyProof proof = manageProof(fx.verifier, "client-key-1", grant_id,
                               "payments", payments->manage_uri);
  ManageRequest manage{payments->manage_uri, payments->manage_handle, proof};
  auto rotate = fx.server.rotateToken(manage);
  CHECK_EQ(rotate.status.code, ErrorCode::GrantFinalized);
  CHECK(rotate.status.anomaly);
  CHECK(fx.server.hasAnomaly(anomaly::kManageAfterFinalize));

  // Idempotent finalization.
  CHECK(fx.server.finalizeGrant(grant_id).ok());
  // Unknown grant finalization is an error.
  CHECK_EQ(fx.server.finalizeGrant("grt-missing").code,
           ErrorCode::UnknownGrant);
}

GNAP_TEST("tokens.unknown_value", "unknown access token use is flagged") {
  TokenFixture fx;
  auto result = fx.server.authenticateAccessToken("not-an-issued-token",
                                                  KeyProof{});
  CHECK_EQ(result.status.code, ErrorCode::UnknownToken);
  CHECK(result.status.anomaly);
  CHECK(fx.server.hasAnomaly(anomaly::kTokenUnknownUse));
}
