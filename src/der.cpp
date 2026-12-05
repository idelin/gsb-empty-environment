#include "ti/secure/der.hpp"

#include <array>
#include <limits>
#include <string>

namespace ti::secure::der {
namespace {

bool fail(Error& error, ErrorCode code, const char* message, std::size_t offset) {
    error = make_error(code, message, offset);
    return false;
}

bool validate_integer_content(
    ByteView content,
    std::size_t offset,
    Error& error) {
    if (content.empty()) {
        return fail(error, ErrorCode::DerInvalidStructure, "empty INTEGER", offset);
    }
    if ((content[0] & 0x80u) != 0) {
        return fail(error, ErrorCode::DerIntegerNegative,
                    "negative INTEGER is forbidden", offset);
    }
    if (content.size() > 1 && content[0] == 0x00 &&
        (content[1] & 0x80u) == 0) {
        return fail(error, ErrorCode::DerIntegerNonMinimal,
                    "redundant INTEGER sign-extension byte", offset);
    }
    return true;
}

bool validate_oid_content(ByteView content, std::size_t offset, Error& error) {
    if (content.empty()) {
        return fail(error, ErrorCode::DerInvalidOid, "empty OID", offset);
    }

    std::size_t cursor = 0;
    while (cursor < content.size()) {
        std::uint64_t value = 0;
        bool first_byte = true;
        bool terminated = false;
        while (cursor < content.size()) {
            const std::uint8_t byte = content[cursor++];
            if (first_byte && (byte & 0x80u) != 0 && (byte & 0x7Fu) == 0) {
                return fail(error, ErrorCode::DerInvalidOid,
                            "non-minimal OID subidentifier", offset + cursor - 1);
            }
            first_byte = false;
            if (value > (std::numeric_limits<std::uint64_t>::max() >> 7u)) {
                return fail(error, ErrorCode::DerInvalidOid,
                            "OID subidentifier overflow", offset + cursor - 1);
            }
            value = (value << 7u) | static_cast<std::uint64_t>(byte & 0x7Fu);
            if ((byte & 0x80u) == 0) {
                terminated = true;
                break;
            }
        }
        if (!terminated) {
            return fail(error, ErrorCode::DerInvalidOid,
                        "unterminated OID subidentifier", offset + cursor);
        }
    }

    return true;
}

bool validate_bit_string_content(
    ByteView content,
    std::size_t offset,
    Error& error) {
    if (content.empty()) {
        return fail(error, ErrorCode::DerInvalidBitString,
                    "empty BIT STRING", offset);
    }
    const std::uint8_t unused = content[0];
    if (unused > 7) {
        return fail(error, ErrorCode::DerInvalidBitString,
                    "BIT STRING unused-bit count exceeds 7", offset);
    }
    if (content.size() == 1 && unused != 0) {
        return fail(error, ErrorCode::DerInvalidBitString,
                    "BIT STRING has unused bits but no data", offset);
    }
    if (unused != 0 && content.size() > 1) {
        const std::uint8_t mask =
            static_cast<std::uint8_t>((1u << unused) - 1u);
        if ((content[content.size() - 1] & mask) != 0) {
            return fail(error, ErrorCode::DerInvalidBitString,
                        "BIT STRING padding bits must be zero", offset);
        }
    }
    return true;
}

bool is_supported_primitive_universal(std::uint32_t tag) {
    switch (tag) {
        case 1:   // BOOLEAN
        case 2:   // INTEGER
        case 3:   // BIT STRING
        case 4:   // OCTET STRING
        case 5:   // NULL
        case 6:   // OBJECT IDENTIFIER
        case 10:  // ENUMERATED
        case 12:  // UTF8String
        case 18:  // NumericString
        case 19:  // PrintableString
        case 20:  // TeletexString
        case 21:  // VideotexString
        case 22:  // IA5String
        case 23:  // UTCTime
        case 24:  // GeneralizedTime
        case 25:  // GraphicString
        case 26:  // VisibleString
        case 27:  // GeneralString
        case 28:  // UniversalString
        case 30:  // BMPString
            return true;
        default:
            return false;
    }
}

bool parse_node(
    ByteView input,
    std::size_t& cursor,
    std::size_t limit,
    std::size_t depth,
    Node& node,
    Error& error) {
    if (depth > kMaxNestingDepth) {
        return fail(error, ErrorCode::DerDepthExceeded,
                    "DER nesting depth exceeds 16", cursor);
    }
    if (cursor >= limit || cursor >= input.size()) {
        return fail(error, ErrorCode::DerTruncated,
                    "truncated DER tag", cursor);
    }

    const std::size_t start = cursor;
    const std::uint8_t first = input[cursor++];
    node.tag_class = static_cast<TagClass>((first >> 6) & 0x03u);
    node.constructed = (first & 0x20u) != 0;
    node.tag_number = static_cast<std::uint32_t>(first & 0x1Fu);

    if (node.tag_number == 0x1Fu) {
        std::uint32_t tag = 0;
        bool terminated = false;
        bool first_byte = true;
        while (cursor < limit) {
            const std::uint8_t byte = input[cursor++];
            if (first_byte && (byte & 0x80u) != 0 && (byte & 0x7Fu) == 0) {
                return fail(error, ErrorCode::DerInvalidTag,
                            "non-minimal high-tag-number encoding", cursor - 1);
            }
            first_byte = false;
            if (tag > (std::numeric_limits<std::uint32_t>::max() >> 7u)) {
                return fail(error, ErrorCode::DerInvalidTag,
                            "tag number overflow", cursor - 1);
            }
            tag = (tag << 7u) | static_cast<std::uint32_t>(byte & 0x7Fu);
            if ((byte & 0x80u) == 0) {
                terminated = true;
                break;
            }
        }
        if (!terminated) {
            return fail(error, ErrorCode::DerTruncated,
                        "unterminated high-tag-number", cursor);
        }
        if (tag < 31) {
            return fail(error, ErrorCode::DerInvalidTag,
                        "high-tag-number form used for a low tag", start);
        }
        node.tag_number = tag;
    }

    if (node.tag_class == TagClass::Universal && node.tag_number == 0) {
        return fail(error, ErrorCode::DerInvalidTag,
                    "end-of-contents tag is forbidden in DER", start);
    }

    if (cursor >= limit) {
        return fail(error, ErrorCode::DerTruncated,
                    "truncated DER length", cursor);
    }
    const std::uint8_t length_byte = input[cursor++];
    std::uint64_t length = 0;
    if (length_byte < 0x80u) {
        length = length_byte;
    } else {
        const std::uint8_t count = static_cast<std::uint8_t>(length_byte & 0x7Fu);
        if (count == 0) {
            return fail(error, ErrorCode::DerIndefiniteLength,
                        "indefinite length is forbidden in DER", cursor - 1);
        }
        if (count > 8u) {
            return fail(error, ErrorCode::DerLengthOverflow,
                        "DER length uses more than 64 bits", cursor - 1);
        }
        if (static_cast<std::size_t>(count) > limit - cursor) {
            return fail(error, ErrorCode::DerTruncated,
                        "truncated long-form DER length", cursor);
        }
        if (input[cursor] == 0x00u) {
            return fail(error, ErrorCode::DerNonMinimalLength,
                        "leading zero in long-form DER length", cursor);
        }
        for (std::uint8_t i = 0; i < count; ++i) {
            length = (length << 8u) | input[cursor++];
        }
        if (length < 0x80u) {
            return fail(error, ErrorCode::DerNonMinimalLength,
                        "long-form DER length used for a short value", start);
        }
        if (length > std::numeric_limits<std::size_t>::max()) {
            return fail(error, ErrorCode::DerLengthOverflow,
                        "DER length does not fit size_t", start);
        }
    }

    if (length > static_cast<std::uint64_t>(limit - cursor)) {
        return fail(error, ErrorCode::DerTruncated,
                    "DER value extends beyond its container", cursor);
    }
    const std::size_t content_start = cursor;
    const std::size_t content_end = cursor + static_cast<std::size_t>(length);

    if (node.tag_class == TagClass::Universal) {
        const bool must_be_constructed =
            node.tag_number == 16 || node.tag_number == 17;
        if (must_be_constructed) {
            if (!node.constructed) {
                return fail(error, ErrorCode::DerInvalidStructure,
                            "SEQUENCE/SET must be constructed", start);
            }
        } else {
            if (!is_supported_primitive_universal(node.tag_number)) {
                return fail(error, ErrorCode::DerUnsupportedTag,
                            "unsupported universal tag", start);
            }
            if (node.constructed) {
                return fail(error, ErrorCode::DerInvalidStructure,
                            "primitive universal value encoded as constructed",
                            start);
            }
        }

        switch (node.tag_number) {
            case 1: {
                if (content_end != content_start + 1) {
                    return fail(error, ErrorCode::DerInvalidBoolean,
                                "BOOLEAN must contain exactly one byte", start);
                }
                const std::uint8_t value = input[content_start];
                if (value != 0x00u && value != 0xFFu) {
                    return fail(error, ErrorCode::DerInvalidBoolean,
                                "DER BOOLEAN must be 0x00 or 0xFF", start);
                }
                break;
            }
            case 2:
            case 10: {
                if (!validate_integer_content(
                        input.subview(content_start, content_end - content_start),
                        content_start,
                        error)) {
                    return false;
                }
                break;
            }
            case 3: {
                if (!validate_bit_string_content(
                        input.subview(content_start, content_end - content_start),
                        content_start,
                        error)) {
                    return false;
                }
                break;
            }
            case 4:
            case 12:
            case 18:
            case 19:
            case 20:
            case 21:
            case 22:
            case 23:
            case 24:
            case 25:
            case 26:
            case 27:
            case 28:
            case 30:
                break;
            case 5: {
                if (content_end != content_start) {
                    return fail(error, ErrorCode::DerInvalidStructure,
                                "NULL must have zero length", start);
                }
                break;
            }
            case 6: {
                if (!validate_oid_content(
                        input.subview(content_start, content_end - content_start),
                        content_start,
                        error)) {
                    return false;
                }
                break;
            }
            case 16:
            case 17:
                break;
            default:
                break;
        }
    }

    node.raw = input.subview(start, content_end - start);
    node.content = input.subview(content_start, content_end - content_start);
    node.children.clear();

    if (node.constructed) {
        std::size_t child_cursor = content_start;
        while (child_cursor < content_end) {
            Node child;
            if (!parse_node(
                    input, child_cursor, content_end, depth + 1, child, error)) {
                return false;
            }
            node.children.push_back(std::move(child));
        }
        if (child_cursor != content_end) {
            return fail(error, ErrorCode::DerInvalidStructure,
                        "constructed DER value has trailing children", child_cursor);
        }
    }

    cursor = content_end;
    return true;
}

std::uint64_t decode_subidentifier(ByteView content, std::size_t& cursor) {
    std::uint64_t value = 0;
    while (cursor < content.size()) {
        const std::uint8_t byte = content[cursor++];
        value = (value << 7u) | static_cast<std::uint64_t>(byte & 0x7Fu);
        if ((byte & 0x80u) == 0) {
            break;
        }
    }
    return value;
}

}  // namespace

Result<Node> parse_prefix(ByteView input, std::size_t& consumed) {
    Node root;
    Error error;
    std::size_t cursor = 0;
    if (!parse_node(input, cursor, input.size(), 1, root, error)) {
        return error;
    }
    consumed = cursor;
    return root;
}

Result<Node> parse(ByteView input) {
    std::size_t consumed = 0;
    Result<Node> result = parse_prefix(input, consumed);
    if (!result) {
        return result.error();
    }
    if (consumed != input.size()) {
        return make_error(ErrorCode::DerTrailingData,
                          "trailing bytes after top-level DER value", consumed);
    }
    return std::move(result.value());
}

bool parse_uint64(const Node& node, std::uint64_t& value, Error& error) {
    if (!node.is_universal(2) && !node.is_universal(10)) {
        return fail(error, ErrorCode::DerInvalidStructure,
                    "expected INTEGER", 0);
    }
    if (!validate_integer_content(node.content, 0, error)) {
        return false;
    }
    std::size_t cursor = 0;
    if (node.content.size() > 1 && node.content[0] == 0x00) {
        cursor = 1;
    }
    const std::size_t significant = node.content.size() - cursor;
    if (significant > 8) {
        return fail(error, ErrorCode::DerIntegerOverflow,
                    "INTEGER does not fit uint64", 0);
    }
    std::uint64_t result = 0;
    for (; cursor < node.content.size(); ++cursor) {
        result = (result << 8u) | node.content[cursor];
    }
    value = result;
    return true;
}

bool parse_oid(const Node& node, std::string& value, Error& error) {
    if (!node.is_universal(6)) {
        return fail(error, ErrorCode::DerInvalidStructure,
                    "expected OBJECT IDENTIFIER", 0);
    }
    if (!validate_oid_content(node.content, 0, error)) {
        return false;
    }

    std::size_t cursor = 0;
    const std::uint64_t first = decode_subidentifier(node.content, cursor);
    std::string result;
    if (first < 40) {
        result = "0." + std::to_string(first);
    } else if (first < 80) {
        result = "1." + std::to_string(first - 40);
    } else {
        result = "2." + std::to_string(first - 80);
    }
    while (cursor < node.content.size()) {
        result.push_back('.');
        result += std::to_string(decode_subidentifier(node.content, cursor));
    }
    value = std::move(result);
    return true;
}

bool has_unused_bits(const Node& bit_string) {
    return bit_string.is_universal(3) && !bit_string.content.empty() &&
           bit_string.content[0] != 0;
}

ByteView bit_string_bytes(const Node& bit_string) {
    if (!bit_string.is_universal(3) || bit_string.content.empty()) {
        return {};
    }
    return bit_string.content.subview(1, bit_string.content.size() - 1);
}

}  // namespace ti::secure::der
