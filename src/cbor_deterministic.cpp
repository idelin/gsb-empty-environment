#include "cbor_deterministic.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <string>
#include <utility>

namespace cose::detail {
namespace {

bool add_overflows(std::size_t left, std::size_t right) {
    return right > std::numeric_limits<std::size_t>::max() - left;
}

}  // namespace

CborReader::CborReader(ByteView input, std::size_t max_depth)
    : input_(input), max_depth_(max_depth) {}

bool CborReader::fail(
    ParseError& error,
    ErrorCode code,
    const char* message,
    std::size_t offset) const {
    error.code = code;
    error.message = message;
    error.offset = offset;
    return false;
}

bool CborReader::read_span(
    std::uint64_t length,
    ByteView& out,
    ParseError& error) {
    const std::size_t start = position_;
    if (length > static_cast<std::uint64_t>(input_.size - start)) {
        return fail(
            error,
            ErrorCode::malformed_cbor,
            "CBOR item extends beyond the input",
            start);
    }

    const std::size_t length_size = static_cast<std::size_t>(length);
    if (add_overflows(start, length_size)) {
        return fail(
            error,
            ErrorCode::malformed_cbor,
            "CBOR item length overflows",
            start);
    }

    out = ByteView(input_.data + start, length_size);
    position_ = start + length_size;
    return true;
}

bool CborReader::read_head(
    std::uint8_t& major_type,
    std::uint64_t& argument,
    std::uint8_t& additional_info,
    ParseError& error) {
    if (at_end()) {
        return fail(
            error,
            ErrorCode::malformed_cbor,
            "truncated CBOR item",
            position_);
    }

    const std::uint8_t initial = input_.data[position_++];
    major_type = static_cast<std::uint8_t>(initial >> 5U);
    additional_info = static_cast<std::uint8_t>(initial & 0x1fU);

    if (additional_info < 24U) {
        argument = additional_info;
        return true;
    }

    std::size_t width = 0;
    switch (additional_info) {
        case 24U:
            width = 1;
            break;
        case 25U:
            width = 2;
            break;
        case 26U:
            width = 4;
            break;
        case 27U:
            width = 8;
            break;
        case 31U:
            return fail(
                error,
                ErrorCode::non_canonical_cbor,
                "indefinite-length CBOR is forbidden",
                position_ - 1);
        default:
            return fail(
                error,
                ErrorCode::malformed_cbor,
                "reserved CBOR additional information",
                position_ - 1);
    }

    if (width > input_.size - position_) {
        return fail(
            error,
            ErrorCode::malformed_cbor,
            "truncated CBOR argument",
            position_ - 1);
    }

    std::uint64_t value = 0;
    for (std::size_t index = 0; index < width; ++index) {
        value = (value << 8U) | input_.data[position_ + index];
    }
    position_ += width;
    argument = value;

    if (major_type != 7U) {
        if ((additional_info == 24U && value < 24U) ||
            (additional_info == 25U && value <= 0xffU) ||
            (additional_info == 26U && value <= 0xffffU) ||
            (additional_info == 27U && value <= 0xffffffffU)) {
            return fail(
                error,
                ErrorCode::non_canonical_cbor,
                "non-shortest CBOR argument",
                position_ - width - 1);
        }
    } else if (additional_info == 24U && value < 32U) {
        return fail(
            error,
            ErrorCode::non_canonical_cbor,
            "non-shortest CBOR simple value",
            position_ - width - 1);
    }

    return true;
}

bool CborReader::parse_value(CborValue& value, ParseError& error) {
    return parse_value_impl(value, 0, error);
}

bool CborReader::parse_value_impl(
    CborValue& value,
    std::size_t depth,
    ParseError& error) {
    const std::size_t item_offset = position_;
    std::uint8_t major_type = 0;
    std::uint64_t argument = 0;
    std::uint8_t additional_info = 0;
    if (!read_head(major_type, argument, additional_info, error)) {
        return false;
    }

    value = CborValue{};
    switch (major_type) {
        case 0U:
            value.kind = CborKind::unsigned_integer;
            value.argument = argument;
            return true;
        case 1U:
            value.kind = CborKind::negative_integer;
            value.argument = argument;
            return true;
        case 2U: {
            value.kind = CborKind::byte_string;
            ByteView span;
            if (!read_span(argument, span, error)) {
                return false;
            }
            value.bytes.assign(span.data, span.data + span.size);
            return true;
        }
        case 3U: {
            value.kind = CborKind::text_string;
            ByteView span;
            if (!read_span(argument, span, error)) {
                return false;
            }
            value.text.assign(
                reinterpret_cast<const char*>(span.data),
                span.size);
            return true;
        }
        case 4U: {
            value.kind = CborKind::array;
            if (depth >= max_depth_) {
                return fail(
                    error,
                    ErrorCode::malformed_cbor,
                    "CBOR nesting depth limit exceeded",
                    item_offset);
            }
            for (std::uint64_t index = 0; index < argument; ++index) {
                CborValue item;
                if (!parse_value_impl(item, depth + 1, error)) {
                    return false;
                }
                value.items.push_back(std::move(item));
            }
            return true;
        }
        case 5U: {
            value.kind = CborKind::map;
            if (depth >= max_depth_) {
                return fail(
                    error,
                    ErrorCode::malformed_cbor,
                    "CBOR nesting depth limit exceeded",
                    item_offset);
            }

            std::vector<std::uint8_t> previous_key;
            for (std::uint64_t index = 0; index < argument; ++index) {
                const std::size_t key_offset = position_;
                CborValue key;
                if (!parse_value_impl(key, depth + 1, error)) {
                    return false;
                }
                const std::size_t key_end = position_;
                std::vector<std::uint8_t> encoded_key(
                    input_.data + key_offset,
                    input_.data + key_end);
                key.encoded = encoded_key;

                if (!previous_key.empty()) {
                    if (encoded_key == previous_key) {
                        return fail(
                            error,
                            ErrorCode::non_canonical_cbor,
                            "duplicate CBOR map key",
                            key_offset);
                    }
                    if (std::lexicographical_compare(
                            encoded_key.begin(),
                            encoded_key.end(),
                            previous_key.begin(),
                            previous_key.end())) {
                        return fail(
                            error,
                            ErrorCode::non_canonical_cbor,
                            "CBOR map keys are not deterministically ordered",
                            key_offset);
                    }
                }

                CborValue mapped;
                if (!parse_value_impl(mapped, depth + 1, error)) {
                    return false;
                }
                value.entries.emplace_back(std::move(key), std::move(mapped));
                previous_key = std::move(encoded_key);
            }
            return true;
        }
        case 6U: {
            value.kind = CborKind::tag;
            if (depth >= max_depth_) {
                return fail(
                    error,
                    ErrorCode::malformed_cbor,
                    "CBOR nesting depth limit exceeded",
                    item_offset);
            }
            value.argument = argument;
            CborValue tagged;
            if (!parse_value_impl(tagged, depth + 1, error)) {
                return false;
            }
            value.items.push_back(std::move(tagged));
            return true;
        }
        case 7U:
            if (additional_info >= 25U && additional_info <= 27U) {
                value.kind = CborKind::floating_point;
            } else {
                value.kind = CborKind::simple;
            }
            value.argument = argument;
            return true;
        default:
            return fail(
                error,
                ErrorCode::malformed_cbor,
                "invalid CBOR major type",
                item_offset);
    }
}

}  // namespace cose::detail
