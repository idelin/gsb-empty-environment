// SPDX-License-Identifier: MIT
#include "test_util.hpp"

#include <memory>
#include <string>
#include <vector>

#include "kmip_guard/auth.hpp"
#include "kmip_guard/batch.hpp"
#include "kmip_guard/key_store.hpp"

using namespace kmip_guard;

namespace {

KeyRecord makeOldKey(UsageMask mask = 0x05u /* Sign|Encrypt */) {
    KeyRecord key;
    key.id = "old-key";
    key.name = "primary";
    key.state = KeyState::Active;
    key.usageMask = mask;
    key.cryptographicAlgorithm = kmip_tag::kObjectTypeSymmetricKey; // algorithm id placeholder
    key.cryptographicLengthBits = 256;
    key.keyMaterial = std::vector<uint8_t>(32, 0x11);
    key.activationDate = 1000;
    key.processStartDate = 1000;
    key.protectStopDate = 5000;
    key.deactivationDate = 6000;
    return key;
}

} // namespace

KMIP_TEST(rekey, mask_invariant_rejects_expansion_allows_narrowing) {
    // Equal / subset accepted.
    KMIP_CHECK_EQ(enforceNonEscalatingMask(0x05u, 0x05u), 0x05u);
    KMIP_CHECK_EQ(enforceNonEscalatingMask(0xFFu, 0x01u), 0x01u);   // narrow to Sign
    KMIP_CHECK_EQ(enforceNonEscalatingMask(0xFFu, 0x2Au), 0x2Au);   // processing only
    KMIP_CHECK_EQ(enforceNonEscalatingMask(0x05u, 0x01u), 0x01u);   // drop Encrypt

    // Any added capability is privilege escalation.
    try {
        enforceNonEscalatingMask(0x05u, 0x07u); // adds Verify
        KMIP_CHECK(false);
    } catch (const RekeyError& error) {
        KMIP_CHECK_EQ(static_cast<int>(error.kind),
                      static_cast<int>(RekeyErrorKind::PrivilegeEscalation));
    }
    try {
        enforceNonEscalatingMask(0x05u, 0x0Du); // adds Decrypt
        KMIP_CHECK(false);
    } catch (const RekeyError& error) {
        KMIP_CHECK_EQ(static_cast<int>(error.kind),
                      static_cast<int>(RekeyErrorKind::PrivilegeEscalation));
        KMIP_CHECK(error.what() != nullptr && std::string(error.what()).find("Decrypt") != std::string::npos);
    }
    // Unmodeled high bits are rejected rather than silently carried.
    KMIP_CHECK_THROWS(enforceNonEscalatingMask(0xFFu, 0x100u), RekeyError);
}

KMIP_TEST(rekey, plan_builds_linked_non_privileged_successor) {
    const KeyRecord old = makeOldKey();
    RekeyOptions options;
    options.newId = "new-key-1";
    options.requestedMask = 0x05u;
    options.nowSeconds = 2000;
    options.activateSuccessor = true;
    options.materialGenerator = [](size_t n, const KeyRecord&, uint64_t) {
        return std::vector<uint8_t>(n, 0xAA);
    };

    const RekeyPlan plan = planRekey(old, options);
    KMIP_CHECK_EQ(plan.oldId, std::string("old-key"));
    KMIP_CHECK_EQ(plan.newId, std::string("new-key-1"));
    KMIP_CHECK_EQ(plan.effectiveMask, 0x05u);

    const KeyRecord& successor = plan.successor;
    KMIP_CHECK(successor.state == KeyState::Active);
    KMIP_CHECK_EQ(successor.usageMask, 0x05u); // never wider
    KMIP_CHECK_EQ(successor.cryptographicLengthBits, 256);
    KMIP_CHECK_EQ(successor.keyMaterial.size(), 32u);
    KMIP_CHECK(successor.keyMaterial == std::vector<uint8_t>(32, 0xAA));
    KMIP_CHECK_EQ(successor.links.size(), 1u);
    KMIP_CHECK(successor.links[0].type == LinkType::Previous);
    KMIP_CHECK_EQ(successor.links[0].linkedObjectId, std::string("old-key"));
    KMIP_CHECK_EQ(successor.activationDate, 2000);

    // Different material from the predecessor (fresh key).
    KMIP_CHECK(successor.keyMaterial != old.keyMaterial);

    // Narrowing request is honored.
    RekeyOptions narrow = options;
    narrow.newId = "new-key-narrow";
    narrow.requestedMask = 0x01u; // Sign only
    const RekeyPlan narrowPlan = planRekey(old, narrow);
    KMIP_CHECK_EQ(narrowPlan.successor.usageMask, 0x01u);

    // Terminal / unknown source states are rejected.
    KeyRecord destroyed = makeOldKey();
    destroyed.state = KeyState::Destroyed;
    KMIP_CHECK_THROWS(planRekey(destroyed, options), RekeyError);
}

