// SPDX-License-Identifier: MIT
#include "kmip_guard/message_codec.hpp"

#include <sstream>

namespace kmip_guard {

namespace {

uint32_t batchOperationToWire(BatchOperation operation) {
    switch (operation) {
        case BatchOperation::Activate:     return kmip_tag::kOpActivate;
        case BatchOperation::Revoke:       return kmip_tag::kOpRevoke;
        case BatchOperation::Destroy:       return kmip_tag::kOpDestroy;
        case BatchOperation::ReKey:        return kmip_tag::kOpReKey;
        // Library profile pseudo-operation: an arbitration-only item whose
        // real cryptographic intent is carried by the UsageMask bit.
        case BatchOperation::AuthorizeUse: return 0x000000F0u;
    }
    return 0;
}

BatchOperation batchOperationFromWire(uint32_t wire) {
    switch (wire) {
        case kmip_tag::kOpActivate: return BatchOperation::Activate;
        case kmip_tag::kOpRevoke:   return BatchOperation::Revoke;
        case kmip_tag::kOpDestroy:  return BatchOperation::Destroy;
        case kmip_tag::kOpReKey:    return BatchOperation::ReKey;
        case 0x000000F0u:           return BatchOperation::AuthorizeUse;
        default:
            throw std::invalid_argument("message codec: unsupported KMIP Operation value 0x" +
                                        [&] {
                                            static const char* d = "0123456789ABCDEF";
                                            std::string h;
                                            for (int i = 7; i >= 0; --i)
                                                h.push_back(d[(wire >> (4 * i)) & 0xF]);
                                            return h;
                                        }());
    }
}

void appendDateTime(std::vector<TtlvItem>& items, Tag tag, int64_t value) {
    if (value != kNoTimestamp) items.push_back(makeDateTime(tag, value));
}

int64_t readDateTimeOr(const TtlvItem* item, int64_t fallback) {
    if (item == nullptr) return fallback;
    return item->asDateTimeSeconds();
}

} // namespace

TtlvItem encodeKeyAttributes(const KeyRecord& record) {
    std::vector<TtlvItem> attrs;
    attrs.push_back(makeText(kmip_tag::kUniqueIdentifier, record.id));
    if (!record.name.empty()) attrs.push_back(makeText(kmip_tag::kName, record.name));
    attrs.push_back(makeEnumeration(kmip_tag::kState, keyStateToWire(record.state)));
    attrs.push_back(makeEnumeration(kmip_tag::kCryptographicUsageMask, record.usageMask));
    if (record.cryptographicAlgorithm != 0)
        attrs.push_back(makeEnumeration(kmip_tag::kCryptographicAlgorithm,
                                        record.cryptographicAlgorithm));
    if (record.cryptographicLengthBits != 0)
        attrs.push_back(makeInteger(kmip_tag::kCryptographicLength,
                                    record.cryptographicLengthBits));
    appendDateTime(attrs, kmip_tag::kInitialDate, record.initialDate > 0 ? record.initialDate
                                                                          : kNoTimestamp);
    appendDateTime(attrs, kmip_tag::kActivationDate, record.activationDate);
    appendDateTime(attrs, kmip_tag::kProcessStartDate, record.processStartDate);
    appendDateTime(attrs, kmip_tag::kProtectStopDate, record.protectStopDate);
    appendDateTime(attrs, kmip_tag::kDeactivationDate, record.deactivationDate);
    appendDateTime(attrs, kmip_tag::kDestroyDate, record.destroyDate);
    appendDateTime(attrs, kmip_tag::kCompromiseOccurrenceDate,
                   record.compromiseOccurrenceDate);
    appendDateTime(attrs, kmip_tag::kCompromiseDate, record.compromiseDate);
    if (!record.revocationMessage.empty())
        attrs.push_back(makeText(kmip_tag::kRevocationMessage, record.revocationMessage));
    if (!record.keyMaterial.empty())
        attrs.push_back(makeByteString(kmip_tag::kKeyValue, record.keyMaterial));
    for (const Link& link : record.links) {
        attrs.push_back(makeStructure(
            kmip_tag::kLink,
            {makeEnumeration(kmip_tag::kLinkType, linkTypeToWire(link.type)),
             makeText(kmip_tag::kLinkedObjectIdentifier, link.linkedObjectId)}));
    }
    return makeStructure(kmip_tag::kTemplateAttribute, std::move(attrs));
}

KeyRecord decodeKeyAttributes(const TtlvItem& node) {
    KeyRecord record;
    if (const TtlvItem* id = node.findChild(kmip_tag::kUniqueIdentifier))
        record.id = id->asText();
    if (const TtlvItem* name = node.findChild(kmip_tag::kName))
        record.name = name->asText();
    if (const TtlvItem* state = node.findChild(kmip_tag::kState))
        record.state = keyStateFromWire(state->asUint32());
    if (const TtlvItem* mask = node.findChild(kmip_tag::kCryptographicUsageMask))
        record.usageMask = mask->asUint32() & kUsageMaskAll;
    if (const TtlvItem* alg = node.findChild(kmip_tag::kCryptographicAlgorithm))
        record.cryptographicAlgorithm = alg->asUint32();
    if (const TtlvItem* len = node.findChild(kmip_tag::kCryptographicLength))
        record.cryptographicLengthBits = len->asInt32();
    if (const TtlvItem* d = node.findChild(kmip_tag::kInitialDate))
        record.initialDate = d->asDateTimeSeconds();
    if (const TtlvItem* d = node.findChild(kmip_tag::kActivationDate))
        record.activationDate = d->asDateTimeSeconds();
    if (const TtlvItem* d = node.findChild(kmip_tag::kProcessStartDate))
        record.processStartDate = d->asDateTimeSeconds();
    if (const TtlvItem* d = node.findChild(kmip_tag::kProtectStopDate))
        record.protectStopDate = d->asDateTimeSeconds();
    if (const TtlvItem* d = node.findChild(kmip_tag::kDeactivationDate))
        record.deactivationDate = d->asDateTimeSeconds();
    if (const TtlvItem* d = node.findChild(kmip_tag::kDestroyDate))
        record.destroyDate = d->asDateTimeSeconds();
    if (const TtlvItem* d = node.findChild(kmip_tag::kCompromiseOccurrenceDate))
        record.compromiseOccurrenceDate = d->asDateTimeSeconds();
    if (const TtlvItem* d = node.findChild(kmip_tag::kCompromiseDate))
        record.compromiseDate = d->asDateTimeSeconds();
    if (const TtlvItem* msg = node.findChild(kmip_tag::kRevocationMessage))
        record.revocationMessage = msg->asText();
    if (const TtlvItem* kv = node.findChild(kmip_tag::kKeyValue))
        record.keyMaterial = kv->asBytes();
    for (const TtlvItem* linkNode : node.findChildren(kmip_tag::kLink)) {
        Link link;
        if (const TtlvItem* type = linkNode->findChild(kmip_tag::kLinkType))
            link.type = linkTypeFromWire(type->asUint32());
        if (const TtlvItem* target = linkNode->findChild(kmip_tag::kLinkedObjectIdentifier))
            link.linkedObjectId = target->asText();
        record.links.push_back(std::move(link));
    }
    return record;
}

std::vector<uint8_t> encodeLifecycleRequestBatch(
    const std::vector<BatchItemRequest>& requests) {
    std::vector<TtlvItem> rootChildren;

    std::vector<TtlvItem> headerChildren;
    headerChildren.push_back(makeInteger(kmip_tag::kBatchCount,
                                         static_cast<int32_t>(requests.size())));
    rootChildren.push_back(makeStructure(kmip_tag::kRequestHeader, std::move(headerChildren)));

    for (const BatchItemRequest& request : requests) {
        std::vector<TtlvItem> batchChildren;
        if (!request.batchItemId.empty())
            batchChildren.push_back(makeText(kmip_tag::kUniqueBatchItemId,
                                              request.batchItemId));
        batchChildren.push_back(makeEnumeration(kmip_tag::kOperation,
                                                batchOperationToWire(request.operation)));

        std::vector<TtlvItem> payload;
        payload.push_back(makeText(kmip_tag::kUniqueIdentifier, request.objectId));
        const int64_t now = request.nowSeconds;
        if (now != 0) payload.push_back(makeDateTime(kmip_tag::kTimeStamp, now));

        switch (request.operation) {
            case BatchOperation::AuthorizeUse:
                payload.push_back(makeEnumeration(
                    kmip_tag::kCryptographicUsageMask,
                    static_cast<uint32_t>(request.useOperation)));
                payload.push_back(makeBoolean(kmip_tag::kPolicyAllowReadonly,
                                              request.policy.allowReadonlyProcessingWhenDeactivated));
                break;
            case BatchOperation::Revoke: {
                std::vector<TtlvItem> reasonChildren;
                reasonChildren.push_back(makeEnumeration(
                    kmip_tag::kRevocationReasonCode,
                    revokeReasonToWire(request.revokeReason)));
                if (!request.revocationMessage.empty())
                    reasonChildren.push_back(makeText(kmip_tag::kRevocationMessage,
                                                      request.revocationMessage));
                payload.push_back(makeStructure(kmip_tag::kRevocationReason,
                                               std::move(reasonChildren)));
                appendDateTime(payload, kmip_tag::kCompromiseOccurrenceDate,
                               request.compromiseOccurrenceDate);
                appendDateTime(payload, kmip_tag::kCompromiseDate, request.compromiseDate);
                break;
            }
            case BatchOperation::ReKey:
                payload.push_back(makeEnumeration(kmip_tag::kCryptographicUsageMask,
                                                 request.rekey.requestedMask));
                if (!request.rekey.newId.empty())
                    payload.push_back(makeText(kmip_tag::kNewUniqueIdentifier,
                                                request.rekey.newId));
                payload.push_back(makeBoolean(kmip_tag::kRekeyActivateSuccessor,
                                              request.rekey.activateSuccessor));
                break;
            case BatchOperation::Activate:
            case BatchOperation::Destroy:
                break;
        }

        batchChildren.push_back(makeStructure(kmip_tag::kRequestPayload, std::move(payload)));
        rootChildren.push_back(makeStructure(kmip_tag::kBatchItem, std::move(batchChildren)));
    }

    const TtlvItem message = makeStructure(kmip_tag::kRequestMessage, std::move(rootChildren));
    return encodeTtlv(message);
}

std::vector<BatchItemRequest> decodeLifecycleRequestBatch(
    const std::vector<uint8_t>& bytes, const TtlvParseOptions& options) {
    const TtlvItem root = decodeTtlv(bytes, options);
    if (!root.isStructure()) {
        throw std::invalid_argument("KMIP request root must be a Structure");
    }

    std::vector<BatchItemRequest> requests;
    for (const TtlvItem* batchNode : root.findChildren(kmip_tag::kBatchItem)) {
        BatchItemRequest request;
        if (const TtlvItem* id = batchNode->findChild(kmip_tag::kUniqueBatchItemId))
            request.batchItemId = id->asText();

        const TtlvItem* opNode = batchNode->findChild(kmip_tag::kOperation);
        if (opNode == nullptr)
            throw std::invalid_argument("BatchItem missing Operation");
        request.operation = batchOperationFromWire(opNode->asUint32());

        const TtlvItem* payload = batchNode->findChild(kmip_tag::kRequestPayload);
        if (payload == nullptr)
            throw std::invalid_argument("BatchItem missing RequestPayload");

        if (const TtlvItem* objectId = payload->findChild(kmip_tag::kUniqueIdentifier))
            request.objectId = objectId->asText();
        if (request.objectId.empty())
            throw std::invalid_argument("RequestPayload missing Unique Identifier");

        request.nowSeconds = readDateTimeOr(payload->findChild(kmip_tag::kTimeStamp), 0);

        switch (request.operation) {
            case BatchOperation::AuthorizeUse: {
                const TtlvItem* mask =
                    payload->findChild(kmip_tag::kCryptographicUsageMask);
                if (mask == nullptr)
                    throw std::invalid_argument("AuthorizeUse payload missing Usage Mask");
                const uint32_t bit = mask->asUint32();
                auto flag = usageFlagFromBit(bit);
                if (!flag)
                    throw std::invalid_argument("AuthorizeUse Usage Mask is not a single governed bit");
                request.useOperation = *flag;
                if (const TtlvItem* allow = payload->findChild(kmip_tag::kPolicyAllowReadonly))
                    request.policy.allowReadonlyProcessingWhenDeactivated = allow->asBool();
                break;
            }
            case BatchOperation::Revoke: {
                const TtlvItem* reason = payload->findChild(kmip_tag::kRevocationReason);
                if (reason == nullptr)
                    throw std::invalid_argument("Revoke payload missing Revocation Reason");
                const TtlvItem* code = reason->findChild(kmip_tag::kRevocationReasonCode);
                if (code == nullptr)
                    throw std::invalid_argument("Revocation Reason missing code");
                request.revokeReason = revokeReasonFromWire(code->asUint32());
                if (const TtlvItem* message =
                        reason->findChild(kmip_tag::kRevocationMessage))
                    request.revocationMessage = message->asText();
                request.compromiseOccurrenceDate = readDateTimeOr(
                    payload->findChild(kmip_tag::kCompromiseOccurrenceDate), kNoTimestamp);
                request.compromiseDate = readDateTimeOr(
                    payload->findChild(kmip_tag::kCompromiseDate), kNoTimestamp);
                break;
            }
            case BatchOperation::ReKey: {
                if (const TtlvItem* mask =
                        payload->findChild(kmip_tag::kCryptographicUsageMask))
                    request.rekey.requestedMask = mask->asUint32() & kUsageMaskAll;
                if (const TtlvItem* newId =
                        payload->findChild(kmip_tag::kNewUniqueIdentifier))
                    request.rekey.newId = newId->asText();
                if (const TtlvItem* activate =
                        payload->findChild(kmip_tag::kRekeyActivateSuccessor))
                    request.rekey.activateSuccessor = activate->asBool();
                break;
            }
            case BatchOperation::Activate:
            case BatchOperation::Destroy:
                break;
        }
        requests.push_back(std::move(request));
    }

    if (requests.empty())
        throw std::invalid_argument("KMIP request contains no BatchItem");
    return requests;
}

std::vector<BatchItemRequest> roundTripBatch(
    const std::vector<BatchItemRequest>& requests) {
    return decodeLifecycleRequestBatch(encodeLifecycleRequestBatch(requests));
}

std::string dumpTtlvTree(const TtlvItem& item, size_t indent) {
    std::ostringstream out;
    const std::string pad(indent * 2, ' ');
    uint8_t tagBytes[3] = {static_cast<uint8_t>((item.tag >> 16) & 0xFF),
                           static_cast<uint8_t>((item.tag >> 8) & 0xFF),
                           static_cast<uint8_t>(item.tag & 0xFF)};
    out << pad << "Tag=0x" << toHex(tagBytes, 3) << " Type=" << itemTypeName(item.type)
        << " Len=" << item.value.size();
    if (item.isStructure()) {
        out << " Children=" << item.children.size() << '\n';
        for (const TtlvItem& child : item.children) out << dumpTtlvTree(child, indent + 1);
    } else {
        out << " Value=" << toHex(item.value) << '\n';
    }
    return out.str();
}

} // namespace kmip_guard
