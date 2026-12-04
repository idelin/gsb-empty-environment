// SPDX-License-Identifier: MIT
// Strict, zero-dependency KMIP v2.1 binary TTLV codec (C++17).
//
// Wire layout (all multi-byte integers big-endian):
//   +----------------- 8 byte header ------------------+
//   | Tag[3] = 0x42 0x00 xx | Type[1] | Length[4] BE  |
//   +--------------------------------------------------+
//   | Value[Length] (semantic, unpadded)               |
//   | Padding[pad] = zero bytes, pad = (8-Length%8)%8 |
//   +--------------------------------------------------+
//
// The decoder is fail-closed: unknown type codes, wrong scalar lengths,
// non-zero padding, nesting beyond the configured depth, duplicate
// single-value sibling tags and trailing bytes are all rejected with a
// typed TtlvParseError carrying the offending offset.
#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "kmip_guard/kmip_tags.hpp"

namespace kmip_guard {

using Tag = uint32_t;

enum class ItemType : uint8_t {
    Structure = kmip_tag::kTypeStructure,
    Integer = kmip_tag::kTypeInteger,
    LongInteger = kmip_tag::kTypeLongInteger,
    BigInteger = kmip_tag::kTypeBigInteger,
    Enumeration = kmip_tag::kTypeEnumeration,
    Boolean = kmip_tag::kTypeBoolean,
    TextString = kmip_tag::kTypeTextString,
    ByteString = kmip_tag::kTypeByteString,
    DateTime = kmip_tag::kTypeDateTime,
    Interval = kmip_tag::kTypeInterval,
};

constexpr uint8_t itemTypeCode(ItemType type) noexcept { return static_cast<uint8_t>(type); }
bool isValidItemTypeCode(uint8_t code) noexcept;
const char* itemTypeName(ItemType type) noexcept;
const char* itemTypeNameCode(uint8_t code) noexcept;

enum class ParseErrorKind {
    TruncatedHeader,        // fewer than 8 bytes for a header
    TruncatedValue,         // declared value/padding runs past the buffer
    InvalidItemType,        // type byte outside 0x01..0x0A
    IllegalScalarLength,    // fixed-width scalar length mismatch
    InvalidScalarValue,     // e.g. Boolean byte not 0/1
    InvalidTextEncoding,    // TextString is not valid UTF-8
    NonZeroPadding,         // alignment padding contains a non-zero byte
    NestingTooDeep,         // structure nesting exceeds ParseOptions::maxDepth
    DuplicateSingletonTag,  // same non-repeatable tag appears twice as siblings
    TrailingBytes,          // bytes remain after the single root item
    LengthLimitExceeded,    // semantic Length above ParseOptions::maxValueLength
    TagOverflow,            // tag does not fit in 24 bits while encoding
    LengthOverflow,         // encoded length does not fit in 4 bytes
};

const char* parseErrorKindName(ParseErrorKind kind) noexcept;

class TtlvParseError : public std::runtime_error {
public:
    ParseErrorKind kind;
    size_t offset;

    TtlvParseError(ParseErrorKind kind, size_t offset, std::string message)
        : std::runtime_error(std::move(message)), kind(kind), offset(offset) {}
};

class TtlvAccessError : public std::runtime_error {
public:
    explicit TtlvAccessError(const std::string& message) : std::runtime_error(message) {}
};

struct TtlvItem {
    Tag tag = 0;
    ItemType type = ItemType::Structure;
    // Semantic value bytes (exactly `Length` on the wire; padding excluded).
    // Populated for scalar types; empty for Structure (use `children`).
    std::vector<uint8_t> value;
    // Child items for Structure.
    std::vector<TtlvItem> children;

    bool isStructure() const noexcept { return type == ItemType::Structure; }

