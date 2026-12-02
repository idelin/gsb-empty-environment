// Strict BER-TLV decoder (ISO/IEC 7816-4 / X.690 BER subset used by PIV).
//
// Guarantees enforced by BerTlvNode::parse / parseSequence:
//   * single-byte tags and high-tag-number (multi-byte) tags; the high-tag
//     form is terminated by a byte with bit 8 clear; over-long chains and
//     redundant leading-zero tag groups are rejected;
//   * definite lengths only: indefinite 0x80 is rejected, long-form lengths
//     must be shortest (81 05 for 5 is rejected; leading zero length octets
//     are rejected), and declared values must fit the buffer;
//   * a parsed TLV sequence must consume every input byte (no truncation and
//     no trailing dirty bytes);
//   * constructed tags (P/C bit set) are recursively decoded; application
//     container objects such as PIV CHUID tag 0x53 (whose P/C bit is clear
//     in the wire encoding but whose value is a TLV collection) are decoded
//     explicitly via parseChildrenAsSequence();
//   * duplicate critical sub-tags are rejected by requireUniqueCriticalTags().
#pragma once

#include "pivguard/result.hpp"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <vector>

namespace pivguard {

struct BerTlvNode {
    // Raw tag octets exactly as on the wire (1..N bytes).
    std::vector<Byte> tagBytes;

    // Canonical integer id: tag octets concatenated big-endian. Single-byte
    // PIV tags therefore compare as 0x30 / 0x34 / 0x35 / 0x3E / 0x53 /
    // 0x7C / 0x80 / 0x81 / 0x82. A multi-byte tag 1F 81 00 becomes 0x1F8100.
    std::uint32_t tag = 0;

    // BER constructed bit (tag first byte, mask 0x20).
    bool constructed = false;

    // Number of octets occupied by tag + length encoding.
    std::size_t headerLength = 0;

    // Value octets (owned copy).
    Bytes value;

    // Recursively decoded children for constructed tags.
    std::vector<BerTlvNode> children;

    bool isConstructed() const noexcept { return constructed; }

    // BER tag class from the top two bits of the first tag octet.
    // 0 = Universal, 1 = Application, 2 = Context-specific, 3 = Private.
    std::uint8_t tagClass() const noexcept;

    // ISO tag number: the low 5 bits for a single-byte tag, otherwise the
    // decoded base-128 high-tag number.
    std::uint32_t tagNumber() const noexcept;

    // First direct child with the given canonical tag id (nullptr if absent).
    const BerTlvNode* find(std::uint32_t tagId) const;

    // All direct children with the given tag id.
    std::vector<const BerTlvNode*> findAll(std::uint32_t tagId) const;

    bool contains(std::uint32_t tagId) const;

    // Value bytes of the first matching direct child, or nullptr.
    const Bytes* childValue(std::uint32_t tagId) const;

    // Human-readable indented dump (diagnostics/tests).
    std::string dump(std::size_t indent = 0) const;

    // Parse exactly one TLV frame from [data, data+length): strict tag/length
    // decoding and value slicing. The whole buffer must be consumed by that
    // single TLV (a second TLV or trailing bytes is an error). The value is
    // retained opaque and children are NOT recursively decoded: PIV field tags
    // such as 0x30/0x34/0x35/0x3E carry the BER constructed bit pattern but
    // their values are fixed opaque data objects. Use parseTree() for a
    // generic recursive BER tree, or parseChildrenAsSequence() on a known
    // protocol container (0x53 CHUID, 0x7C GA template).
    static VerifyResult parse(const Byte* data, std::size_t length,
                              BerTlvNode& out);
    static VerifyResult parse(const Bytes& buffer, BerTlvNode& out) {
        return parse(buffer.data(), buffer.size(), out);
    }

    // Parse one TLV and recursively decode children of tags whose constructed
    // bit (0x20) is set. Every nested value must be fully consumed. This is the
    // generic ISO/IEC 7816-4 / X.690 tree decoder; protocol code that knows
    // the PIV tag layout uses parse() + parseSequence() instead.
    static VerifyResult parseTree(const Byte* data, std::size_t length,
                                   BerTlvNode& out);
    static VerifyResult parseTree(const Bytes& buffer, BerTlvNode& out) {
        return parseTree(buffer.data(), buffer.size(), out);
    }

    // Parse a concatenated sequence of TLVs; the entire buffer must be consumed.
    static VerifyResult parseSequence(const Byte* data, std::size_t length,
                                      std::vector<BerTlvNode>& out);
    static VerifyResult parseSequence(const Bytes& buffer,
                                      std::vector<BerTlvNode>& out) {
        return parseSequence(buffer.data(), buffer.size(), out);
    }

    // Interpret this node's value as a TLV sequence (used for 0x53 CHUID and
    // any other application container whose tag P/C bit is not set).
    VerifyResult parseChildrenAsSequence(std::vector<BerTlvNode>& out) const;

    // Reject if any of `criticalTags` occurs more than once among direct
    // children. Returns BerDuplicateTag with the offending tag in detail.
    VerifyResult requireUniqueCriticalTags(
        const std::vector<std::uint32_t>& criticalTags) const;
    VerifyResult requireUniqueCriticalTags(
        std::initializer_list<std::uint32_t> criticalTags) const;

    // ---- Encoding helpers (canonical shortest form; used by builders/tests) ----

    // Encode a length using the shortest definite form.
    static Bytes encodeLength(std::size_t length);

    // Encode a single-byte tag (tag <= 0xFF) plus canonical length and value.
    static Bytes encodeTlv(std::uint32_t tag, const Byte* value,
                           std::size_t valueLength);
    static Bytes encodeTlv(std::uint32_t tag, const Bytes& value) {
        return encodeTlv(tag, value.data(), value.size());
    }

    // Encode a TLV with an explicit raw tag octet string (supports multi-byte).
    static Bytes encodeTlvRawTag(const Bytes& rawTag, const Byte* value,
                                 std::size_t valueLength);
    static Bytes encodeTlvRawTag(const Bytes& rawTag, const Bytes& value) {
        return encodeTlvRawTag(rawTag, value.data(), value.size());
    }
};

}  // namespace pivguard
