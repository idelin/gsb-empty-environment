#include "krb_fast/der.hpp"

#include <algorithm>
#include <cstring>

namespace krb_fast {

namespace {

[[noreturn]] void fail(DerErrorCode code, const std::string& message) {
    throw DerError(code, message);
}

DerTag parseTagByte(ByteSpan buffer, std::size_t& consumed) {
    if (buffer.size() == 0) fail(DerErrorCode::Truncated, "missing tag byte");
    std::uint8_t first = buffer[0];
    consumed = 1;
    DerTag tag;
    tag.byte = first;
    tag.tag_class = static_cast<TagClass>((first >> 6) & 0x03);
    tag.constructed = (first & 0x20) != 0;
    std::uint32_t number = first & 0x1F;

    if (number == 0x1F) {
        // High-tag-number form (base-128).
        std::uint32_t value = 0;
        bool first_byte = true;
        for (;;) {
            if (consumed >= buffer.size()) fail(DerErrorCode::Truncated, "truncated high tag number");
            std::uint8_t b = buffer[consumed++];
            if (first_byte && (b & 0x7F) == 0) {
                fail(DerErrorCode::BadTag, "non-minimal high tag number (leading zero)");
            }
            first_byte = false;
            value = (value << 7) | static_cast<std::uint32_t>(b & 0x7F);
            if ((b & 0x80) == 0) break;
            if (value > 0x00FFFFFFu) fail(DerErrorCode::BadTag, "tag number too large");
        }
        tag.number = value;
    } else {
        tag.number = number;
    }
    return tag;
}

std::size_t parseLength(ByteSpan buffer, std::size_t tag_consumed, std::size_t& header_size) {
    if (tag_consumed >= buffer.size()) fail(DerErrorCode::Truncated, "missing length byte");
    std::uint8_t first = buffer[tag_consumed];
    if (first < 0x80) {
        header_size = tag_consumed + 1;
        return first;
    }
    if (first == 0x80) {
        fail(DerErrorCode::IndefiniteLength, "indefinite length is not permitted in DER");
    }
    std::size_t octet_count = static_cast<std::size_t>(first & 0x7F);
    if (octet_count == 0) fail(DerErrorCode::IndefiniteLength, "invalid length octet 0x80");
    if (octet_count > 4) fail(DerErrorCode::LengthOverflow, "length field too long");
    if (tag_consumed + 1 + octet_count > buffer.size()) {
        fail(DerErrorCode::Truncated, "truncated length field");
    }

    std::size_t length = 0;
    for (std::size_t i = 0; i < octet_count; ++i) {
        std::uint8_t b = buffer[tag_consumed + 1 + i];
        length = (length << 8) | b;
    }

    // Minimal-length enforcement.
    if (octet_count == 1 && length < 0x80) {
        fail(DerErrorCode::NonMinimalLength, "length could use short form");
    }
    if (octet_count > 1) {
        std::size_t minimal_octets = 1;
        std::size_t probe = length;
        while (probe >>= 8) ++minimal_octets;
        if (minimal_octets < octet_count) {
            fail(DerErrorCode::NonMinimalLength, "length encoded with redundant leading octets");
        }
    }
    header_size = tag_consumed + 1 + octet_count;
    return length;
}

Bytes encodeLength(std::size_t length) {
    if (length < 0x80) return Bytes{static_cast<std::uint8_t>(length)};
    std::uint8_t tmp[8];
    std::size_t count = 0;
    std::size_t probe = length;
    while (probe > 0) {
        tmp[count++] = static_cast<std::uint8_t>(probe & 0xFF);
        probe >>= 8;
    }
    Bytes out;
    out.push_back(static_cast<std::uint8_t>(0x80 | count));
    for (std::size_t i = count; i > 0; --i) out.push_back(tmp[i - 1]);
    return out;
}

Bytes encodeTagLength(std::uint8_t identifier, ByteSpan content) {
    Bytes out;
    out.push_back(identifier);
    Bytes length = encodeLength(content.size());
    out.insert(out.end(), length.begin(), length.end());
    out.insert(out.end(), content.data(), content.data() + content.size());
    return out;
}

}  // namespace

DerTlv DerReader::readTlv() {
    if (position_ >= buffer_.size()) fail(DerErrorCode::Truncated, "no TLV remaining");
    ByteSpan rest = buffer_.subspan(position_);
    std::size_t tag_consumed = 0;
    DerTag tag = parseTagByte(rest, tag_consumed);
    std::size_t header_size = 0;
    std::size_t content_length = parseLength(rest, tag_consumed, header_size);
    if (position_ + header_size + content_length > buffer_.size()) {
        fail(DerErrorCode::Truncated, "TLV content exceeds buffer");
    }

    DerTlv tlv;
    tlv.tag = tag;
    tlv.content = buffer_.subspan(position_ + header_size, content_length);
    tlv.full = buffer_.subspan(position_, header_size + content_length);
    position_ += header_size + content_length;
    return tlv;
}

DerTlv DerReader::readPrimitiveUniversal(std::uint32_t universal_number) {
    DerTlv tlv = readTlv();
    if (tlv.tag.tag_class != TagClass::Universal || tlv.tag.number != universal_number) {
        fail(DerErrorCode::UnexpectedTag, "expected universal tag " + std::to_string(universal_number));
    }
    if (tlv.tag.constructed) {
        fail(DerErrorCode::ConstructedPrimitive,
             "primitive universal type " + std::to_string(universal_number) +
                 " must not be constructed in DER");
    }
    return tlv;
}

DerTlv parseStrictTop(ByteSpan input) {
    if (input.empty()) fail(DerErrorCode::EmptyInput, "empty DER input");
    DerReader reader(input);
    DerTlv tlv = reader.readTlv();
    if (!reader.eof()) {
        fail(DerErrorCode::TrailingBytes,
             "trailing dirty bytes after top-level DER value (" +
                 std::to_string(reader.remaining().size()) + " bytes)");
    }
    return tlv;
}

std::int64_t decodeInteger(ByteSpan content) {
    if (content.empty()) fail(DerErrorCode::BadInteger, "INTEGER has empty content");
    // Minimal two's-complement check.
    if (content.size() > 1) {
        if (content[0] == 0x00 && (content[1] & 0x80) == 0) {
            fail(DerErrorCode::NonMinimalInteger, "INTEGER has redundant leading 0x00");
        }
        if (content[0] == 0xFF && (content[1] & 0x80) != 0) {
            fail(DerErrorCode::NonMinimalInteger, "INTEGER has redundant leading 0xFF");
        }
    }
    std::uint64_t magnitude = 0;
    for (std::size_t i = 0; i < content.size() && i < 8; ++i) {
        magnitude = (magnitude << 8) | content[i];
    }
    bool negative = (content[0] & 0x80) != 0;
    if (content.size() > 8) {
        // Our protocol integers fit in 32 bits; reject larger rather than truncate.
        fail(DerErrorCode::BadInteger, "INTEGER exceeds supported range");
    }
    if (!negative) {
        if (magnitude > 0x7FFFFFFFFFFFFFFFull) fail(DerErrorCode::BadInteger, "INTEGER out of range");
        return static_cast<std::int64_t>(magnitude);
    }
    // Two's complement sign extension.
    std::uint64_t value = magnitude;
    int leading = 8 - static_cast<int>(content.size());
    for (int i = 0; i < leading; ++i) value |= 0xFF00000000000000ULL >> (i * 8);
    return static_cast<std::int64_t>(static_cast<std::int64_t>(value));
}

std::uint32_t decodeUInt32(ByteSpan content) {
    std::int64_t value = decodeInteger(content);
    if (value < 0 || value > 0xFFFFFFFFLL) {
        fail(DerErrorCode::BadInteger, "UInt32 value out of range");
    }
    return static_cast<std::uint32_t>(value);
}

std::int64_t readIntegerTlv(const DerTlv& tlv) {
    if (tlv.tag.tag_class != TagClass::Universal || tlv.tag.number != 2) {
        fail(DerErrorCode::UnexpectedTag, "expected INTEGER");
    }
    if (tlv.tag.constructed) {
        fail(DerErrorCode::ConstructedPrimitive, "INTEGER must be primitive");
    }
    return decodeInteger(tlv.content);
}

std::uint32_t readUInt32Tlv(const DerTlv& tlv) {
    if (tlv.tag.tag_class != TagClass::Universal || tlv.tag.number != 2) {
        fail(DerErrorCode::UnexpectedTag, "expected INTEGER");
    }
    if (tlv.tag.constructed) {
        fail(DerErrorCode::ConstructedPrimitive, "INTEGER must be primitive");
    }
    return decodeUInt32(tlv.content);
}

Bytes readOctetStringTlv(const DerTlv& tlv) {
    if (tlv.tag.tag_class != TagClass::Universal || tlv.tag.number != 4) {
        fail(DerErrorCode::UnexpectedTag, "expected OCTET STRING");
    }
    if (tlv.tag.constructed) {
        fail(DerErrorCode::ConstructedPrimitive, "OCTET STRING must be primitive in DER");
    }
    return toBytes(tlv.content);
}

Bytes readGeneralStringTlv(const DerTlv& tlv) {
    if (tlv.tag.tag_class != TagClass::Universal || tlv.tag.number != 27) {
        fail(DerErrorCode::UnexpectedTag, "expected GeneralString");
    }
    if (tlv.tag.constructed) {
        fail(DerErrorCode::ConstructedPrimitive, "GeneralString must be primitive in DER");
    }
    return toBytes(tlv.content);
}

Bytes readBitStringTlv(const DerTlv& tlv) {
    if (tlv.tag.tag_class != TagClass::Universal || tlv.tag.number != 3) {
        fail(DerErrorCode::UnexpectedTag, "expected BIT STRING");
    }
    if (tlv.tag.constructed) {
        fail(DerErrorCode::ConstructedPrimitive, "BIT STRING must be primitive in DER");
    }
    if (tlv.content.size() < 1) fail(DerErrorCode::BadInteger, "BIT STRING content empty");
    std::uint8_t unused = tlv.content[0];
    if (unused > 7) fail(DerErrorCode::BadInteger, "invalid BIT STRING unused-bits count");
    Bytes bits = toBytes(tlv.content.subspan(1));
    if (unused != 0) {
        // DER requires the unused trailing bits to be zero; mask them out anyway.
        if (!bits.empty()) bits.back() = static_cast<std::uint8_t>(bits.back() & (0xFF << unused));
    }
    return bits;
}

DerTlv readExplicitInner(ByteSpan explicit_field_content) {
    DerReader inner(explicit_field_content);
    DerTlv inner_tlv = inner.readTlv();
    if (!inner.eof()) {
        fail(DerErrorCode::TrailingBytes, "trailing bytes inside explicit context wrapper");
    }
    return inner_tlv;
}

std::int64_t readExplicitInteger(const DerTlv& explicit_field) {
    if (!explicit_field.tag.isContext(explicit_field.tag.number) || !explicit_field.tag.constructed) {
        fail(DerErrorCode::UnexpectedTag, "expected constructed explicit context INTEGER field");
    }
    return readIntegerTlv(readExplicitInner(explicit_field.content));
}

std::uint32_t readExplicitUInt32(const DerTlv& explicit_field) {
    if (!explicit_field.tag.constructed) {
        fail(DerErrorCode::UnexpectedTag, "expected constructed explicit context UInt32 field");
    }
    return readUInt32Tlv(readExplicitInner(explicit_field.content));
}

Bytes readExplicitOctetString(const DerTlv& explicit_field) {
    return readOctetStringTlv(readExplicitInner(explicit_field.content));
}

Bytes readExplicitGeneralString(const DerTlv& explicit_field) {
    return readGeneralStringTlv(readExplicitInner(explicit_field.content));
}

Bytes encodeTlv(std::uint8_t identifier, ByteSpan content) {
    return encodeTagLength(identifier, content);
}

Bytes encodeInteger(std::int64_t value) {
    Bytes content;
    if (value >= 0) {
        std::uint64_t v = static_cast<std::uint64_t>(value);
        std::uint8_t raw[8];
        int count = 0;
        if (v == 0) raw[count++] = 0;
        while (v > 0) {
            raw[count++] = static_cast<std::uint8_t>(v & 0xFF);
            v >>= 8;
        }
        for (int i = count - 1; i >= 0; --i) content.push_back(raw[i]);
        if (content[0] & 0x80) content.insert(content.begin(), 0x00);
    } else {
        // Two's complement minimal encoding for negative values.
        std::uint64_t v = static_cast<std::uint64_t>(value);
        std::uint8_t raw[8];
        for (int i = 0; i < 8; ++i) raw[i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF);
        int top = 7;
        while (top > 0 && raw[top] == 0xFF && (raw[top - 1] & 0x80)) --top;
        for (int i = top; i >= 0; --i) content.push_back(raw[i]);
        if ((content[0] & 0x80) == 0) content.insert(content.begin(), 0xFF);
    }
    return encodeTlv(0x02, ByteSpan(content));
}

Bytes encodeUInt32(std::uint32_t value) {
    return encodeInteger(static_cast<std::int64_t>(value));
}

Bytes encodeOctetString(ByteSpan value) {
    return encodeTlv(0x04, value);
}

Bytes encodeGeneralString(ByteSpan value) {
    return encodeTlv(0x1B, value);
}

Bytes encodeBitString(ByteSpan flag_bytes) {
    Bytes content;
    content.push_back(0x00);  // zero unused bits
    content.insert(content.end(), flag_bytes.data(), flag_bytes.data() + flag_bytes.size());
    return encodeTlv(0x03, ByteSpan(content));
}

Bytes encodeSequence(const std::vector<Bytes>& children) {
    Bytes body;
    for (const Bytes& child : children) body.insert(body.end(), child.begin(), child.end());
    return encodeTlv(0x30, ByteSpan(body));
}

Bytes encodeSequence(std::initializer_list<Bytes> children) {
    return encodeSequence(std::vector<Bytes>(children));
}

Bytes encodeSet(const std::vector<Bytes>& children) {
    Bytes body;
    for (const Bytes& child : children) body.insert(body.end(), child.begin(), child.end());
    return encodeTlv(0x31, ByteSpan(body));
}

Bytes encodeExplicitContext(std::uint32_t context_number, const Bytes& inner_tlv) {
    if (context_number > 30) {
        // Multi-byte context tag (not needed by Kerberos structures here).
        Bytes identifier;
        identifier.push_back(0xA0 | 0x1F);
        std::uint32_t n = context_number;
        std::uint8_t stack[5];
        int count = 0;
        stack[count++] = static_cast<std::uint8_t>(n & 0x7F);
        n >>= 7;
        while (n > 0) stack[count++] = static_cast<std::uint8_t>((n & 0x7F) | 0x80), n >>= 7;
        for (int i = count - 1; i >= 0; --i) identifier.push_back(stack[i]);
        Bytes out = identifier;
        Bytes length = encodeLength(inner_tlv.size());
        out.insert(out.end(), length.begin(), length.end());
        out.insert(out.end(), inner_tlv.begin(), inner_tlv.end());
        return out;
    }
    return encodeTlv(static_cast<std::uint8_t>(0xA0 | context_number), ByteSpan(inner_tlv));
}

Bytes encodeContextPrimitive(std::uint32_t context_number, ByteSpan content) {
    return encodeTlv(static_cast<std::uint8_t>(0x80 | context_number), content);
}

Bytes encodeApplication(std::uint32_t application_number, const Bytes& inner_tlv) {
    return encodeTlv(static_cast<std::uint8_t>(0x40 | 0x20 | application_number),
                     ByteSpan(inner_tlv));
}

Bytes encodeExplicitInteger(std::uint32_t context_number, std::int64_t value) {
    return encodeExplicitContext(context_number, encodeInteger(value));
}

Bytes encodeExplicitUInt32(std::uint32_t context_number, std::uint32_t value) {
    return encodeExplicitContext(context_number, encodeUInt32(value));
}

Bytes encodeExplicitOctetString(std::uint32_t context_number, ByteSpan value) {
    return encodeExplicitContext(context_number, encodeOctetString(value));
}

Bytes encodeExplicitGeneralString(std::uint32_t context_number, ByteSpan value) {
    return encodeExplicitContext(context_number, encodeGeneralString(value));
}

}  // namespace krb_fast
