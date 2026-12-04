// SPDX-License-Identifier: MIT
#include "test_util.hpp"

#include <string>
#include <vector>

#include "kmip_guard/auth.hpp"
#include "kmip_guard/batch.hpp"

using namespace kmip_guard;

namespace {

constexpr int64_t T = 1'700'000'000LL;

struct BatchFixture {
    KeyStore store;
    StaticCredentialVerifier verifier{std::unordered_map<std::string, std::string>{{"alice", "pw"}}};
    MemoryAcl acl;
    AuthGateway auth{verifier.callback(), acl.callback()};
    BatchSession session{store, auth, PolicyConfig{}, T};
    Credential cred{"alice", "pw"};

    BatchFixture() { acl.grantAll("alice", "*"); }
};

KeyRecord keyWithTimeline(const std::string& id, KeyState state,
                          UsageMask mask = kUsageMaskAll) {
    KeyRecord key;
    key.id = id;
    key.state = state;
    key.usageMask = mask;
    key.initialDate = T - 86400;
    key.activationDate = T - 100;
    key.processStartDate = T - 100;
    key.protectStopDate = T + 86400;
    key.deactivationDate = T + 86400 * 2;
    return key;
}

BatchItemRequest activateItem(const std::string& id, const std::string& batchId,
                               int64_t now = T) {
    BatchItemRequest request;
    request.batchItemId = batchId;
    request.operation = BatchOperation::Activate;
    request.objectId = id;
    request.nowSeconds = now;
    return request;
}

BatchItemRequest revokeBadDatesItem(const std::string& id, const std::string& batchId) {
    BatchItemRequest request;
    request.batchItemId = batchId;
    request.operation = BatchOperation::Revoke;
    request.objectId = id;
    request.nowSeconds = T + 100;
    request.revokeReason = RevokeReason::KeyCompromise;
    request.compromiseOccurrenceDate = T + 200; // after compromise date -> invalid
    request.compromiseDate = T + 100;
    return request;
}

} // namespace

KMIP_TEST(batch, mixed_successful_items_execute_with_auth_and_acl) {
    BatchFixture fx;
    fx.store.upsert(keyWithTimeline("pre-key", KeyState::PreActive));
    fx.store.upsert(keyWithTimeline("active-key", KeyState::Active,
                                    static_cast<UsageMask>(UsageFlag::Sign)));

    std::vector<BatchItemRequest> requests;
    requests.push_back(activateItem("pre-key", "b1", T));

    BatchItemRequest sign;
    sign.batchItemId = "b2";
    sign.operation = BatchOperation::AuthorizeUse;
    sign.objectId = "active-key";
    sign.useOperation = UsageFlag::Sign;
    sign.nowSeconds = T;
    requests.push_back(sign);

    BatchItemRequest revoke;
    revoke.batchItemId = "b3";
    revoke.operation = BatchOperation::Revoke;
    revoke.objectId = "active-key";
    revoke.nowSeconds = T + 10;
    revoke.revokeReason = RevokeReason::Superseded;
    requests.push_back(revoke);

    const BatchOutcome outcome = runBatch(fx.session, requests, fx.cred);
    KMIP_CHECK_EQ(outcome.results.size(), 3u);
    KMIP_CHECK_EQ(outcome.succeededCount, 3u);
    KMIP_CHECK_EQ(outcome.failedCount, 0u);
    KMIP_CHECK(!outcome.stopped);
    KMIP_CHECK(!outcome.rolledBack);
    for (const ItemResult& result : outcome.results) KMIP_CHECK(result.ok);

    KMIP_CHECK(fx.store.get("pre-key")->state == KeyState::Active);
    KMIP_CHECK(fx.store.get("active-key")->state == KeyState::Deactivated);
    KMIP_CHECK_EQ(fx.store.get("active-key")->deactivationDate, T + 10);
}