KMIP_TEST(rekey, session_blocks_escalation_without_partial_state) {
    KeyStore store;
    store.upsert(makeOldKey());

    StaticCredentialVerifier verifier({{"alice", "secret"}});
    MemoryAcl acl;
    AuthGateway auth(verifier.callback(), acl.callback());
    acl.grant("alice", "old-key", {AclAction::ReKey});

    BatchSession session(store, auth, PolicyConfig{}, 1000);
    const Credential credential{"alice", "secret"};

    BatchItemRequest attack;
    attack.batchItemId = "rekey-escalate";
    attack.operation = BatchOperation::ReKey;
    attack.objectId = "old-key";
    attack.nowSeconds = 2000;
    attack.rekey.newId = "evil-expanded";
    attack.rekey.requestedMask = 0x05u | static_cast<UsageMask>(UsageFlag::Decrypt); // 0x0D

    const ItemResult result = session.executeItem(attack, credential);
    KMIP_CHECK(!result.ok);
    KMIP_CHECK_EQ(result.errorCode, std::string("MASK_ESCALATION"));

    // No half-committed state: no successor, no Next link, empty journal.
    KMIP_CHECK_EQ(store.size(), 1u);
    KMIP_CHECK(!store.contains("evil-expanded"));
    const KeyRecord oldAfter = *store.get("old-key");
    KMIP_CHECK_EQ(oldAfter.links.size(), 0u);
    KMIP_CHECK(session.journalSize() == 0u);
}

KMIP_TEST(rekey, successful_rekey_builds_links_and_undo_restores) {
    KeyStore store;
    store.upsert(makeOldKey());

    StaticCredentialVerifier verifier({{"alice", "secret"}});
    MemoryAcl acl;
    AuthGateway auth(verifier.callback(), acl.callback());
    acl.grant("alice", "old-key", {AclAction::ReKey});

    BatchSession session(store, auth, PolicyConfig{}, 1000);
    const Credential credential{"alice", "secret"};

    BatchItemRequest rekey;
    rekey.batchItemId = "rekey-ok";
    rekey.operation = BatchOperation::ReKey;
    rekey.objectId = "old-key";
    rekey.nowSeconds = 2000;
    rekey.rekey.newId = "new-key-ok";
    rekey.rekey.requestedMask = 0x05u;
    rekey.rekey.materialGenerator = [](size_t n, const KeyRecord&, uint64_t) {
        return std::vector<uint8_t>(n, 0xBB);
    };

    const ItemResult result = session.executeItem(rekey, credential);
    KMIP_CHECK(result.ok);
    KMIP_CHECK_EQ(result.createdObjectId, std::string("new-key-ok"));
    KMIP_CHECK_EQ(store.size(), 2u);

    const KeyRecord oldAfter = *store.get("old-key");
    const KeyRecord nextAfter = *store.get("new-key-ok");
    const Link* nextLink = oldAfter.findLink(LinkType::Next);
    KMIP_CHECK(nextLink != nullptr);
    KMIP_CHECK_EQ(nextLink->linkedObjectId, std::string("new-key-ok"));
    const Link* prevLink = nextAfter.findLink(LinkType::Previous);
    KMIP_CHECK(prevLink != nullptr);
    KMIP_CHECK_EQ(prevLink->linkedObjectId, std::string("old-key"));
    KMIP_CHECK_EQ(nextAfter.usageMask, 0x05u);

    // Explicit Undo rolls back both writes in reverse.
    KMIP_CHECK(session.hasPendingChanges());
    session.undo();
    KMIP_CHECK(!session.hasPendingChanges());
    KMIP_CHECK_EQ(store.size(), 1u);
    KMIP_CHECK(!store.contains("new-key-ok"));
    const KeyRecord restored = *store.get("old-key");
    KMIP_CHECK_EQ(restored.links.size(), 0u);
    KMIP_CHECK_EQ(restored.usageMask, 0x05u);

    // Undo is idempotent.
    session.undo();
    KMIP_CHECK_EQ(store.size(), 1u);
}

KMIP_TEST(rekey, acl_denied_principal_cannot_rekey) {
    KeyStore store;
    store.upsert(makeOldKey());

    StaticCredentialVerifier verifier({{"bob", "pw"}});
    MemoryAcl acl;
    acl.grant("alice", "old-key", {AclAction::ReKey}); // bob has no grant
    AuthGateway auth(verifier.callback(), acl.callback());
    BatchSession session(store, auth);

    BatchItemRequest rekey;
    rekey.operation = BatchOperation::ReKey;
    rekey.objectId = "old-key";
    rekey.rekey.newId = "bob-new";
    rekey.rekey.requestedMask = kUsageMaskAll;

    const ItemResult result = session.executeItem(rekey, Credential{"bob", "pw"});
    KMIP_CHECK(!result.ok);
    KMIP_CHECK_EQ(result.errorCode, std::string("ACL_DENIED"));
    KMIP_CHECK_EQ(store.size(), 1u);
    KMIP_CHECK(!store.contains("bob-new"));

    // Bad credential is rejected before ACL.
    const ItemResult badCred =
        session.executeItem(rekey, Credential{"bob", "wrong-password"});
    KMIP_CHECK(!badCred.ok);
    KMIP_CHECK_EQ(badCred.errorCode, std::string("BAD_CREDENTIAL"));
}
