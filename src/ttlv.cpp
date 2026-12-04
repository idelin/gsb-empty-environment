// SPDX-License-Identifier: MIT
#include "kmip_guard/ttlv.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <sstream>

namespace kmip_guard {

namespace {

constexpr size_t kHeaderSize = 8;
constexpr size_t kAlignment = 8;

size_t paddingFor(size_t semanticLength) noexcept {
    const size_t rem = semanticLength % kAlignment;
    return rem == 0 ? 0 : kAlignment - rem;
}

std::string toHexTag(Tag tag) {
    uint8_t buf[3] = {static_cast<uint8_t>((tag >> 16) & 0xFF),
                      static_cast<uint8_t>((tag >> 8) & 0xFF),
                      static_cast<uint8_t>(tag & 0xFF)};
    return toHex(buf, 3);
}

// Forward declaration: Structure parsing recurses into sequence decoding.
std::vector<TtlvItem> decodeSequence(const uint8_t* data, size_t size,
                                   uint32_t baseDepth,
                                   const TtlvParseOptions& options,
                                   size_t offsetBase);

[[noreturn]] void fail(ParseErrorKind kind, size_t offset, const std::string& message) {
    throw TtlvParseError(kind, offset, message);
}

// Strict UTF-8 validation (RFC 3629). Returns false on any malformed sequence.
bool isValidUtf8(const uint8_t* p, size_t n) noexcept {
    size_t i = 0;
    while (i < n) {
        const uint8_t b = p[i];
        size_t extra = 0;
        uint32_t codepoint = 0;
        if (b <= 0x7F) {
            ++i;
            continue;
        } else if ((b & 0xE0) == 0xC0) {
            extra = 1;
            codepoint = b & 0x1F;
        } else if ((b & 0xF0) == 0xE0) {
            extra = 2;
            codepoint = b & 0x0F;
        } else if ((b & 0xF8) == 0xF0) {
            extra = 3;
            codepoint = b & 0x07;
        } else {
            return false; // stray continuation / leading byte
        }
        if (i + extra >= n) return false;
        for (size_t k = 1; k <= extra; ++k) {
            const uint8_t c = p[i + k];
            if ((c & 0xC0) != 0x80) return false;
            codepoint = (codepoint << 6) | (c & 0x3F);
        }
        // Reject over-long encodings and surrogates / out of range.
        if ((extra == 1 && codepoint < 0x80) ||
            (extra == 2 && codepoint < 0x800) ||
            (extra == 3 && codepoint < 0x10000) ||
            codepoint > 0x10FFFF ||
            (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
            return false;
        }
        i += extra + 1;
    }
    return true;
}

bool isRepeatable(const TtlvParseOptions& options, Tag tag) {
    return std::find(options.repeatableTags.begin(), options.repeatableTags.end(), tag) !=
           options.repeatableTags.end();
}

struct ParsedItem {
    TtlvItem item;
    size_t wireSize = 0; // header + semantic value + zero padding
    size_t startOffset = 0;
};

// Parse one item whose header starts at `base + pos`; `bound` is the number of
// valid bytes from `data` (for a root) or from the structure payload start.
ParsedItem parseItem(const uint8_t* data, size_t bound, size_t pos,
                    uint32_t depth, const TtlvParseOptions& options) {
    if (pos + kHeaderSize > bound) {
        fail(ParseErrorKind::TruncatedHeader, pos,
             "TTLV header truncated: need 8 bytes at offset " + std::to_string(pos));
    }

    const uint8_t* header = data + pos;
    const Tag tag = (static_cast<Tag>(header[0]) << 16) |
                    (static_cast<Tag>(header[1]) << 8) |
                    static_cast<Tag>(header[2]);
    const uint8_t typeCode = header[3];
    const uint32_t length32 = readBe32(header + 4);
    const size_t length = static_cast<size_t>(length32);

    if (!isValidItemTypeCode(typeCode)) {
        fail(ParseErrorKind::InvalidItemType, pos + 3,
             "unknown TTLV item type 0x" + toHex(&typeCode, 1) +
             " at tag 0x" + toHexTag(tag) + " at offset " + std::to_string(pos));
    }

    if (depth > options.maxDepth) {
        fail(ParseErrorKind::NestingTooDeep, pos,
             "TTLV nesting depth " + std::to_string(depth) + " exceeds limit " +
             std::to_string(options.maxDepth));
    }

    if (length > options.maxValueLength) {
        fail(ParseErrorKind::LengthLimitExceeded, pos + 4,
             "TTLV Length " + std::to_string(length) + " exceeds max " +
             std::to_string(options.maxValueLength));
    }

    const size_t pad = paddingFor(length);
    const size_t valueWire = length + pad;
    const size_t wireSize = kHeaderSize + valueWire;
    // Overflow-safe bounds check (length is u32, pad <= 7).
    if (wireSize < kHeaderSize || pos + wireSize > bound) {
        fail(ParseErrorKind::TruncatedValue, pos,
             "TTLV value/padding truncated at offset " + std::to_string(pos) +
             " (tag 0x" + toHexTag(tag) + ", length " + std::to_string(length) + ")");
    }

    const uint8_t* valuePtr = header + kHeaderSize;

    // Type-specific semantic length / value validation.
    switch (static_cast<ItemType>(typeCode)) {
        case ItemType::Integer:
            if (length != 4) {
                fail(ParseErrorKind::IllegalScalarLength, pos + 7,
                     "Integer requires Length=4, got " + std::to_string(length) +
                     " for tag 0x" + toHexTag(tag));
            }
            break;
        case ItemType::LongInteger:
        case ItemType::DateTime:
            if (length != 8) {
                fail(ParseErrorKind::IllegalScalarLength, pos + 7,
                     std::string(itemTypeNameCode(typeCode)) + " requires Length=8, got " +
                     std::to_string(length) + " for tag 0x" + toHexTag(tag));
            }
            break;
        case ItemType::Enumeration:
        case ItemType::Interval:
            if (length != 4) {
                fail(ParseErrorKind::IllegalScalarLength, pos + 7,
                     std::string(itemTypeNameCode(typeCode)) + " requires Length=4, got " +
                     std::to_string(length) + " for tag 0x" + toHexTag(tag));
            }
            break;
        case ItemType::Boolean:
            if (length != 1) {
                fail(ParseErrorKind::IllegalScalarLength, pos + 7,
                     "Boolean requires Length=1, got " + std::to_string(length) +
                     " for tag 0x" + toHexTag(tag));
            }
            if (valuePtr[0] != 0x00 && valuePtr[0] != 0x01) {
                fail(ParseErrorKind::InvalidScalarValue, pos + kHeaderSize,
                     "Boolean value must be 0x00 or 0x01, got 0x" +
                     toHex(valuePtr, 1) + " for tag 0x" + toHexTag(tag));
            }
            break;
        case ItemType::TextString:
            if (!isValidUtf8(valuePtr, length)) {
                fail(ParseErrorKind::InvalidTextEncoding, pos + kHeaderSize,
                     "TextString is not valid UTF-8 for tag 0x" + toHexTag(tag));
            }
            break;
        case ItemType::BigInteger:
        case ItemType::ByteString:
        case ItemType::Structure:
            break;
    }

    // Padding must be all zero.
    for (size_t i = 0; i < pad; ++i) {
        if (valuePtr[length + i] != 0x00) {
            fail(ParseErrorKind::NonZeroPadding, pos + kHeaderSize + length + i,
                 "non-zero TTLV padding byte 0x" + toHex(valuePtr + length + i, 1) +
                 " at offset " + std::to_string(pos + kHeaderSize + length + i) +
                 " for tag 0x" + toHexTag(tag));
        }
    }

    ParsedItem parsed;
    parsed.startOffset = pos;
    parsed.wireSize = wireSize;
    parsed.item.tag = tag;
    parsed.item.type = static_cast<ItemType>(typeCode);

    if (typeCode == kmip_tag::kTypeStructure) {
        parsed.item.children = decodeSequence(valuePtr, length, depth + 1, options,
                                             /*offsetBase=*/pos + kHeaderSize);
    } else {
        parsed.item.value.assign(valuePtr, valuePtr + length);
    }
    return parsed;
}

// Decode items consecutively within a payload region of `size` bytes starting
// at `data`. `offsetBase` is the absolute offset of `data` in the root buffer
// (used for error reporting).
std::vector<TtlvItem> decodeSequence(const uint8_t* data, size_t size,
                                   uint32_t baseDepth,
                                   const TtlvParseOptions& options,
                                   size_t offsetBase) {
    std::vector<TtlvItem> items;
    size_t pos = 0;
    std::vector<Tag> seenSingletonTags;

    while (pos < size) {
        ParsedItem parsed = parseItem(data, size, pos, baseDepth, options);

        if (options.enforceDuplicateSingleton && !isRepeatable(options, parsed.item.tag)) {
            for (Tag seen : seenSingletonTags) {
                if (seen == parsed.item.tag) {
                    fail(ParseErrorKind::DuplicateSingletonTag, offsetBase + parsed.startOffset,
                         "duplicate single-value Tag 0x" + toHexTag(parsed.item.tag) +
                         " as sibling at offset " +
                         std::to_string(offsetBase + parsed.startOffset));
                }
            }
            seenSingletonTags.push_back(parsed.item.tag);
        }

        items.push_back(std::move(parsed.item));
        pos += parsed.wireSize;
    }
    return items;
}

} // namespace

bool isValidItemTypeCode(uint8_t code) noexcept {
    return code >= kmip_tag::kTypeStructure && code <= kmip_tag::kTypeInterval;
}

const char* itemTypeName(ItemType type) noexcept {
    return itemTypeNameCode(static_cast<uint8_t>(type));
}

const char* itemTypeNameCode(uint8_t code) noexcept {
    switch (code) {
        case kmip_tag::kTypeStructure:   return "Structure";
        case kmip_tag::kTypeInteger:       return "Integer";
        case kmip_tag::kTypeLongInteger:  return "LongInteger";
        case kmip_tag::kTypeBigInteger:   return "BigInteger";
        case kmip_tag::kTypeEnumeration:  return "Enumeration";
        case kmip_tag::kTypeBoolean:       return "Boolean";
        case kmip_tag::kTypeTextString:   return "TextString";
        case kmip_tag::kTypeByteString:    return "ByteString";
        case kmip_tag::kTypeDateTime:      return "DateTime";
        case kmip_tag::kTypeInterval:      return "Interval";
        default:                           return "Unknown";
    }
}

const char* parseErrorKindName(ParseErrorKind kind) noexcept {
    switch (kind) {
        case ParseErrorKind::TruncatedHeader:        return "TruncatedHeader";
        case ParseErrorKind::TruncatedValue:         return "TruncatedValue";
        case ParseErrorKind::InvalidItemType:       return "InvalidItemType";
        case ParseErrorKind::IllegalScalarLength:   return "IllegalScalarLength";
        case ParseErrorKind::InvalidScalarValue:    return "InvalidScalarValue";
        case ParseErrorKind::InvalidTextEncoding:   return "InvalidTextEncoding";
        case ParseErrorKind::NonZeroPadding:        return "NonZeroPadding";
        case ParseErrorKind::NestingTooDeep:        return "NestingTooDeep";
        case ParseErrorKind::DuplicateSingletonTag:return "DuplicateSingletonTag";
        case ParseErrorKind::TrailingBytes:         return "TrailingBytes";
        case ParseErrorKind::LengthLimitExceeded:   return "LengthLimitExceeded";
        case ParseErrorKind::TagOverflow:           return "TagOverflow";
        case ParseErrorKind::LengthOverflow:        return "LengthOverflow";
    }
    return "Unknown";
}

TtlvParseOptions TtlvParseOptions::kmipStrict() {
    TtlvParseOptions options;
    options.maxDepth = 64;
    options.repeatableTags = {
        kmip_tag::kBatchItem,
        kmip_tag::kBatchResult,
        kmip_tag::kLink,
    };
    return options;
}

uint16_t readBe16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t readBe32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

uint64_t readBe64(const uint8_t* p) noexcept {
    return (static_cast<uint64_t>(readBe32(p)) << 32) | static_cast<uint64_t>(readBe32(p + 4));
}

void writeBe16(uint8_t* p, uint16_t v) noexcept {
    p[0] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[1] = static_cast<uint8_t>(v & 0xFF);
}

void writeBe32(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[3] = static_cast<uint8_t>(v & 0xFF);
}

void writeBe64(uint8_t* p, uint64_t v) noexcept {
    writeBe32(p, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFu));
    writeBe32(p + 4, static_cast<uint32_t>(v & 0xFFFFFFFFu));
}

std::string toHex(const uint8_t* data, size_t size) {
    static const char* digits = "0123456789ABCDEF";
    std::string out;
    out.reserve(size * 2);
    for (size_t i = 0; i < size; ++i) {
        out.push_back(digits[(data[i] >> 4) & 0x0F]);
        out.push_back(digits[data[i] & 0x0F]);
    }
    return out;
}

std::string toHex(const std::vector<uint8_t>& bytes) {
    return toHex(bytes.data(), bytes.size());
}

std::vector<uint8_t> fromHex(std::string_view hex) {
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string clean;
    clean.reserve(hex.size());
    for (char c : hex) {
        if (c == ' ' || c == ':' || c == '\n' || c == '\r' || c == '\t') continue;
        clean.push_back(c);
    }
    if (clean.size() % 2 != 0) throw std::invalid_argument("fromHex: odd number of hex digits");
    std::vector<uint8_t> out;
    out.resize(clean.size() / 2);
    for (size_t i = 0; i < out.size(); ++i) {
        int hi = nibble(clean[2 * i]);
        int lo = nibble(clean[2 * i + 1]);
        if (hi < 0 || lo < 0) throw std::invalid_argument("fromHex: non-hex character");
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return out;
}

TtlvItem decodeTtlv(const std::vector<uint8_t>& bytes, const TtlvParseOptions& options) {
    return decodeTtlv(bytes.data(), bytes.size(), options);
}

TtlvItem decodeTtlv(const uint8_t* data, size_t size, const TtlvParseOptions& options) {
    if (data == nullptr && size != 0) {
        throw TtlvParseError(ParseErrorKind::TruncatedHeader, 0, "null buffer with non-zero size");
    }
    ParsedItem root = parseItem(data != nullptr ? data : nullptr, size, 0, 1, options);
    if (root.wireSize < size) {
        fail(ParseErrorKind::TrailingBytes, root.wireSize,
             std::to_string(size - root.wireSize) + " trailing byte(s) after root TTLV item at offset " +
             std::to_string(root.wireSize));
    }
    return std::move(root.item);
}

std::vector<TtlvItem> decodeTtlvSequence(const uint8_t* data, size_t size,
                                       uint32_t baseDepth,
                                       const TtlvParseOptions& options) {
    return decodeSequence(data, size, baseDepth, options, 0);
}

// ---- Encoder ---------------------------------------------------------------

namespace {

void encodeItemInto(const TtlvItem& item, std::vector<uint8_t>& out) {
    if (item.tag > 0xFFFFFFu) {
        throw TtlvParseError(ParseErrorKind::TagOverflow, out.size(),
                             "TTLV tag 0x" + std::to_string(item.tag) + " does not fit in 3 bytes");
    }

    std::vector<uint8_t> payload;
    uint8_t typeCode = itemTypeCode(item.type);

    if (item.type == ItemType::Structure) {
        payload = encodeTtlvSequence(item.children);
    } else {
        payload = item.value;
        // Encode-side length sanity for fixed-width types so callers cannot
        // emit a structurally invalid stream through the builder API.
        switch (item.type) {
            case ItemType::Integer:
            case ItemType::Enumeration:
            case ItemType::Interval:
                if (payload.size() != 4)
                    throw std::invalid_argument("fixed-width TTLV item requires 4 value bytes");
                break;
            case ItemType::LongInteger:
            case ItemType::DateTime:
                if (payload.size() != 8)
                    throw std::invalid_argument("fixed-width TTLV item requires 8 value bytes");
                break;
            case ItemType::Boolean:
                if (payload.size() != 1 || (payload[0] != 0x00 && payload[0] != 0x01))
                    throw std::invalid_argument("Boolean TTLV item requires one byte 0x00/0x01");
                break;
            default:
                break;
        }
    }

    if (payload.size() > 0xFFFFFFFFu) {
        throw TtlvParseError(ParseErrorKind::LengthOverflow, out.size(),
                             "TTLV Length exceeds uint32 range");
    }
    const uint32_t length = static_cast<uint32_t>(payload.size());
    const size_t pad = paddingFor(payload.size());

    const size_t start = out.size();
    out.resize(start + kHeaderSize);
    uint8_t* header = out.data() + start;
    header[0] = static_cast<uint8_t>((item.tag >> 16) & 0xFF);
    header[1] = static_cast<uint8_t>((item.tag >> 8) & 0xFF);
    header[2] = static_cast<uint8_t>(item.tag & 0xFF);
    header[3] = typeCode;
    writeBe32(header + 4, length);

    out.insert(out.end(), payload.begin(), payload.end());
    out.insert(out.end(), pad, 0x00);
}

} // namespace

std::vector<uint8_t> encodeTtlv(const TtlvItem& item) {
    std::vector<uint8_t> out;
    out.reserve(item.encodedSize());
    encodeItemInto(item, out);
    return out;
}

std::vector<uint8_t> encodeTtlvSequence(const std::vector<TtlvItem>& items) {
    std::vector<uint8_t> out;
    for (const TtlvItem& item : items) encodeItemInto(item, out);
    return out;
}

size_t TtlvItem::encodedSize() const {
    size_t semantic = 0;
    if (type == ItemType::Structure) {
        for (const TtlvItem& child : children) semantic += child.encodedSize();
    } else {
        semantic = value.size();
    }
    return kHeaderSize + semantic + paddingFor(semantic);
}

// ---- Scalar accessors ------------------------------------------------------

int32_t TtlvItem::asInt32() const {
    if (type != ItemType::Integer || value.size() != 4) {
        throw TtlvAccessError("asInt32 requires an Integer(0x02) item with Length=4");
    }
    const uint32_t u = readBe32(value.data());
    return static_cast<int32_t>(u);
}

int64_t TtlvItem::asInt64() const {
    if (type == ItemType::Integer && value.size() == 4) {
        return static_cast<int64_t>(static_cast<int32_t>(readBe32(value.data())));
    }
    if ((type == ItemType::LongInteger || type == ItemType::DateTime) && value.size() == 8) {
        return static_cast<int64_t>(readBe64(value.data()));
    }
    throw TtlvAccessError("asInt64 requires Integer/LongInteger/DateTime with matching length");
}

uint32_t TtlvItem::asUint32() const {
    if ((type == ItemType::Enumeration || type == ItemType::Interval || type == ItemType::Integer) &&
        value.size() == 4) {
        return readBe32(value.data());
    }
    throw TtlvAccessError("asUint32 requires Enumeration/Interval/Integer with Length=4");
}

uint64_t TtlvItem::asUint64() const {
    if ((type == ItemType::LongInteger || type == ItemType::DateTime) && value.size() == 8) {
        return readBe64(value.data());
    }
    if ((type == ItemType::Enumeration || type == ItemType::Interval || type == ItemType::Integer) &&
        value.size() == 4) {
        return static_cast<uint64_t>(readBe32(value.data()));
    }
    throw TtlvAccessError("asUint64 requires a fixed-width numeric item");
}

bool TtlvItem::asBool() const {
    if (type != ItemType::Boolean || value.size() != 1) {
        throw TtlvAccessError("asBool requires a Boolean(0x06) item with Length=1");
    }
    return value[0] == 0x01;
}

std::string TtlvItem::asText() const {
    if (type != ItemType::TextString) {
        throw TtlvAccessError("asText requires a TextString(0x07) item");
    }
    return std::string(reinterpret_cast<const char*>(value.data()), value.size());
}

const std::vector<uint8_t>& TtlvItem::asBytes() const {
    if (type != ItemType::ByteString) {
        throw TtlvAccessError("asBytes requires a ByteString(0x08) item");
    }
    return value;
}

int64_t TtlvItem::asDateTimeSeconds() const {
    if (type != ItemType::DateTime || value.size() != 8) {
        throw TtlvAccessError("asDateTimeSeconds requires a DateTime(0x09) item with Length=8");
    }
    return static_cast<int64_t>(readBe64(value.data()));
}

uint32_t TtlvItem::asIntervalSeconds() const {
    if (type != ItemType::Interval || value.size() != 4) {
        throw TtlvAccessError("asIntervalSeconds requires an Interval(0x0A) item with Length=4");
    }
    return readBe32(value.data());
}

const TtlvItem* TtlvItem::findChild(Tag child_tag) const {
    for (const TtlvItem& child : children) {
        if (child.tag == child_tag) return &child;
    }
    return nullptr;
}

std::vector<const TtlvItem*> TtlvItem::findChildren(Tag child_tag) const {
    std::vector<const TtlvItem*> result;
    for (const TtlvItem& child : children) {
        if (child.tag == child_tag) result.push_back(&child);
    }
    return result;
}

bool TtlvItem::hasChild(Tag child_tag) const { return findChild(child_tag) != nullptr; }

// ---- Builders --------------------------------------------------------------

TtlvItem makeStructure(Tag tag, std::vector<TtlvItem> children) {
    TtlvItem item;
    item.tag = tag;
    item.type = ItemType::Structure;
    item.children = std::move(children);
    return item;
}

TtlvItem makeInteger(Tag tag, int32_t value) {
    TtlvItem item;
    item.tag = tag;
    item.type = ItemType::Integer;
    item.value.resize(4);
    writeBe32(item.value.data(), static_cast<uint32_t>(value));
    return item;
}

TtlvItem makeLongInteger(Tag tag, int64_t value) {
    TtlvItem item;
    item.tag = tag;
    item.type = ItemType::LongInteger;
    item.value.resize(8);
    writeBe64(item.value.data(), static_cast<uint64_t>(value));
    return item;
}

TtlvItem makeBigInteger(Tag tag, std::vector<uint8_t> bigEndianMagnitude) {
    TtlvItem item;
    item.tag = tag;
    item.type = ItemType::BigInteger;
    item.value = std::move(bigEndianMagnitude);
    return item;
}

TtlvItem makeEnumeration(Tag tag, uint32_t value) {
    TtlvItem item;
    item.tag = tag;
    item.type = ItemType::Enumeration;
    item.value.resize(4);
    writeBe32(item.value.data(), value);
    return item;
}

TtlvItem makeBoolean(Tag tag, bool value) {
    TtlvItem item;
    item.tag = tag;
    item.type = ItemType::Boolean;
    item.value.push_back(value ? 0x01 : 0x00);
    return item;
}

TtlvItem makeText(Tag tag, std::string_view value) {
    TtlvItem item;
    item.tag = tag;
    item.type = ItemType::TextString;
    item.value.assign(reinterpret_cast<const uint8_t*>(value.data()),
                      reinterpret_cast<const uint8_t*>(value.data()) + value.size());
    return item;
}

TtlvItem makeByteString(Tag tag, std::vector<uint8_t> value) {
    TtlvItem item;
    item.tag = tag;
    item.type = ItemType::ByteString;
    item.value = std::move(value);
    return item;
}

TtlvItem makeDateTime(Tag tag, int64_t secondsSinceEpoch) {
    TtlvItem item;
    item.tag = tag;
    item.type = ItemType::DateTime;
    item.value.resize(8);
    writeBe64(item.value.data(), static_cast<uint64_t>(secondsSinceEpoch));
    return item;
}

TtlvItem makeInterval(Tag tag, uint32_t seconds) {
    TtlvItem item;
    item.tag = tag;
    item.type = ItemType::Interval;
    item.value.resize(4);
    writeBe32(item.value.data(), seconds);
    return item;
}

} // namespace kmip_guard