KMIP_TEST(batch, failure_stops_batch_and_undoes_prior_commits) {
    BatchFixture fx;
    fx.store.upsert(keyWithTimeline("pre-key", KeyState::PreActive));
    fx.store.upsert(keyWithTimeline("bad-revoke-key", KeyState::Active));
    fx.store.upsert(keyWithTimeline("never-reached", KeyState::Active));

    std::vector<BatchItemRequest> requests;
    requests.push_back(activateItem("pre-key", "b1"));                 // commits
    requests.push_back(revokeBadDatesItem("bad-revoke-key", "b2"));   // fails
    requests.push_back(activateItem("never-reached", "b3"));          // not executed

    const BatchOutcome outcome = runBatch(fx.session, requests, fx.cred);

    KMIP_CHECK_EQ(outcome.results.size(), 2u); // loop broke at b2
    KMIP_CHECK_EQ(outcome.succeededCount, 1u);
    KMIP_CHECK_EQ(outcome.failedCount, 1u);
    KMIP_CHECK(outcome.stopped);
    KMIP_CHECK(outcome.rolledBack);
    KMIP_CHECK(!outcome.results[1].ok);
    KMIP_CHECK_EQ(outcome.results[1].errorCode, std::string("INVALID_REVOCATION_DATES"));

    // No half-committed state: the successful Activate was rolled back and the
    // failed Revoke never mutated its record.
    KMIP_CHECK(fx.store.get("pre-key")->state == KeyState::PreActive);
    KMIP_CHECK(fx.store.get("bad-revoke-key")->state == KeyState::Active);
    KMIP_CHECK_EQ(fx.store.get("bad-revoke-key")->compromiseDate, kNoTimestamp);
    KMIP_CHECK(fx.store.get("never-reached")->state == KeyState::Active);
    KMIP_CHECK(!fx.session.hasPendingChanges()); // auto-Undo cleared the journal
}

KMIP_TEST(batch, cooperative_stop_then_explicit_undo) {
    BatchFixture fx;
    fx.store.upsert(keyWithTimeline("pre-key", KeyState::PreActive));
    fx.store.upsert(keyWithTimeline("other-key", KeyState::PreActive));

    // First item executes and commits.
    const ItemResult first = fx.session.executeItem(activateItem("pre-key", "b1"), fx.cred);
    KMIP_CHECK(first.ok);
    KMIP_CHECK(fx.store.get("pre-key")->state == KeyState::Active);

    // Host requests Stop (e.g. cancellation / shutdown).
    fx.session.requestStop();
    KMIP_CHECK(fx.session.stopRequested());

    std::vector<BatchItemRequest> remaining;
    remaining.push_back(activateItem("other-key", "b2"));
    const BatchOutcome outcome = runBatch(fx.session, remaining, fx.cred);
    KMIP_CHECK_EQ(outcome.results.size(), 1u);
    KMIP_CHECK(!outcome.results[0].ok);
    KMIP_CHECK_EQ(outcome.results[0].errorCode, std::string("STOPPED"));
    KMIP_CHECK(outcome.stopped);
    KMIP_CHECK(fx.store.get("other-key")->state == KeyState::PreActive); // untouched

    // Explicit Undo rolls back the committed first item.
    fx.session.undo();
    KMIP_CHECK(fx.store.get("pre-key")->state == KeyState::PreActive);
    KMIP_CHECK(!fx.session.hasPendingChanges());
}

KMIP_TEST(batch, continue_on_error_keeps_later_items_and_manual_undo_restores) {
    BatchFixture fx;
    fx.store.upsert(keyWithTimeline("pre-key", KeyState::PreActive));
    fx.store.upsert(keyWithTimeline("bad-revoke-key", KeyState::Active));
    fx.store.upsert(keyWithTimeline("destroy-me", KeyState::Active));

    std::vector<BatchItemRequest> requests;
    requests.push_back(activateItem("pre-key", "b1"));
    requests.push_back(revokeBadDatesItem("bad-revoke-key", "b2"));

    BatchItemRequest destroy;
    destroy.batchItemId = "b3";
    destroy.operation = BatchOperation::Destroy;
    destroy.objectId = "destroy-me";
    destroy.nowSeconds = T + 5;
    requests.push_back(destroy);

    BatchConfig config;
    config.stopOnError = false; // KMIP Batch Error Continuation style
    config.rollbackOnError = false;

    const BatchOutcome outcome = runBatch(fx.session, requests, fx.cred, config);
    KMIP_CHECK_EQ(outcome.results.size(), 3u);
    KMIP_CHECK_EQ(outcome.succeededCount, 2u);
    KMIP_CHECK_EQ(outcome.failedCount, 1u);
    KMIP_CHECK(!outcome.stopped);
    KMIP_CHECK(!outcome.rolledBack);

    // Successful items persisted despite the middle failure.
    KMIP_CHECK(fx.store.get("pre-key")->state == KeyState::Active);
    KMIP_CHECK(fx.store.get("destroy-me")->state == KeyState::Destroyed);
    KMIP_CHECK(fx.store.get("bad-revoke-key")->state == KeyState::Active);

    // The caller can still Undo the whole session journal.
    fx.session.undo();
    KMIP_CHECK(fx.store.get("pre-key")->state == KeyState::PreActive);
    KMIP_CHECK(fx.store.get("destroy-me")->state == KeyState::Active);
}

