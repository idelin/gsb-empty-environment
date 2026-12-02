#include "pivguard/ber_tlv.hpp"

#include <algorithm>
#include <cstring>
#include <sstream>

namespace pivguard {

namespace {

constexpr std::size_t kMaxTagOctets = 4;  // PIV tags are 1..3 octets; reject longer chains

VerifyResult readTag(const Byte* base, std::size_t length, std::size_t& offset,
                     BerTlvNode& node) {
    if (offset >= length) {
        return VerifyResult::failure(ErrorCode::BerTruncated,
                                     "missing tag octet",
                                     "offset=" + std::to_string(offset));
    }
    const Byte first = base[offset++];
    node.tagBytes.push_back(first);
    node.constructed = (first & 0x20) != 0;

    if ((first & 0x1F) != 0x1F) {
        node.tag = first;
        return VerifyResult::success();
    }

    // High-tag-number form: keep reading while the high bit is set.
    std::uint64_t tagNumber = 0;
    bool firstContinuation = true;
    while (true) {
        if (offset >= length) {
            return VerifyResult::failure(ErrorCode::BerTruncated,
                                         "truncated multi-byte tag (continuation expected)");
        }
        const Byte octet = base[offset++];
        node.tagBytes.push_back(octet);
        if (node.tagBytes.size() > kMaxTagOctets) {
            return VerifyResult::failure(ErrorCode::BerInvalidTag,
                                         "multi-byte tag encoding is too long",
                                         toHex(node.tagBytes));
        }

        const Byte payload = static_cast<Byte>(octet & 0x7F);
        if (firstContinuation) {
            // Shortest-form rule: the first base-128 group must be non-zero;
            // this rejects 1F 00 ... and 1F 80 .. (redundant leading zero).
            if (payload == 0) {
                return VerifyResult::failure(ErrorCode::BerInvalidTag,
                                             "redundant leading-zero tag encoding",
                                             toHex(node.tagBytes));
            }
            firstContinuation = false;
        }

        tagNumber = (tagNumber << 7) | payload;
        if (tagNumber > 0xFFFFFFFFull) {
            return VerifyResult::failure(ErrorCode::BerInvalidTag,
                                          "tag number overflows 32 bits");
        }

        if ((octet & 0x80) == 0) {
            break;  // final tag octet
        }
    }

    std::uint32_t canonicalId = 0;
    for (Byte octet : node.tagBytes) {
        canonicalId = (canonicalId << 8) | octet;
    }
    node.tag = canonicalId;
    return VerifyResult::success();
}

VerifyResult readLength(const Byte* base, std::size_t length, std::size_t& offset,
                        std::size_t& valueLength) {
    if (offset >= length) {
        return VerifyResult::failure(ErrorCode::BerTruncated,
                                     "missing length octet");
    }
    const Byte firstLengthOctet = base[offset++];

    if (firstLengthOctet == 0x80) {
        return VerifyResult::failure(ErrorCode::BerIndefiniteLength,
                                     "indefinite length (0x80) is forbidden");
    }

    if ((firstLengthOctet & 0x80) == 0) {
        valueLength = firstLengthOctet;
        return VerifyResult::success();
    }

    const std::size_t octetCount = static_cast<std::size_t>(firstLengthOctet & 0x7F);
    if (octetCount == 0) {
        // 0x80 handled above; 0x8? with low 7 bits zero is exactly 0x80.
        return VerifyResult::failure(ErrorCode::BerIndefiniteLength,
                                     "indefinite length (0x80) is forbidden");
    }
    if (octetCount > sizeof(std::size_t) || octetCount > 8) {
        return VerifyResult::failure(ErrorCode::BerLengthOverflow,
                                     "length encoding declares too many octets",
                                     "count=" + std::to_string(octetCount));
    }
    if (offset + octetCount > length) {
        return VerifyResult::failure(ErrorCode::BerTruncated,
                                     "truncated long-form length");
    }

    const Byte firstValueOctet = base[offset];
    if (firstValueOctet == 0) {
        return VerifyResult::failure(ErrorCode::BerNonMinimalLength,
                                     "non-minimal length: leading zero length octet");
    }

    std::uint64_t decoded = 0;
    for (std::size_t i = 0; i < octetCount; ++i) {
        decoded = (decoded << 8) | base[offset++];
    }

    // Short form already covers 0..127; a long form below 0x80 is never shortest
    // (this rejects the classic 81 05 encoding of length 5).
    if (decoded < 0x80) {
        return VerifyResult::failure(ErrorCode::BerNonMinimalLength,
                                     "non-minimal length encoding (long form for value < 128)",
                                     "encoded=" + std::to_string(decoded));
    }
    if (decoded > static_cast<std::uint64_t>(SIZE_MAX)) {
        return VerifyResult::failure(ErrorCode::BerLengthOverflow,
                                     "length exceeds address space");
    }
    valueLength = static_cast<std::size_t>(decoded);
    return VerifyResult::success();
}

VerifyResult parseOneTlv(const Byte* base, std::size_t length, std::size_t& offset,
                         BerTlvNode& node) {
    const std::size_t tagStart = offset;
    VerifyResult result = readTag(base, length, offset, node);
    if (!result.ok()) {
        return result;
    }

    std::size_t valueLength = 0;
    result = readLength(base, length, offset, valueLength);
    if (!result.ok()) {
        return result;
    }
    node.headerLength = offset - tagStart;  // tag + length octets

    if (valueLength > length - offset) {
        return VerifyResult::failure(
            ErrorCode::BerTruncated, "TLV value extends past end of buffer",
            "tag=0x" + toHex(node.tagBytes) +
                " declaredLength=" + std::to_string(valueLength) +
                " available=" + std::to_string(length - offset));
    }

    node.value.assign(base + offset, base + offset + valueLength);
    offset += valueLength;

    return VerifyResult::success();
}

// Recursive tree parser used by BerTlvNode::parseTree. Frames are parsed by
// parseOneTlv (opaque values); constructed tags are then descended into.
VerifyResult parseTreeRecursive(const Byte* base, std::size_t length,
                                std::size_t& offset, BerTlvNode& node) {
    VerifyResult result = parseOneTlv(base, length, offset, node);
    if (!result.ok()) {
        return result;
    }
    if (!node.constructed) {
        return VerifyResult::success();
    }
    std::vector<BerTlvNode> children;
    std::size_t childOffset = 0;
    while (childOffset < node.value.size()) {
        BerTlvNode child;
        result = parseTreeRecursive(node.value.data(), node.value.size(),
                                    childOffset, child);
        if (!result.ok()) {
            return result;
        }
        children.push_back(std::move(child));
    }
    node.children = std::move(children);
    return VerifyResult::success();
}

}  // namespace

std::uint8_t BerTlvNode::tagClass() const noexcept {
    if (tagBytes.empty()) {
        return 0;
    }
    return static_cast<std::uint8_t>((tagBytes[0] >> 6) & 0x03);
}

std::uint32_t BerTlvNode::tagNumber() const noexcept {
    if (tagBytes.empty()) {
        return 0;
    }
    if (tagBytes.size() == 1) {
        return static_cast<std::uint32_t>(tagBytes[0] & 0x1F);
    }
    std::uint32_t number = 0;
    for (std::size_t i = 1; i < tagBytes.size(); ++i) {
        number = (number << 7) | static_cast<std::uint32_t>(tagBytes[i] & 0x7F);
    }
    return number;
}

const BerTlvNode* BerTlvNode::find(std::uint32_t tagId) const {
    for (const BerTlvNode& child : children) {
        if (child.tag == tagId) {
            return &child;
        }
    }
    return nullptr;
}

std::vector<const BerTlvNode*> BerTlvNode::findAll(std::uint32_t tagId) const {
    std::vector<const BerTlvNode*> matches;
    for (const BerTlvNode& child : children) {
        if (child.tag == tagId) {
            matches.push_back(&child);
        }
    }
    return matches;
}

bool BerTlvNode::contains(std::uint32_t tagId) const {
    return find(tagId) != nullptr;
}

const Bytes* BerTlvNode::childValue(std::uint32_t tagId) const {
    const BerTlvNode* child = find(tagId);
    return child ? &child->value : nullptr;
}

std::string BerTlvNode::dump(std::size_t indent) const {
    std::ostringstream out;
    const std::string pad(indent * 2, ' ');
    out << pad << "TAG " << toHex(tagBytes)
        << (constructed ? " (constructed)" : " (primitive)")
        << " len=" << value.size();
    if (!value.empty()) {
        out << " value=" << toHex(value.data(), std::min(value.size(), std::size_t(48)));
        if (value.size() > 48) {
            out << "...";
        }
    }
    out << '\n';
    for (const BerTlvNode& child : children) {
        out << child.dump(indent + 1);
    }
    return out.str();
}

VerifyResult BerTlvNode::parse(const Byte* data, std::size_t length,
                               BerTlvNode& out) {
    out = BerTlvNode{};
    if (data == nullptr && length != 0) {
        return VerifyResult::failure(ErrorCode::InvalidArgument,
                                     "null data with non-zero length");
    }
    std::size_t offset = 0;
    VerifyResult result = parseOneTlv(data, length, offset, out);
    if (!result.ok()) {
        return result;
    }
    if (offset != length) {
        return VerifyResult::failure(
            ErrorCode::BerTrailingBytes,
            "trailing dirty bytes after root TLV",
            "consumed=" + std::to_string(offset) + " total=" + std::to_string(length) +
                " remaining=" + std::to_string(length - offset));
    }
    return VerifyResult::success();
}

VerifyResult BerTlvNode::parseSequence(const Byte* data, std::size_t length,
                                       std::vector<BerTlvNode>& out) {
    out.clear();
    if (data == nullptr && length != 0) {
        return VerifyResult::failure(ErrorCode::InvalidArgument,
                                     "null data with non-zero length");
    }
    std::size_t offset = 0;
    while (offset < length) {
        BerTlvNode node;
        VerifyResult result = parseOneTlv(data, length, offset, node);
        if (!result.ok()) {
            return result;
        }
        out.push_back(std::move(node));
    }
    return VerifyResult::success();
}

VerifyResult BerTlvNode::parseTree(const Byte* data, std::size_t length,
                                   BerTlvNode& out) {
    out = BerTlvNode{};
    if (data == nullptr && length != 0) {
        return VerifyResult::failure(ErrorCode::InvalidArgument,
                                     "null data with non-zero length");
    }
    std::size_t offset = 0;
    VerifyResult result = parseTreeRecursive(data, length, offset, out);
    if (!result.ok()) {
        return result;
    }
    if (offset != length) {
        return VerifyResult::failure(
            ErrorCode::BerTrailingBytes,
            "trailing dirty bytes after root TLV tree",
            "consumed=" + std::to_string(offset) + " total=" + std::to_string(length));
    }
    return VerifyResult::success();
}

VerifyResult BerTlvNode::parseChildrenAsSequence(
    std::vector<BerTlvNode>& out) const {
    return parseSequence(value.data(), value.size(), out);
}

VerifyResult BerTlvNode::requireUniqueCriticalTags(
    const std::vector<std::uint32_t>& criticalTags) const {
    for (std::uint32_t critical : criticalTags) {
        std::size_t occurrences = 0;
        for (const BerTlvNode& child : children) {
            if (child.tag == critical) {
                ++occurrences;
            }
        }
        if (occurrences > 1) {
            return VerifyResult::failure(
                ErrorCode::BerDuplicateTag,
                "duplicate critical sub-tag inside container; first value wins is "
                "not allowed",
                "tag=0x" + [&] {
                    Byte single = static_cast<Byte>(critical & 0xFF);
                    return toHex(&single, 1);
                }() + " occurrences=" + std::to_string(occurrences));
        }
    }
    return VerifyResult::success();
}

VerifyResult BerTlvNode::requireUniqueCriticalTags(
    std::initializer_list<std::uint32_t> criticalTags) const {
    return requireUniqueCriticalTags(
        std::vector<std::uint32_t>(criticalTags.begin(), criticalTags.end()));
}

Bytes BerTlvNode::encodeLength(std::size_t length) {
    Bytes encoded;
    if (length < 0x80) {
        encoded.push_back(static_cast<Byte>(length));
        return encoded;
    }
    std::uint8_t octets = 0;
    std::size_t probe = length;
    while (probe > 0) {
        ++octets;
        probe >>= 8;
    }
    encoded.push_back(static_cast<Byte>(0x80 | octets));
    for (int i = static_cast<int>(octets) - 1; i >= 0; --i) {
        encoded.push_back(static_cast<Byte>((length >> (8 * i)) & 0xFF));
    }
    return encoded;
}

Bytes BerTlvNode::encodeTlv(std::uint32_t tag, const Byte* value,
                            std::size_t valueLength) {
    if (tag > 0xFF) {
        // Callers with multi-byte tags must use encodeTlvRawTag with the exact
        // raw tag octets; the single-byte helper only accepts tag ids <= 0xFF.
        return {};
    }
    Bytes rawTag{static_cast<Byte>(tag)};
    return encodeTlvRawTag(rawTag, value, valueLength);
}

Bytes BerTlvNode::encodeTlvRawTag(const Bytes& rawTag, const Byte* value,
                                  std::size_t valueLength) {
    Bytes encoded;
    encoded.reserve(rawTag.size() + 1 + valueLength);
    encoded.insert(encoded.end(), rawTag.begin(), rawTag.end());
    Bytes length = encodeLength(valueLength);
    encoded.insert(encoded.end(), length.begin(), length.end());
    if (value != nullptr && valueLength != 0) {
        encoded.insert(encoded.end(), value, value + valueLength);
    }
    return encoded;
}

}  // namespace pivguard
