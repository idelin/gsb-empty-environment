#include "test_util.hpp"

using namespace acme;
using namespace acme_test;

namespace {

const Challenge* challengeOfType(const Order& order, const std::string& type) {
  for (const Authorization& authz : order.authzs) {
    for (const Challenge& challenge : authz.challenges) {
      if (challenge.type == type) return &challenge;
    }
  }
  return nullptr;
}

std::string csrToken() { return b64("fake-der-csr-bytes-for-test"); }

}  // namespace

ACME_TEST(key_authorization_binding_format_for_all_challenge_types) {
  TestKey key;
  TestCrypto crypto;
  key = crypto.makeKey("binding", 1);
  const std::string thumb = rfc7638Thumb(key.jwk);

  for (const std::string& type :
       {kChallengeHttp01, kChallengeDns01, kChallengeTlsAlpn01}) {
    Challenge challenge;
    challenge.type = type;
    challenge.token = "tok_" + type + "_abc123-_";

    std::string binding = buildKeyAuthorization(challenge.token, thumb);
    CHECK_EQ(binding.find('.'), challenge.token.size());
    CHECK_STR_EQ(binding, challenge.token + "." + thumb);

    auto verified = verifyKeyAuthorization(challenge, thumb, binding);
    CHECK_OK(verified);
    CHECK_STR_EQ(verified.value(), binding);

    // Wrong account thumbprint breaks the binding.
    TestKey other = crypto.makeKey("other", 2);
    CHECK(!verifyKeyAuthorization(challenge, rfc7638Thumb(other.jwk), binding).ok());

    // Tampered token breaks the binding.
    std::string tampered = challenge.token + "x." + thumb;
    CHECK(!verifyKeyAuthorization(challenge, thumb, tampered).ok());

    // Malformed shapes are rejected.
    CHECK(!verifyKeyAuthorization(challenge, thumb, "no-dot").ok());
    CHECK(!verifyKeyAuthorization(challenge, thumb, binding + ".extra").ok());
    CHECK(!verifyKeyAuthorization(challenge, thumb, "." + thumb).ok());
    CHECK(!verifyKeyAuthorization(challenge, thumb, challenge.token + ".").ok());
  }
}

ACME_TEST(all_three_challenge_types_drive_order_to_ready_and_issued) {
  const std::string types[3] = {kChallengeHttp01, kChallengeDns01,
                                 kChallengeTlsAlpn01};
  const std::string domains[3] = {"http.example.com", "dns.example.com",
                                  "tls.example.com"};

  for (int i = 0; i < 3; ++i) {
    Harness h;
    TestKey key = h.key("flow-key", static_cast<uint64_t>(100 + i));
    Account account = h.bootstrap(key.jwk);

    Order order = h.gw->createOrder(account.url, {domains[i]}).value();
    CHECK_EQ(static_cast<int>(order.status), static_cast<int>(OrderStatus::Pending));
    CHECK_EQ(order.authzs.size(), 1u);
    CHECK_EQ(order.authzs[0].challenges.size(), 3u);

    const Challenge* challenge = challengeOfType(order, types[i]);
    CHECK(challenge != nullptr);
    const std::string binding =
        challenge->token + "." + account.thumbprint;

    auto submitted = h.gw->submitChallengeProof(challenge->id, binding);
    CHECK_OK(submitted);
    CHECK_EQ(static_cast<int>(submitted.value().status),
             static_cast<int>(ChallengeStatus::Valid));

    Order afterChallenge = h.gw->getOrder(order.id).value();
    CHECK_EQ(static_cast<int>(afterChallenge.status),
             static_cast<int>(OrderStatus::Ready));
    CHECK_EQ(static_cast<int>(afterChallenge.authzs[0].status),
             static_cast<int>(AuthzStatus::Valid));
    const Challenge* settled = challengeOfType(afterChallenge, types[i]);
    CHECK_EQ(static_cast<int>(settled->status),
             static_cast<int>(ChallengeStatus::Valid));

    auto finalized = h.gw->finalizeOrder(order.id, account.url, csrToken());
    CHECK_OK(finalized);
    CHECK_EQ(static_cast<int>(finalized.value().status),
             static_cast<int>(OrderStatus::Valid));
    CHECK(!finalized.value().certificate.empty());

    auto cert = h.gw->certificate(order.id, account.url);
    CHECK_OK(cert);
    CHECK(cert.value().find("BEGIN CERTIFICATE") != std::string::npos);
  }
}

