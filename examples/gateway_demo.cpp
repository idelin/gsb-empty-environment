// SPDX-License-Identifier: MIT
// End-to-end embedding example: TTLV codec + lifecycle + arbitration +
// authenticated batch with Stop/Undo. Build: kmip_demo target.
#include <iostream>
#include <string>
#include <vector>

#include "kmip_guard/kmip_guard.hpp"

using namespace kmip_guard;

namespace {
constexpr int64_t T0 = 1'700'000'000LL; // 2023-11-14T22:13:20Z
} // namespace

int main() {
    std::cout << "=== kmip_guard KMIP v2.1 gateway demo ===\n\n";

    KeyStore store;
    KeyRecord key;
    key.id = "demo-key-0001";
    key.name = "payment-signing-key";
    key.state = KeyState::PreActive;
    key.usageMask = static_cast<UsageMask>(UsageFlag::Sign) |
                    static_cast<UsageMask>(UsageFlag::Verify) |
                    static_cast<UsageMask>(UsageFlag::Encrypt) |
                    static_cast<UsageMask>(UsageFlag::Decrypt);
    key.cryptographicAlgorithm = 0x00000003u; // AES (profile placeholder)
    key.cryptographicLengthBits = 256;
    key.keyMaterial = std::vector<uint8_t>(32, 0x2A);
    key.activationDate = T0;
    key.processStartDate = T0;
    key.protectStopDate = T0 + 30 * 86400;
    key.deactivationDate = T0 + 60 * 86400;
    store.upsert(key);

    StaticCredentialVerifier verifier({{"gateway-svc", "host-issued-token"}});
    MemoryAcl acl;
    acl.grantAll("gateway-svc", "*");
    AuthGateway auth(verifier.callback(), acl.callback());
    BatchSession session(store, auth, PolicyConfig{}, T0);
    const Credential credential{"gateway-svc", "host-issued-token"};

    // 1) TTLV encode/decode of a lifecycle batch on the wire.
    BatchItemRequest activate;
    activate.batchItemId = "batch-1/activate";
    activate.operation = BatchOperation::Activate;
    activate.objectId = key.id;
    activate.nowSeconds = T0;

    BatchItemRequest signNow;
    signNow.batchItemId = "batch-1/sign";
    signNow.operation = BatchOperation::AuthorizeUse;
    signNow.objectId = key.id;
    signNow.useOperation = UsageFlag::Sign;
    signNow.nowSeconds = T0 + 10;

    const std::vector<uint8_t> wire = encodeLifecycleRequestBatch({activate, signNow});
    std::cout << "Encoded KMIP RequestMessage: " << wire.size() << " bytes\n";
    const TtlvItem tree = decodeTtlv(wire);
    std::cout << dumpTtlvTree(tree) << '\n';

    std::cout << "--- Executing decoded batch (Activate + Sign inside window) ---\n";
    std::vector<BatchItemRequest> decoded = decodeLifecycleRequestBatch(wire);
    BatchOutcome outcome = runBatch(session, decoded, credential);
    for (const ItemResult& r : outcome.results) std::cout << "  " << r.batchItemId
                                                          << " -> " << (r.ok ? "allowed" : r.errorCode)
                                                          << '\n';
    std::cout << "Key state now: " << keyStateName(store.get(key.id)->state) << "\n\n";

    // 2) After Protect Stop Date, protection use must be refused.
    std::cout << "--- Sign after Protect Stop Date ---\n";
    BatchItemRequest lateSign = signNow;
    lateSign.batchItemId = "batch-2/late-sign";
    lateSign.nowSeconds = T0 + 31 * 86400;
    ItemResult late = session.executeItem(lateSign, credential);
    std::cout << "  result: " << (late.ok ? "ALLOWED (unexpected!)" : "DENIED " + late.errorCode)
              << '\n';

    // 3) Revoke with an impossible compromise date ordering -> atomic rollback.
    std::cout << "\n--- Revoke with CompromiseOccurrence > CompromiseDate ---\n";
    BatchItemRequest badRevoke;
    badRevoke.batchItemId = "batch-3/bad-revoke";
    badRevoke.operation = BatchOperation::Revoke;
    badRevoke.objectId = key.id;
    badRevoke.nowSeconds = T0 + 40 * 86400;
    badRevoke.revokeReason = RevokeReason::KeyCompromise;
    badRevoke.compromiseOccurrenceDate = T0 + 41 * 86400;
    badRevoke.compromiseDate = T0 + 40 * 86400;
    // A fresh session models one KMIP batch request; its journal is isolated.
    BatchSession atomicSession(store, auth, PolicyConfig{}, T0);
    BatchOutcome rollbackOutcome = runBatch(atomicSession, {badRevoke}, credential);
    std::cout << "  rolledBack=" << rollbackOutcome.rolledBack
              << " error=" << rollbackOutcome.results[0].errorCode << '\n';
    std::cout << "  key state remains: " << keyStateName(store.get(key.id)->state)
              << " (failed item never committed)\n";

    // 4) Re-key trying to widen the usage mask is blocked; legitimate rekey links.
    std::cout << "\n--- Re-key privilege-escalation attempt ---\n";
    BatchItemRequest evilRekey;
    evilRekey.batchItemId = "batch-4/evil-rekey";
    evilRekey.operation = BatchOperation::ReKey;
    evilRekey.objectId = key.id;
    evilRekey.nowSeconds = T0 + 5 * 86400;
    evilRekey.rekey.newId = "demo-key-0001-expanded";
    evilRekey.rekey.requestedMask = key.usageMask | static_cast<UsageMask>(UsageFlag::Derive);
    BatchSession rekeySession(store, auth, PolicyConfig{}, T0);
    ItemResult evil = rekeySession.executeItem(evilRekey, credential);
    std::cout << "  result: " << (evil.ok ? "CREATED (unexpected!)" : "BLOCKED " + evil.errorCode)
              << '\n';

    BatchItemRequest goodRekey = evilRekey;
    goodRekey.batchItemId = "batch-4/good-rekey";
    goodRekey.rekey.newId = "demo-key-0002";
    goodRekey.rekey.requestedMask = key.usageMask; // no expansion
    ItemResult good = rekeySession.executeItem(goodRekey, credential);
    std::cout << "  rekey: " << good.message << '\n';
    const KeyRecord oldRec = *store.get(key.id);
    const KeyRecord newRec = *store.get("demo-key-0002");
    std::cout << "  link old->new: "
              << (oldRec.findLink(LinkType::Next) ? oldRec.findLink(LinkType::Next)->linkedObjectId
                                                 : "<none>")
              << '\n';
    std::cout << "  link new->old: "
              << (newRec.findLink(LinkType::Previous) ? newRec.findLink(LinkType::Previous)->linkedObjectId
                                                      : "<none>")
              << '\n';

    // 5) Undo the successful re-key via the session journal.
    std::cout << "\n--- Undo session journal (rolls back the Re-key) ---\n";
    rekeySession.undo();
    std::cout << "  store size after Undo: " << store.size()
              << " (successor removed: " << (!store.contains("demo-key-0002") ? "yes" : "no")
              << "), old links: " << store.get(key.id)->links.size()
              << ", old state: " << keyStateName(store.get(key.id)->state) << '\n';

    std::cout << "\nDemo complete.\n";
    return 0;
}
