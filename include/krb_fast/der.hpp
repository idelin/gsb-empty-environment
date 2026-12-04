#pragma once

#include "krb_fast/bytes.hpp"

#include <cstdint>
#include <stdexcept>
#include <string>

namespace krb_fast {

// Machine-readable DER failure reasons. The verification layer maps these
// onto its own failure codes; unit tests assert on the specific reason.
enum class DerErrorCode {
    Truncated,               // TLV header or content runs past the buffer
    BadTag,                  // invalid / non-minimal high-tag-number form
    IndefiniteLength,        // BER indefinite length (forbidden by DER)
    NonMinimalLength,        // length could be encoded in fewer octets
    LengthOverflow,         // length octets > 4 or value exceeds buffer
    TrailingBytes,           // bytes remain after a top-level / nested value
    ConstructedPrimitive,   // primitive universal type encoded constructed
    UnexpectedTag,           // tag/class/number mismatch for expected field
    NonMinimalInteger,       // INTEGER content has redundant sign octets
    BadInteger,              // INTEGER content empty or out of supported range
    EmptyInput,
};

class DerError : public std::runtime_error {
public:
    DerError(DerErrorCode code, std::string message)
        : std::runtime_error(std::move(message)), code_(code) {}
    DerErrorCode code() const noexcept { return code_; }

private:
    DerErrorCode code_;
};

enum class TagClass : std::uint8_t {
    Universal = 0,
    Application = 1,
    ContextSpecific = 2,
    Private = 3,
};

struct DerTag {
    std::uint8_t byte = 0;
    TagClass tag_class = TagClass::Universal;
    bool constructed = false;
    std::uint32_t number = 0;

    bool isUniversal(std::uint32_t universal_number) const {
        return tag_class == TagClass::Universal && number == universal_number;
    }
    bool isContext(std::uint32_t context_number) const {
        return tag_class == TagClass::ContextSpecific && number == context_number;
    }
    bool isApplication(std::uint32_t application_number) const {
        return tag_class == TagClass::Application && number == application_number;
    }
};

struct DerTlv {
    DerTag tag;
    ByteSpan content;  // content octets of this TLV
    ByteSpan full;     // complete TLV (identifier + length + content)
};

// Strict DER cursor. Every read enforces minimal length encoding and bounds.
class DerReader {
public:
    explicit DerReader(ByteSpan buffer) : buffer_(buffer) {}

    bool eof() const { return position_ >= buffer_.size(); }
    std::size_t position() const { return position_; }
    ByteSpan remaining() const { return buffer_.subspan(position_); }

    DerTlv readTlv();

    // Reads a TLV and verifies it is a primitive universal value of `number`.
    DerTlv readPrimitiveUniversal(std::uint32_t universal_number);

private:
    ByteSpan buffer_;
    std::size_t position_ = 0;
};

// Parse exactly one DER TLV and require the whole input to be consumed.
DerTlv parseStrictTop(ByteSpan input);

// Decode a strict DER INTEGER into a signed 64-bit value.
std::int64_t decodeInteger(ByteSpan content);
std::uint32_t decodeUInt32(ByteSpan content);

// Expect a primitive universal INTEGER TLV and return its value.
std::int64_t readIntegerTlv(const DerTlv& tlv);
std::uint32_t readUInt32Tlv(const DerTlv& tlv);

// Expect a primitive universal OCTET STRING / GeneralString / BIT STRING TLV.
Bytes readOctetStringTlv(const DerTlv& tlv);
Bytes readGeneralStringTlv(const DerTlv& tlv);
Bytes readBitStringTlv(const DerTlv& tlv);

// Kerberos uses EXPLICIT TAGS: a [n] field is a constructed context TLV whose
// content is the complete DER encoding of the underlying type. These helpers
// reach through the explicit wrapper.
DerTlv readExplicitInner(ByteSpan explicit_field_content);
std::int64_t readExplicitInteger(const DerTlv& explicit_field);
std::uint32_t readExplicitUInt32(const DerTlv& explicit_field);
Bytes readExplicitOctetString(const DerTlv& explicit_field);
Bytes readExplicitGeneralString(const DerTlv& explicit_field);

// ---- DER encoders (canonical minimal form) ----

Bytes encodeTlv(std::uint8_t identifier, ByteSpan content);
Bytes encodeInteger(std::int64_t value);
Bytes encodeUInt32(std::uint32_t value);
Bytes encodeOctetString(ByteSpan value);
Bytes encodeGeneralString(ByteSpan value);
Bytes encodeBitString(ByteSpan flag_bytes);  // zero unused-bits prefix
Bytes encodeSequence(const std::vector<Bytes>& children);
Bytes encodeSequence(std::initializer_list<Bytes> children);
Bytes encodeSet(const std::vector<Bytes>& children);

// Wrap an already-encoded inner TLV in an explicit context tag [n].
Bytes encodeExplicitContext(std::uint32_t context_number, const Bytes& inner_tlv);
// Encode `value` as a primitive context-specific [n] TLV (rarely needed;
// Kerberos uses explicit wrapping).
Bytes encodeContextPrimitive(std::uint32_t context_number, ByteSpan content);

// Encode an APPLICATION [n] constructed wrapper around an inner TLV.
Bytes encodeApplication(std::uint32_t application_number, const Bytes& inner_tlv);

// Convenience: explicit [n] wrapping an INTEGER / OCTET STRING / etc.
Bytes encodeExplicitInteger(std::uint32_t context_number, std::int64_t value);
Bytes encodeExplicitUInt32(std::uint32_t context_number, std::uint32_t value);
Bytes encodeExplicitOctetString(std::uint32_t context_number, ByteSpan value);
Bytes encodeExplicitGeneralString(std::uint32_t context_number, ByteSpan value);

}  // namespace krb_fast
