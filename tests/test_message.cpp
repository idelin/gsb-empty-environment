// SPDX-License-Identifier: MIT
#include "test_util.hpp"

#include <string>
#include <vector>

#include "kmip_guard/auth.hpp"
#include "kmip_guard/batch.hpp"
#include "kmip_guard/message_codec.hpp"

using namespace kmip_guard;

namespace {

constexpr int64_t T = 1'700'000'000LL;

BatchItemRequest sampleActivate() {
    BatchItemRequest request;
    request.batchItemId = "item-activate";
    request.operation = BatchOperation::Activate;
    request.objectId = "key-pre";
    request.nowSeconds = T;
    return request;
}

BatchItemRequest sampleUse() {
    BatchItemRequest request;
    request.batchItemId = "item-sign";
    request.operation = BatchOperation::AuthorizeUse;
    request.objectId = "key-sign";
    request.useOperation = UsageFlag::Sign;
    request.nowSeconds = T;
    request.policy.allowReadonlyProcessingWhenDeactivated = false;
    return request;
}

BatchItemRequest sampleRevoke() {
    BatchItemRequest request;
    request.batchItemId = "item-revoke";
    request.operation = BatchOperation::Revoke;
    request.objectId = "key-revoke";
    request.nowSeconds = T + 30;
    request.revokeReason = RevokeReason::KeyCompromise;
    request.compromiseOccurrenceDate = T + 10;
    request.compromiseDate = T + 30;
    request.revocationMessage = "suspected leak";
    return request;
}

BatchItemRequest sampleRekey() {
    BatchItemRequest request;
    request.batchItemId = "item-rekey";
    request.operation = BatchOperation::ReKey;
    request.objectId = "key-rekey";
    request.nowSeconds = T + 40;
    request.rekey.newId = "key-rekey-successor";
    request.rekey.requestedMask = 0x05u; // Sign|Encrypt, subset of predecessor
    request.rekey.activateSuccessor = false;
    return request;
}

KeyRecord sampleKey(const std::string& id, KeyState state, UsageMask mask) {
    KeyRecord key;
    key.id = id;
    key.name = id + "-name";
    key.state = state;
    key.usageMask = mask;
    key.cryptographicAlgorithm = 7;
    key.cryptographicLengthBits = 256;
    key.keyMaterial = std::vector<uint8_t>(16, 0x0F);
    key.initialDate = T - 1000;
    key.activationDate = T - 100;
    key.processStartDate = T - 100;
    key.protectStopDate = T + 86400;
    key.deactivationDate = T + 86400 * 2;
    key.compromiseOccurrenceDate = kNoTimestamp;
    key.compromiseDate = kNoTimestamp;
    key.links.push_back(Link{LinkType::Previous, "older-key"});
    key.links.push_back(Link{LinkType::Next, "newer-key"});
    return key;
}

} // namespace