ACME_TEST(challenge_binding_mismatch_leaves_state_pending) {
  Harness h;
  TestKey key = h.key("binding-negative", 201);
  Account account = h.bootstrap(key.jwk);
  Order order = h.gw->createOrder(account.url, {"bind-negative.test"}).value();
  const Challenge* challenge = challengeOfType(order, kChallengeHttp01);

  std::string wrongBinding = challenge->token + "." + "wrong-thumbprint-value";
  auto result = h.gw->submitChallengeProof(challenge->id, wrongBinding);
  CHECK(!result.ok());
  CHECK_EQ(static_cast<int>(result.code()),
           static_cast<int>(Err::ChallengeBindingMismatch));

  // Nothing advanced: challenge/authorization/order still pending.
  Challenge currentChallenge = h.gw->getChallenge(challenge->id).value();
  CHECK_EQ(static_cast<int>(currentChallenge.status),
           static_cast<int>(ChallengeStatus::Pending));
  Order currentOrder = h.gw->getOrder(order.id).value();
  CHECK_EQ(static_cast<int>(currentOrder.status),
           static_cast<int>(OrderStatus::Pending));

  // The correct binding is accepted afterwards (client can retry).
  std::string correct = challenge->token + "." + account.thumbprint;
  CHECK_OK(h.gw->submitChallengeProof(challenge->id, correct));
  CHECK_EQ(static_cast<int>(h.gw->getOrder(order.id).value().status),
           static_cast<int>(OrderStatus::Ready));
}

ACME_TEST(out_of_state_finalize_is_blocked_for_pending_order) {
  Harness h;
  TestKey key = h.key("out-of-state", 301);
  Account account = h.bootstrap(key.jwk);
  Order order = h.gw->createOrder(account.url, {"pending-issue.test"}).value();

  // No challenge passed: finalize must be rejected and the order must stay
  // pending (never enter processing/valid).
  auto finalized = h.gw->finalizeOrder(order.id, account.url, csrToken());
  CHECK(!finalized.ok());
  CHECK_EQ(static_cast<int>(finalized.code()),
           static_cast<int>(Err::OrderNotReady));
  Order stillPending = h.gw->getOrder(order.id).value();
  CHECK_EQ(static_cast<int>(stillPending.status),
           static_cast<int>(OrderStatus::Pending));

  // Certificate retrieval before issuance is blocked.
  auto cert = h.gw->certificate(order.id, account.url);
  CHECK(!cert.ok());
  CHECK_EQ(static_cast<int>(cert.code()),
           static_cast<int>(Err::CertificateNotReady));

  // Completing issuance directly from pending violates the transition table.
  auto completed = h.gw->completeIssuance(order.id, "fake-cert");
  CHECK(!completed.ok());
  CHECK_EQ(static_cast<int>(completed.code()),
           static_cast<int>(Err::InvalidTransition));
}

ACME_TEST(expired_order_blocks_issuance) {
  Harness h;
  TestKey key = h.key("expiry", 401);
  Account account = h.bootstrap(key.jwk);
  Order order = h.gw->createOrder(account.url, {"expired-order.test"}).value();
  const Challenge* challenge = challengeOfType(order, kChallengeHttp01);
  std::string binding = challenge->token + "." + account.thumbprint;

  // Complete the challenge so the order is ready, then let it expire.
  CHECK_OK(h.gw->submitChallengeProof(challenge->id, binding));
  CHECK_EQ(static_cast<int>(h.gw->getOrder(order.id).value().status),
           static_cast<int>(OrderStatus::Ready));

  h.clock->advance(7 * 24 * 3600 + 1);

  auto finalized = h.gw->finalizeOrder(order.id, account.url, csrToken());
  CHECK(!finalized.ok());
  CHECK(finalized.code() == Err::OrderExpired ||
        finalized.code() == Err::OrderInvalid);
  Order expired = h.gw->getOrder(order.id).value();
  CHECK_EQ(static_cast<int>(expired.status),
           static_cast<int>(OrderStatus::Invalid));

  // Late challenge proof is rejected as expired.
  Order fresh = h.gw->createOrder(account.url, {"expired-chal.test"}).value();
  const Challenge* lateChallenge = challengeOfType(fresh, kChallengeDns01);
  std::string lateBinding = lateChallenge->token + "." + account.thumbprint;
  h.clock->advance(7 * 24 * 3600);  // push the fresh order past its window too
  auto lateProof = h.gw->submitChallengeProof(lateChallenge->id, lateBinding);
  CHECK(!lateProof.ok());
  CHECK(lateProof.code() == Err::ChallengeExpired ||
        lateProof.code() == Err::ChallengeBindingMismatch);
}

ACME_TEST(failed_challenge_proof_moves_order_to_invalid_and_blocks_finalize) {
  Harness h(ProofMode::Fail);
  TestKey key = h.key("proof-fail", 501);
  Account account = h.bootstrap(key.jwk);
  Order order = h.gw->createOrder(account.url, {"proof-fail.test"}).value();
  const Challenge* challenge = challengeOfType(order, kChallengeHttp01);

  auto validation = h.gw->runChallengeValidation(challenge->id);
  CHECK(!validation.ok());
  CHECK_EQ(static_cast<int>(validation.code()),
           static_cast<int>(Err::ChallengeProofFailed));

  Order invalid = h.gw->getOrder(order.id).value();
  CHECK_EQ(static_cast<int>(invalid.status),
           static_cast<int>(OrderStatus::Invalid));
  const Challenge* settled = challengeOfType(invalid, kChallengeHttp01);
  CHECK_EQ(static_cast<int>(settled->status),
           static_cast<int>(ChallengeStatus::Invalid));
  CHECK_EQ(static_cast<int>(invalid.authzs[0].status),
           static_cast<int>(AuthzStatus::Invalid));

  auto finalized = h.gw->finalizeOrder(order.id, account.url, csrToken());
  CHECK(!finalized.ok());
  CHECK(finalized.code() == Err::OrderInvalid ||
        finalized.code() == Err::OrderExpired);
}

