#include "dlms/ber.hpp"

#include <algorithm>
#include <limits>

namespace dlms::ber {

namespace {

ErrorInfo err(ErrorCode code, std::string message) {
    return make_error(code, std::move(message));
}

}  // namespace

bool read_tag(ByteView buf, std::size_t pos, std::uint8_t& tag,
              std::size_t& tag_octets, ErrorInfo& error) {
    if (pos >= buf.size()) {
        error = err(ErrorCode::Truncated, "missing tag byte");
        return false;
    }
    std::uint8_t first = buf[pos];
    if ((first & 0x1F) != 0x1F) {
        tag = first;
        tag_octets = 1;
        return true;
    }

    // High-tag-number form: base-128 subidentifier. DLMS APDUs never use it,
    // but parse strictly instead of misreading the next byte as a length.
    std::size_t p = pos + 1;
    std::uint32_t number = 0;
    std::size_t count = 0;
    while (p < buf.size()) {
        std::uint8_t b = buf[p];
        ++count;
        if (count > 4) {
            error = err(ErrorCode::BadTag, "high tag number encoding too long");
            return false;
        }
        number = (number << 7) | static_cast<std::uint32_t>(b & 0x7F);
        ++p;
        if ((b & 0x80) == 0) {
            tag = static_cast<std::uint8_t>(number);
            tag_octets = p - pos;
            return true;
        }
    }
    error = err(ErrorCode::Truncated, "unterminated high tag number");
    return false;
}

bool read_length(ByteView buf, std::size_t pos, std::size_t& length,
                 std::size_t& length_octets, ErrorInfo& error) {
    if (pos >= buf.size()) {
        error = err(ErrorCode::Truncated, "missing length byte");
        return false;
    }
    std::uint8_t first = buf[pos];

    if (first < 0x80) {
        length = first;
        length_octets = 1;
        return true;
    }

    if (first == 0x80) {
        error = err(ErrorCode::IndefiniteLength,
                     "indefinite BER length is not allowed in DLMS APDUs");
        return false;
    }

    std::size_t octet_count = static_cast<std::size_t>(first & 0x7F);
    if (octet_count == 0) {
        error = err(ErrorCode::NonCanonicalLength,
                    "invalid BER length octet 0x80");
        return false;
    }
    if (octet_count > sizeof(std::size_t)) {
        error = err(ErrorCode::LengthOverflow, "BER length field too wide");
        return false;
    }
    if (pos + 1 + octet_count > buf.size()) {
        error = err(ErrorCode::Truncated, "truncated long-form length");
        return false;
    }

    // Canonical/DER rule: the first length octet of a long form must not be
    // zero (no leading zero octets).
    if (buf[pos + 1] == 0x00) {
        error = err(ErrorCode::NonCanonicalLength,
                    "non-canonical BER length: leading zero octet");
        return false;
    }

    std::size_t value = 0;
    for (std::size_t i = 0; i < octet_count; ++i) {
        value = (value << 8) | static_cast<std::size_t>(buf[pos + 1 + i]);
    }

    // Canonical rule: lengths 0..127 must use the short form.
    if (octet_count == 1 && value < 0x80) {
        error = err(ErrorCode::NonCanonicalLength,
                    "non-canonical BER length: short form required for length < 128");
        return false;
    }

    length = value;
    length_octets = 1 + octet_count;
    return true;
}

bool read_tlv(ByteView buf, std::size_t& pos, Tlv& out, ErrorInfo& error) {
    std::uint8_t tag = 0;
    std::size_t tag_octets = 0;
    if (!read_tag(buf, pos, tag, tag_octets, error)) return false;

    std::size_t length = 0;
    std::size_t length_octets = 0;
    if (!read_length(buf, pos + tag_octets, length, length_octets, error)) return false;

    std::size_t header = tag_octets + length_octets;
    std::size_t content_start = pos + header;
    if (length > buf.size() - content_start) {
        error = err(ErrorCode::Truncated,
                    "TLV content extends past end of buffer");
        return false;
    }

    out.tag = tag;
    out.content = buf.sub(content_start, length);
    out.header_length = header;
    out.total_length = header + length;
    pos += out.total_length;
    return true;
}

// ---------------------------------------------------------------------------
// OID
// ---------------------------------------------------------------------------

std::string Oid::dotted() const {
    std::string result;
    for (std::size_t i = 0; i < arcs.size(); ++i) {
        if (i) result.push_back('.');
        result += std::to_string(arcs[i]);
    }
    return result;
}

bool Oid::equals_dotted(const std::string& expected) const {
    return dotted() == expected;
}

Bytes Oid::encode_content() const {
    if (arcs.size() < 2) return {};
    Bytes out;
    std::uint32_t first = arcs[0] * 40u + arcs[1];
    auto append_subid = [&out](std::uint32_t value) {
        std::uint8_t stack[5];
        std::size_t count = 0;
        do {
            stack[count++] = static_cast<std::uint8_t>(value & 0x7F);
            value >>= 7;
        } while (value != 0 && count < sizeof(stack));
        for (std::size_t i = count; i > 0; --i) {
            std::uint8_t b = stack[i - 1];
            if (i > 1) b |= 0x80;
            out.push_back(b);
        }
    };
    append_subid(first);
    for (std::size_t i = 2; i < arcs.size(); ++i) append_subid(arcs[i]);
    return out;
}

Bytes Oid::encode_tlv() const {
    Bytes content = encode_content();
    Bytes tlv;
    tlv.push_back(0x06);
    if (content.size() < 0x80) {
        tlv.push_back(static_cast<std::uint8_t>(content.size()));
    } else {
        std::uint8_t len_bytes[4];
        std::size_t n = 0;
        std::size_t value = content.size();
        do {
            len_bytes[n++] = static_cast<std::uint8_t>(value & 0xFF);
            value >>= 8;
        } while (value != 0 && n < 4);
        tlv.push_back(static_cast<std::uint8_t>(0x80 | n));
        for (std::size_t i = n; i > 0; --i) tlv.push_back(len_bytes[i - 1]);
    }
    tlv.insert(tlv.end(), content.begin(), content.end());
    return tlv;
}

Result<Oid> Oid::parse_content(ByteView content) {
    if (content.empty()) {
        return make_fail<Oid>(ErrorCode::InvalidOid, "empty OID content");
    }

    Oid oid;
    std::uint32_t first = content[0];
    if (first < 40) {
        oid.arcs.push_back(0);
        oid.arcs.push_back(first);
    } else if (first < 80) {
        oid.arcs.push_back(1);
        oid.arcs.push_back(first - 40);
    } else {
        oid.arcs.push_back(2);
        oid.arcs.push_back(first - 80);
    }

    std::size_t p = 1;
    while (p < content.size()) {
        std::uint32_t value = 0;
        std::size_t groups = 0;
        bool leading = true;
        while (p < content.size()) {
            std::uint8_t b = content[p++];
            ++groups;
            if (groups > 6) {
                return make_fail<Oid>(ErrorCode::InvalidOid, "OID subidentifier too large");
            }
            if (leading && (b & 0x7F) == 0 && (b & 0x80) != 0) {
                return make_fail<Oid>(ErrorCode::NonCanonicalOid,
                                      "non-canonical OID subidentifier (leading zero group)");
            }
            leading = false;
            value = (value << 7) | static_cast<std::uint32_t>(b & 0x7F);
            if ((b & 0x80) == 0) break;
        }
        if ((content[p - 1] & 0x80) != 0) {
            return make_fail<Oid>(ErrorCode::Truncated, "unterminated OID subidentifier");
        }
        oid.arcs.push_back(value);
    }
    return make_ok(std::move(oid));
}

Result<Oid> Oid::from_dotted(const std::string& dotted) {
    Oid oid;
    std::size_t start = 0;
    while (start <= dotted.size()) {
        std::size_t dot = dotted.find('.', start);
        std::string part = dotted.substr(start, dot == std::string::npos ? std::string::npos
                                                                        : dot - start);
        if (part.empty()) {
            return make_fail<Oid>(ErrorCode::InvalidOid, "empty OID arc in '" + dotted + "'");
        }
        for (char c : part) {
            if (c < '0' || c > '9') {
                return make_fail<Oid>(ErrorCode::InvalidOid, "non-numeric OID arc in '" + dotted + "'");
            }
        }
        unsigned long value = std::stoul(part);
        if (value > std::numeric_limits<std::uint32_t>::max()) {
            return make_fail<Oid>(ErrorCode::InvalidOid, "OID arc out of range");
        }
        oid.arcs.push_back(static_cast<std::uint32_t>(value));
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    if (oid.arcs.size() < 2) {
        return make_fail<Oid>(ErrorCode::InvalidOid, "OID needs at least two arcs");
    }
    return make_ok(std::move(oid));
}

ByteView unwrap_universal(ByteView content, std::uint8_t universal_tag) {
    if (content.empty()) return content;
    Tlv inner;
    ErrorInfo err;
    std::size_t pos = 0;
    if (read_tlv(content, pos, inner, err) && inner.tag == universal_tag &&
        pos == content.size()) {
        return inner.content;
    }
    return content;
}

Result<Bytes> read_octet_value(ByteView field_content) {
    ByteView value = unwrap_universal(field_content, 0x04);
    return make_ok(value.to_bytes());
}

Result<Oid> read_oid_value(ByteView field_content) {
    ByteView value = unwrap_universal(field_content, 0x06);
    return Oid::parse_content(value);
}

Result<std::uint64_t> read_integer_value(ByteView field_content) {
    ByteView value = unwrap_universal(field_content, 0x02);
    if (value.empty()) {
        return make_fail<std::uint64_t>(ErrorCode::MissingField, "empty integer value");
    }
    std::uint64_t result = 0;
    for (std::size_t i = 0; i < value.size(); ++i) {
        result = (result << 8) | value[i];
    }
    return make_ok(result);
}

}  // namespace dlms::ber