    int32_t asInt32() const;
    int64_t asInt64() const;          // Integer (sign-extended) or LongInteger/DateTime
    uint32_t asUint32() const;        // Enumeration / Interval / Integer (raw u32)
    uint64_t asUint64() const;        // LongInteger / DateTime / Enumeration
    bool asBool() const;
    std::string asText() const;
    const std::vector<uint8_t>& asBytes() const;
    int64_t asDateTimeSeconds() const;
    uint32_t asIntervalSeconds() const;

    const TtlvItem* findChild(Tag child_tag) const;
    std::vector<const TtlvItem*> findChildren(Tag child_tag) const;
    bool hasChild(Tag child_tag) const;

    // Total on-wire size of this item including header and zero padding.
    size_t encodedSize() const;
};

struct TtlvParseOptions {
    // Maximum structure nesting depth. A root item counts as depth 1.
    uint32_t maxDepth = 64;
    // Maximum accepted semantic Length in bytes for a single item.
    size_t maxValueLength = 64ull * 1024ull * 1024ull;
    // Tags that are legally multi-valued as siblings. Any duplicate sibling
    // tag not listed here is rejected as DuplicateSingletonTag.
    std::vector<Tag> repeatableTags;
    // When false, duplicate detection is disabled (not recommended).
    bool enforceDuplicateSingleton = true;

    // Strict KMIP profile defaults: the repeatable collection tags used by
    // request/response batches and link attributes.
    static TtlvParseOptions kmipStrict();
};

// Decode one root TTLV item and require the entire buffer to be consumed.
// Throws TtlvParseError on any malformed/unsafe input.
TtlvItem decodeTtlv(const std::vector<uint8_t>& bytes,
                     const TtlvParseOptions& options = TtlvParseOptions::kmipStrict());
TtlvItem decodeTtlv(const uint8_t* data, size_t size,
                    const TtlvParseOptions& options = TtlvParseOptions::kmipStrict());

// Decode a bounded sequence of sibling items (the contents of a Structure).
// `baseDepth` is the depth assigned to the first item in the sequence.
std::vector<TtlvItem> decodeTtlvSequence(const uint8_t* data, size_t size,
                                        uint32_t baseDepth,
                                        const TtlvParseOptions& options);

// Encode an item (and its children) to the canonical padded big-endian form.
// Throws std::invalid_argument / TtlvParseError-derived errors on bad input.
std::vector<uint8_t> encodeTtlv(const TtlvItem& item);
std::vector<uint8_t> encodeTtlvSequence(const std::vector<TtlvItem>& items);

// ---- Big-endian primitive helpers -----------------------------------------
uint16_t readBe16(const uint8_t* p) noexcept;
uint32_t readBe32(const uint8_t* p) noexcept;
uint64_t readBe64(const uint8_t* p) noexcept;
void writeBe16(uint8_t* p, uint16_t v) noexcept;
void writeBe32(uint8_t* p, uint32_t v) noexcept;
void writeBe64(uint8_t* p, uint64_t v) noexcept;

// ---- Typed builders --------------------------------------------------------
TtlvItem makeStructure(Tag tag, std::vector<TtlvItem> children = {});
TtlvItem makeInteger(Tag tag, int32_t value);
TtlvItem makeLongInteger(Tag tag, int64_t value);
TtlvItem makeBigInteger(Tag tag, std::vector<uint8_t> bigEndianMagnitude);
TtlvItem makeEnumeration(Tag tag, uint32_t value);
TtlvItem makeBoolean(Tag tag, bool value);
TtlvItem makeText(Tag tag, std::string_view value);
TtlvItem makeByteString(Tag tag, std::vector<uint8_t> value);
TtlvItem makeDateTime(Tag tag, int64_t secondsSinceEpoch);
TtlvItem makeInterval(Tag tag, uint32_t seconds);

// Hex helpers (used by diagnostics / the CLI).
std::string toHex(const uint8_t* data, size_t size);
std::string toHex(const std::vector<uint8_t>& bytes);
std::vector<uint8_t> fromHex(std::string_view hex);

} // namespace kmip_guard