KMIP_TEST(message, batch_request_ttlv_roundtrip_preserves_fields) {
    std::vector<BatchItemRequest> requests = {
        sampleActivate(), sampleUse(), sampleRevoke(), sampleRekey()};

    const std::vector<uint8_t> wire = encodeLifecycleRequestBatch(requests);

    // Wire skeleton: outer tag 0x420001 (RequestMessage), type Structure 0x01.
    KMIP_CHECK_EQ(wire[0], 0x42);
    KMIP_CHECK_EQ(wire[1], 0x00);
    KMIP_CHECK_EQ(wire[2], static_cast<uint8_t>(kmip_tag::kRequestMessage & 0xFF));
    KMIP_CHECK_EQ(wire[3], kmip_tag::kTypeStructure);

    const TtlvItem root = decodeTtlv(wire);
    KMIP_CHECK_EQ(root.tag, kmip_tag::kRequestMessage);
    KMIP_CHECK_EQ(root.findChildren(kmip_tag::kBatchItem).size(), 4u);
    const TtlvItem* header = root.findChild(kmip_tag::kRequestHeader);
    KMIP_CHECK(header != nullptr);
    const TtlvItem* batchCount = header->findChild(kmip_tag::kBatchCount);
    KMIP_CHECK(batchCount != nullptr);
    KMIP_CHECK_EQ(batchCount->asInt32(), 4);

    const std::vector<BatchItemRequest> decoded = decodeLifecycleRequestBatch(wire);
    KMIP_CHECK_EQ(decoded.size(), 4u);

    KMIP_CHECK_EQ(decoded[0].batchItemId, std::string("item-activate"));
    KMIP_CHECK(decoded[0].operation == BatchOperation::Activate);
    KMIP_CHECK_EQ(decoded[0].objectId, std::string("key-pre"));
    KMIP_CHECK_EQ(decoded[0].nowSeconds, T);

    KMIP_CHECK(decoded[1].operation == BatchOperation::AuthorizeUse);
    KMIP_CHECK(decoded[1].useOperation == UsageFlag::Sign);
    KMIP_CHECK(!decoded[1].policy.allowReadonlyProcessingWhenDeactivated);

    KMIP_CHECK(decoded[2].operation == BatchOperation::Revoke);
    KMIP_CHECK(decoded[2].revokeReason == RevokeReason::KeyCompromise);
    KMIP_CHECK_EQ(decoded[2].compromiseOccurrenceDate, T + 10);
    KMIP_CHECK_EQ(decoded[2].compromiseDate, T + 30);
    KMIP_CHECK_EQ(decoded[2].revocationMessage, std::string("suspected leak"));

    KMIP_CHECK(decoded[3].operation == BatchOperation::ReKey);
    KMIP_CHECK_EQ(decoded[3].rekey.newId, std::string("key-rekey-successor"));
    KMIP_CHECK_EQ(decoded[3].rekey.requestedMask, 0x05u);
    KMIP_CHECK(!decoded[3].rekey.activateSuccessor);

    // Convenience helper yields the same result.
    KMIP_CHECK_EQ(roundTripBatch(requests).size(), 4u);
}

KMIP_TEST(message, key_attributes_ttlv_roundtrip) {
    const KeyRecord original = sampleKey("attr-key", KeyState::Compromised, 0x2Au);
    const TtlvItem encoded = encodeKeyAttributes(original);
    const std::vector<uint8_t> wire = encodeTtlv(encoded);

    // The attribute structure carries the State enum with wire value 4.
    const TtlvItem decodedTree = decodeTtlv(wire);
    KMIP_CHECK_EQ(decodedTree.tag, kmip_tag::kTemplateAttribute);
    KMIP_CHECK_EQ(decodedTree.findChild(kmip_tag::kState)->asUint32(), 4u);
    KMIP_CHECK_EQ(decodedTree.findChildren(kmip_tag::kLink).size(), 2u);

    const KeyRecord restored = decodeKeyAttributes(decodedTree);
    KMIP_CHECK_EQ(restored.id, original.id);
    KMIP_CHECK_EQ(restored.name, original.name);
    KMIP_CHECK(restored.state == KeyState::Compromised);
    KMIP_CHECK_EQ(restored.usageMask, 0x2Au);
    KMIP_CHECK_EQ(restored.cryptographicAlgorithm, 7u);
    KMIP_CHECK_EQ(restored.cryptographicLengthBits, 256);
    KMIP_CHECK(restored.keyMaterial == original.keyMaterial);
    KMIP_CHECK_EQ(restored.activationDate, T - 100);
    KMIP_CHECK_EQ(restored.processStartDate, T - 100);
    KMIP_CHECK_EQ(restored.protectStopDate, T + 86400);
    KMIP_CHECK_EQ(restored.deactivationDate, T + 86400 * 2);
    KMIP_CHECK_EQ(restored.links.size(), 2u);
    KMIP_CHECK(restored.links[0] == Link{LinkType::Previous, "older-key"});
    KMIP_CHECK(restored.links[1] == Link{LinkType::Next, "newer-key"});
}