KMIP_TEST(batch, time_window_denial_is_captured_as_item_failure) {
    BatchFixture fx;
    KeyRecord expired = keyWithTimeline("expired-sign", KeyState::Active,
                                       static_cast<UsageMask>(UsageFlag::Sign));
    expired.protectStopDate = T - 10; // already past protect stop
    fx.store.upsert(expired);

    BatchItemRequest sign;
    sign.batchItemId = "b1";
    sign.operation = BatchOperation::AuthorizeUse;
    sign.objectId = "expired-sign";
    sign.useOperation = UsageFlag::Sign;
    sign.nowSeconds = T;

    const ItemResult result = fx.session.executeItem(sign, fx.cred);
    KMIP_CHECK(!result.ok);
    KMIP_CHECK_EQ(result.errorCode, std::string("AfterProtectStop"));
    KMIP_CHECK(!result.authz.allowed);
}

KMIP_TEST(batch, per_object_acl_and_credential_enforced) {
    KeyStore store;
    store.upsert(keyWithTimeline("allowed-key", KeyState::Active,
                                static_cast<UsageMask>(UsageFlag::Decrypt)));
    store.upsert(keyWithTimeline("denied-key", KeyState::Active,
                                static_cast<UsageMask>(UsageFlag::Decrypt)));

    StaticCredentialVerifier verifier({{"alice", "pw"}});
    MemoryAcl acl;
    acl.grant("alice", "allowed-key", {AclAction::Use}); // no grant on denied-key
    acl.grant("alice", "ghost", {AclAction::Use});         // authorized but absent
    AuthGateway auth(verifier.callback(), acl.callback());
    BatchSession session(store, auth, PolicyConfig{}, T);
    const Credential cred{"alice", "pw"};

    BatchItemRequest decryptAllowed;
    decryptAllowed.operation = BatchOperation::AuthorizeUse;
    decryptAllowed.objectId = "allowed-key";
    decryptAllowed.useOperation = UsageFlag::Decrypt;
    decryptAllowed.nowSeconds = T;
    KMIP_CHECK(session.executeItem(decryptAllowed, cred).ok);

    BatchItemRequest decryptDenied = decryptAllowed;
    decryptDenied.objectId = "denied-key";
    const ItemResult denied = session.executeItem(decryptDenied, cred);
    KMIP_CHECK(!denied.ok);
    KMIP_CHECK_EQ(denied.errorCode, std::string("ACL_DENIED"));

    const ItemResult badCred = session.executeItem(decryptAllowed,
                                                   Credential{"alice", "nope"});
    KMIP_CHECK(!badCred.ok);
    KMIP_CHECK_EQ(badCred.errorCode, std::string("BAD_CREDENTIAL"));

    // Unknown object is reported after auth.
    BatchItemRequest missing = decryptAllowed;
    missing.objectId = "ghost";
    const ItemResult notFound = session.executeItem(missing, cred);
    KMIP_CHECK(!notFound.ok);
    KMIP_CHECK_EQ(notFound.errorCode, std::string("OBJECT_NOT_FOUND"));
}

KMIP_TEST(batch, rekey_escalation_inside_batch_triggers_atomic_rollback) {
    BatchFixture fx;
    fx.store.upsert(keyWithTimeline("pre-key", KeyState::PreActive));
    fx.store.upsert(keyWithTimeline("rekey-old", KeyState::Active, 0x05u));

    std::vector<BatchItemRequest> requests;
    requests.push_back(activateItem("pre-key", "b1"));

    BatchItemRequest attack;
    attack.batchItemId = "b2";
    attack.operation = BatchOperation::ReKey;
    attack.objectId = "rekey-old";
    attack.nowSeconds = T;
    attack.rekey.newId = "pwned-key";
    // 0x05 = Sign|Encrypt; adding Decrypt (0x08) expands the mask.
    attack.rekey.requestedMask = 0x05u | static_cast<UsageMask>(UsageFlag::Decrypt);
    requests.push_back(attack);

    const BatchOutcome outcome = runBatch(fx.session, requests, fx.cred);
    KMIP_CHECK(outcome.rolledBack);
    KMIP_CHECK(outcome.stopped);
    KMIP_CHECK_EQ(outcome.results[1].errorCode, std::string("MASK_ESCALATION"));

    KMIP_CHECK_EQ(fx.store.size(), 2u);
    KMIP_CHECK(!fx.store.contains("pwned-key"));
    KMIP_CHECK(fx.store.get("pre-key")->state == KeyState::PreActive);
    KMIP_CHECK_EQ(fx.store.get("rekey-old")->links.size(), 0u);
}