ACME_TEST(tampered_observed_binding_from_prover_fails_validation) {
  Harness h(ProofMode::TamperObserved);
  TestKey key = h.key("prover-tamper", 601);
  Account account = h.bootstrap(key.jwk);
  Order order = h.gw->createOrder(account.url, {"prover-tamper.test"}).value();
  const Challenge* challenge = challengeOfType(order, kChallengeTlsAlpn01);

  auto validation = h.gw->runChallengeValidation(challenge->id);
  CHECK(!validation.ok());
  CHECK_EQ(static_cast<int>(validation.code()),
           static_cast<int>(Err::ChallengeProofFailed));
  CHECK_EQ(static_cast<int>(h.gw->getOrder(order.id).value().status),
           static_cast<int>(OrderStatus::Invalid));
}

ACME_TEST(injected_proof_checker_runs_for_each_challenge_type) {
  const std::string types[3] = {kChallengeHttp01, kChallengeDns01,
                                 kChallengeTlsAlpn01};
  for (int i = 0; i < 3; ++i) {
    Harness h(ProofMode::Ok);
    TestKey key = h.key("checker-type", static_cast<uint64_t>(700 + i));
    Account account = h.bootstrap(key.jwk);
    Order order = h.gw->createOrder(account.url,
                                     {"checker-" + std::to_string(i) + ".test"}).value();
    const Challenge* challenge = challengeOfType(order, types[i]);

    auto result = h.gw->runChallengeValidation(challenge->id);
    CHECK_OK(result);
    CHECK_EQ(static_cast<int>(result.value().status),
             static_cast<int>(ChallengeStatus::Valid));
    CHECK_EQ(static_cast<int>(h.gw->getOrder(order.id).value().status),
             static_cast<int>(OrderStatus::Ready));
  }
}

ACME_TEST(order_state_transition_table_is_strict) {
  Order order;
  order.status = OrderStatus::Pending;

  // Pending cannot jump directly to processing/valid.
  CHECK(!canTransitionOrder(OrderStatus::Pending, OrderStatus::Processing));
  CHECK(!canTransitionOrder(OrderStatus::Pending, OrderStatus::Valid));
  CHECK(transitionOrder(order, OrderStatus::Ready).ok());
  CHECK_EQ(static_cast<int>(order.status), static_cast<int>(OrderStatus::Ready));

  // Ready cannot skip processing.
  CHECK(!canTransitionOrder(OrderStatus::Ready, OrderStatus::Valid));
  CHECK(transitionOrder(order, OrderStatus::Processing).ok());
  CHECK(transitionOrder(order, OrderStatus::Valid).ok());

  // Valid is terminal.
  CHECK(!canTransitionOrder(OrderStatus::Valid, OrderStatus::Invalid));
  CHECK(!transitionOrder(order, OrderStatus::Processing).ok());

  Order failed;
  failed.status = OrderStatus::Ready;
  CHECK(transitionOrder(failed, OrderStatus::Invalid).ok());
  CHECK(!transitionOrder(failed, OrderStatus::Ready).ok());
}

ACME_TEST(challenge_state_transition_table_is_strict) {
  Challenge challenge;
  challenge.status = ChallengeStatus::Pending;
  CHECK(!canTransitionChallenge(ChallengeStatus::Pending, ChallengeStatus::Valid));
  CHECK(transitionChallenge(challenge, ChallengeStatus::Processing).ok());
  CHECK(transitionChallenge(challenge, ChallengeStatus::Valid).ok());
  CHECK(!canTransitionChallenge(ChallengeStatus::Valid, ChallengeStatus::Invalid));

  Challenge failed;
  failed.status = ChallengeStatus::Processing;
  CHECK(transitionChallenge(failed, ChallengeStatus::Invalid).ok());
  CHECK(!transitionChallenge(failed, ChallengeStatus::Valid).ok());
}

ACME_TEST(order_ownership_is_enforced) {
  Harness h;
  TestKey ownerKey = h.key("owner", 801);
  TestKey otherKey = h.key("other-account", 802);
  Account owner = h.bootstrap(ownerKey.jwk);
  Account other = h.bootstrap(otherKey.jwk);

  Order order = h.gw->createOrder(owner.url, {"owned.test"}).value();

  auto finalize = h.gw->finalizeOrder(order.id, other.url, csrToken());
  CHECK(!finalize.ok());
  CHECK_EQ(static_cast<int>(finalize.code()), static_cast<int>(Err::AccountMismatch));

  auto cert = h.gw->certificate(order.id, other.url);
  CHECK(!cert.ok());
  CHECK_EQ(static_cast<int>(cert.code()), static_cast<int>(Err::AccountMismatch));
}