KMIP_TEST(message, strict_codec_rejects_tampered_message) {
    const std::vector<uint8_t> wire = encodeLifecycleRequestBatch({sampleActivate()});

    // Trailing byte after the root message is rejected.
    std::vector<uint8_t> trailing = wire;
    trailing.push_back(0x00);
    KMIP_CHECK_THROWS(decodeLifecycleRequestBatch(trailing), TtlvParseError);

    // Truncated header is rejected.
    std::vector<uint8_t> truncated = wire;
    truncated.resize(5);
    KMIP_CHECK_THROWS(decodeLifecycleRequestBatch(truncated), TtlvParseError);

    // A hand-crafted message with a duplicate singleton State tag inside the
    // payload is rejected by the strict parser during decode.
    const TtlvItem malicious = makeStructure(kmip_tag::kRequestMessage, {
        makeStructure(kmip_tag::kRequestHeader,
                      {makeInteger(kmip_tag::kBatchCount, 1)}),
        makeStructure(kmip_tag::kBatchItem, {
            makeEnumeration(kmip_tag::kOperation, kmip_tag::kOpRevoke),
            makeStructure(kmip_tag::kRequestPayload, {
                makeText(kmip_tag::kUniqueIdentifier, "k"),
                makeEnumeration(kmip_tag::kState, 3),
                makeEnumeration(kmip_tag::kState, 5)})})});
    KMIP_CHECK_THROWS(decodeLifecycleRequestBatch(encodeTtlv(malicious)),
                      TtlvParseError);
}

KMIP_TEST(message, ttlv_batch_drives_full_gateway_flow) {
    // Domain store + host auth/ACL.
    KeyStore store;
    store.upsert(sampleKey("key-pre", KeyState::PreActive, kUsageMaskAll));
    store.upsert(sampleKey("key-sign", KeyState::Active,
                          static_cast<UsageMask>(UsageFlag::Sign)));
    store.upsert(sampleKey("key-rekey", KeyState::Active, 0x05u));
    store.upsert(sampleKey("key-revoke", KeyState::Active, kUsageMaskAll));

    StaticCredentialVerifier verifier({{"gateway", "token"}});
    MemoryAcl acl;
    acl.grantAll("gateway", "*");
    AuthGateway auth(verifier.callback(), acl.callback());
    BatchSession session(store, auth, PolicyConfig{}, T);
    const Credential credential{"gateway", "token"};

    // Client builds a KMIP TTLV batch on the wire; the gateway decodes it and
    // executes the exact same requests through auth -> state/policy -> store.
    const std::vector<BatchItemRequest> wireRequests = {
        sampleActivate(), sampleUse(), sampleRevoke(), sampleRekey()};
    const std::vector<uint8_t> wire = encodeLifecycleRequestBatch(wireRequests);
    const std::vector<BatchItemRequest> decoded = decodeLifecycleRequestBatch(wire);

    const BatchOutcome outcome = runBatch(session, decoded, credential);
    KMIP_CHECK_EQ(outcome.results.size(), 4u);
    for (const ItemResult& result : outcome.results) {
        KMIP_CHECK(result.ok);
        if (!result.ok) std::cerr << result.errorCode << ": " << result.message << '\n';
    }
    KMIP_CHECK_EQ(outcome.succeededCount, 4u);

    KMIP_CHECK(store.get("key-pre")->state == KeyState::Active);

    const KeyRecord signKey = *store.get("key-sign");
    KMIP_CHECK(signKey.state == KeyState::Active);
    // The Sign arbitration happened at T inside the window; the item succeeded.

    const KeyRecord rekeyOld = *store.get("key-rekey");
    const KeyRecord rekeyNew = *store.get("key-rekey-successor");
    KMIP_CHECK(rekeyOld.hasLink(LinkType::Next, "key-rekey-successor"));
    KMIP_CHECK(rekeyNew.hasLink(LinkType::Previous, "key-rekey"));
    KMIP_CHECK_EQ(rekeyNew.usageMask, 0x05u); // no privilege expansion over 0x05

    const KeyRecord revoked = *store.get("key-revoke");
    KMIP_CHECK(revoked.state == KeyState::Compromised);
    KMIP_CHECK_EQ(revoked.compromiseOccurrenceDate, T + 10);
    KMIP_CHECK_EQ(revoked.compromiseDate, T + 30);
}

KMIP_TEST(message, tree_dump_is_readable) {
    const TtlvItem item = makeStructure(kmip_tag::kRequestMessage, {
        makeEnumeration(kmip_tag::kOperation, kmip_tag::kOpActivate)});
    const std::string tree = dumpTtlvTree(item);
    KMIP_CHECK(tree.find("Tag=0x420001") != std::string::npos);
    KMIP_CHECK(tree.find("Type=Structure") != std::string::npos);
    KMIP_CHECK(tree.find("Tag=0x42005C") != std::string::npos);
    KMIP_CHECK(tree.find("Type=Enumeration") != std::string::npos);
}
