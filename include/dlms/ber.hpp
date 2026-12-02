#pragma once

// Strict ASN.1 BER reader tailored for DLMS/COSEM AARQ/AARE and global
// protection APDUs. Only definite, canonical lengths are accepted:
//   * indefinite length (0x80) is rejected;
//   * lengths 0..127 must use the short form;
//   * long-form length octets must be minimal (no leading zero);
//   * every TLV must stay inside the supplied buffer.

#include "dlms/common.hpp"
#include "dlms/error.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace dlms::ber {

struct Tlv {
    std::uint8_t tag = 0;
    ByteView content;
    std::size_t header_length = 0;  // tag encoding + length encoding
    std::size_t total_length = 0;   // header_length + content.size()
};

// Parses one TLV starting at buf[pos]. On success advances pos by total_length
// and fills out. On failure fills err and leaves pos unchanged.
bool read_tlv(ByteView buf, std::size_t& pos, Tlv& out, ErrorInfo& err);

// Parses a BER length at buf[pos] (the length octet itself). Returns the
// decoded length and the number of octets consumed by the length encoding.
bool read_length(ByteView buf, std::size_t pos, std::size_t& length,
                  std::size_t& length_octets, ErrorInfo& err);

// Reads a single tag byte (supports the high-tag-number form for completeness).
bool read_tag(ByteView buf, std::size_t pos, std::uint8_t& tag,
              std::size_t& tag_octets, ErrorInfo& err);

// Decoded OBJECT IDENTIFIER value.
struct Oid {
    std::vector<std::uint32_t> arcs;

    std::string dotted() const;
    bool equals_dotted(const std::string& expected) const;

    // Encodes the OID *content* octets (the value carried by an 06 TLV).
    Bytes encode_content() const;

    // Encodes the full `06 <len> <content>` TLV.
    Bytes encode_tlv() const;

    // Parses OID content octets (without the 06 tag/length). Enforces
    // canonical base-128 sub-identifier encoding.
    static Result<Oid> parse_content(ByteView content);

    static Result<Oid> from_dotted(const std::string& dotted);
};

// Context tag helpers (BER tag byte class bits).
constexpr bool is_context_tag(std::uint8_t tag) { return (tag & 0xC0) == 0x80; }
constexpr bool is_constructed(std::uint8_t tag) { return (tag & 0x20) != 0; }
constexpr std::uint8_t tag_number(std::uint8_t tag) { return tag & 0x1F; }

// A context-specific field may be encoded IMPLICIT (content is the raw value,
// e.g. raw OID octets or raw title bytes) or EXPLICIT (content wraps a
// universal TLV such as `06 ..` OID or `04 ..` OCTET STRING). This returns
// the inner value content for the explicit form and the unchanged content for
// the implicit form.
ByteView unwrap_universal(ByteView content, std::uint8_t universal_tag);

// Reads an OCTET STRING value from a field content that is either a raw
// OCTET STRING value or an explicit `04 <len> <value>` TLV.
Result<Bytes> read_octet_value(ByteView field_content);

// Reads an OID from a field content that is either raw OID content or an
// explicit `06 <len> <oid content>` TLV.
Result<Oid> read_oid_value(ByteView field_content);

// Reads a small unsigned integer from a field content that is either raw
// integer bytes or an explicit `02 <len> <bytes>` TLV. The value must fit in
// std::uint64_t; leading zero sign octets are tolerated for the wrapped form.
Result<std::uint64_t> read_integer_value(ByteView field_content);

}  // namespace dlms::ber
