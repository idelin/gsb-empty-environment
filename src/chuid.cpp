#include "pivguard/chuid.hpp"

#include <utility>

namespace pivguard {

Bytes buildChuidSignedRegion(const Bytes& fascn25, const Bytes& guid16,
                             const std::string& expiryYyyymmddAscii) {
    Bytes region;
    const Bytes tlvFascn = BerTlvNode::encodeTlv(kTagFascn, fascn25);
    const Bytes tlvGuid = BerTlvNode::encodeTlv(kTagGuid, guid16);
    const Bytes tlvExpiry = BerTlvNode::encodeTlv(
        kTagExpiry, reinterpret_cast<const Byte*>(expiryYyyymmddAscii.data()),
        expiryYyyymmddAscii.size());

    region.reserve(tlvFascn.size() + tlvGuid.size() + tlvExpiry.size());
    region.insert(region.end(), tlvFascn.begin(), tlvFascn.end());
    region.insert(region.end(), tlvGuid.begin(), tlvGuid.end());
    region.insert(region.end(), tlvExpiry.begin(), tlvExpiry.end());
    return region;
}

namespace {

const BerTlvNode* findInSequence(const std::vector<BerTlvNode>& fields,
                                std::uint32_t tag) {
    for (const BerTlvNode& field : fields) {
        if (field.tag == tag) {
            return &field;
        }
    }
    return nullptr;
}

int indexOfTag(const std::vector<BerTlvNode>& fields, std::uint32_t tag) {
    for (std::size_t i = 0; i < fields.size(); ++i) {
        if (fields[i].tag == tag) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

}  // namespace

VerifyResult parseChuid(const Bytes& chuidTlv, ChuidDocument& document) {
    document = ChuidDocument{};
    document.rawChuidTlv = chuidTlv;

    BerTlvNode root;
    VerifyResult result = BerTlvNode::parse(chuidTlv, root);
    if (!result.ok()) {
        return result;
    }
    if (root.tag != kTagChuid) {
        return VerifyResult::failure(
            ErrorCode::ChuidNotContainer,
            "CHUID root object must be tag 0x53",
            "root tag=0x" + toHex(root.tagBytes));
    }

    // Tag 0x53 is an application tag whose P/C bit is clear on the wire even
    // though its value is a TLV collection; decode the value explicitly.
    std::vector<BerTlvNode> fields;
    result = root.parseChildrenAsSequence(fields);
    if (!result.ok()) {
        return result;
    }
    document.fields = fields;

    // The uniqueness check operates on the explicitly parsed container children.
    root.children = fields;
    result = root.requireUniqueCriticalTags(
        {kTagFascn, kTagGuid, kTagExpiry, kTagChuidSignature});
    if (!result.ok()) {
        return VerifyResult::failure(ErrorCode::ChuidDuplicateField,
                                    result.reason, result.detail);
    }

    const BerTlvNode* fascnNode = findInSequence(fields, kTagFascn);
    const BerTlvNode* guidNode = findInSequence(fields, kTagGuid);
    const BerTlvNode* expiryNode = findInSequence(fields, kTagExpiry);
    const BerTlvNode* signatureNode = findInSequence(fields, kTagChuidSignature);

    if (fascnNode == nullptr) {
        return VerifyResult::failure(ErrorCode::ChuidMissingFascn,
                                     "CHUID is missing tag 0x30 FASC-N");
    }
    if (guidNode == nullptr) {
        return VerifyResult::failure(ErrorCode::ChuidMissingGuid,
                                     "CHUID is missing tag 0x34 GUID");
    }
    if (expiryNode == nullptr) {
        return VerifyResult::failure(ErrorCode::ChuidMissingExpiry,
                                     "CHUID is missing tag 0x35 expiration date");
    }
    if (signatureNode == nullptr || signatureNode->value.empty()) {
        return VerifyResult::failure(ErrorCode::ChuidMissingSignature,
                                     "CHUID is missing tag 0x3E asymmetric signature");
    }

    // Canonical PIV field order: 30 -> 34 -> 35 -> 3E. Reordering is treated
    // as a binding violation because the signed region is defined in this order.
    const int i30 = indexOfTag(fields, kTagFascn);
    const int i34 = indexOfTag(fields, kTagGuid);
    const int i35 = indexOfTag(fields, kTagExpiry);
    const int i3E = indexOfTag(fields, kTagChuidSignature);
    if (!(i30 >= 0 && i34 > i30 && i35 > i34 && i3E > i35)) {
        return VerifyResult::failure(
            ErrorCode::ChuidFieldOrder,
            "CHUID critical fields must appear in canonical order 30,34,35,3E",
            "indices=" + std::to_string(i30) + "," + std::to_string(i34) + "," +
                std::to_string(i35) + "," + std::to_string(i3E));
    }

    if (fascnNode->value.size() != kFascnLength) {
        return VerifyResult::failure(
            ErrorCode::FascnLength, "tag 0x30 FASC-N must carry exactly 25 bytes",
            "actual=" + std::to_string(fascnNode->value.size()));
    }
    document.fascnBytes = fascnNode->value;

    FascnInfo fascnInfo;
    result = FascnCodec::validate(document.fascnBytes.data(),
                                  document.fascnBytes.size(), &fascnInfo);
    if (!result.ok()) {
        return result;
    }
    document.fascn = std::move(fascnInfo);

    if (guidNode->value.size() != kGuidLength) {
        return VerifyResult::failure(
            ErrorCode::BerInvalidValue, "tag 0x34 GUID must carry exactly 16 bytes",
            "actual=" + std::to_string(guidNode->value.size()));
    }
    document.guid = guidNode->value;

    if (expiryNode->value.size() != kExpiryLength) {
        return VerifyResult::failure(
            ErrorCode::ChuidBadExpiry,
            "tag 0x35 expiration date must be exactly 8 ASCII bytes YYYYMMDD",
            "actual=" + std::to_string(expiryNode->value.size()));
    }
    document.expiryAscii.assign(
        reinterpret_cast<const char*>(expiryNode->value.data()), kExpiryLength);
    std::uint32_t expiryYyyymmdd = 0;
    if (!parseYyyymmdd(document.expiryAscii, expiryYyyymmdd)) {
        return VerifyResult::failure(
            ErrorCode::ChuidBadExpiry,
            "tag 0x35 is not a valid YYYYMMDD calendar date",
            "value=" + document.expiryAscii);
    }
    document.expiryYyyymmdd = expiryYyyymmdd;
    document.signature = signatureNode->value;

    // dataDigits layout: agency(4) + system(6) + credential(14) + series(4) + issue(4).
    const std::string& digits = document.fascn.dataDigits;
    if (digits.size() == 32) {
        document.agencyCode = digits.substr(0, 4);
        document.systemCode = digits.substr(4, 6);
        document.credentialNumber = digits.substr(10, 14);
    }

    document.canonicalSignedRegion = buildChuidSignedRegion(
        document.fascnBytes, document.guid, document.expiryAscii);
    return VerifyResult::success("CHUID structure valid");
}

VerifyResult verifyChuidDocument(const ChuidDocument& document,
                                 const ChuidSignatureVerifier& signatureVerifier,
                                 std::uint32_t todayYyyymmdd) {
    const std::uint32_t today =
        todayYyyymmdd != 0 ? todayYyyymmdd : systemTodayYyyymmdd();
    if (isExpired(document.expiryYyyymmdd, today)) {
        return VerifyResult::failure(
            ErrorCode::ChuidExpired, "CHUID card expiration date has passed",
            "expiry=" + std::to_string(document.expiryYyyymmdd) +
                " today=" + std::to_string(today));
    }
    if (!signatureVerifier) {
        return VerifyResult::failure(ErrorCode::SignatureCallbackMissing,
                                     "no CHUID signature verification callback injected");
    }
    VerifyResult verified =
        signatureVerifier(document.canonicalSignedRegion, document.signature);
    if (!verified.ok()) {
        return VerifyResult::failure(
            ErrorCode::SignatureRejected,
            "CHUID 0x3E signature did not verify over the canonical 30/34/35 region",
            verified.toString());
    }
    return VerifyResult::success("CHUID signature and validity confirmed");
}

VerifyResult verifyChuid(const Bytes& chuidTlv,
                         const ChuidSignatureVerifier& signatureVerifier,
                         std::uint32_t todayYyyymmdd,
                         ChuidDocument* document) {
    ChuidDocument parsed;
    VerifyResult result = parseChuid(chuidTlv, parsed);
    if (!result.ok()) {
        return result;
    }
    result = verifyChuidDocument(parsed, signatureVerifier, todayYyyymmdd);
    if (!result.ok()) {
        return result;
    }
    if (document != nullptr) {
        *document = std::move(parsed);
    }
    return VerifyResult::success("CHUID verified");
}

}  // namespace pivguard
