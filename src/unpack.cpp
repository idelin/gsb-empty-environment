#include "aaudit/unpack.hpp"

#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace aaudit {
namespace {

bool has_bytes(std::size_t size, std::size_t offset, std::size_t count) noexcept {
    return offset <= size && count <= size - offset;
}

bool valid_tag(std::uint8_t raw) noexcept {
    return raw <= static_cast<std::uint8_t>(Tag::ListEnd);
}

struct Frame {
    UnpackedValue* value;
    Tag end_tag;
};

void collect_blobs_recursive(const std::vector<UnpackedValue>& values,
                             std::vector<const UnpackedValue*>& output) {
    for (const UnpackedValue& value : values) {
        if (value.tag == Tag::Blob) {
            output.push_back(&value);
        }
        if (value.is_container()) {
            collect_blobs_recursive(value.children, output);
        }
    }
}

}  // namespace

Status unpack(ByteView input, const UnpackOptions& options, UnpackedDocument& document) {
    document.values.clear();
    document.consumed = 0;

    std::vector<Frame> stack;
    std::vector<UnpackedValue>* current = &document.values;
    std::string pending_name;
    std::size_t pending_name_offset = 0;
    bool has_pending_name = false;
    std::size_t element_count = 0;
    std::size_t position = 0;

    const auto reset_pending_name = [&]() {
        pending_name.clear();
        pending_name_offset = 0;
        has_pending_name = false;
    };

    while (position < input.size()) {
        if (++element_count > options.max_elements) {
            return Status::failure(ErrorCode::ElementLimitExceeded, position,
                                   "tag stream contains too many elements");
        }

        const std::size_t tag_offset = position;
        const std::uint8_t raw_tag = input[position++];
        if (!valid_tag(raw_tag)) {
            return Status::failure(ErrorCode::IllegalTag, tag_offset,
                                   "unknown aa_unpack tag " + std::to_string(raw_tag));
        }

        const Tag tag = static_cast<Tag>(raw_tag);
        if (tag == Tag::Name) {
            if (has_pending_name) {
                return Status::failure(ErrorCode::InvalidTagName, tag_offset,
                                       "an AA_NAME must be followed by a value");
            }
            if (!has_bytes(input.size(), position, sizeof(std::uint16_t))) {
                return Status::failure(ErrorCode::Truncated, position,
                                       "truncated AA_NAME length");
            }

            const std::uint16_t length = read_u16(input, position, options.endian);
            position += sizeof(std::uint16_t);
            if (!has_bytes(input.size(), position, length)) {
                return Status::failure(ErrorCode::Truncated, position,
                                       "truncated AA_NAME payload");
            }
            if (length == 0) {
                return Status::failure(ErrorCode::InvalidTagName, tag_offset,
                                       "empty AA_NAME is not permitted");
            }
            if (static_cast<std::size_t>(length) > options.max_name_bytes) {
                return Status::failure(ErrorCode::PayloadTooLarge, position,
                                       "AA_NAME exceeds configured limit");
            }

            std::size_t name_length = length;
            if (name_length > 0 && input[position + name_length - 1U] == 0U) {
                --name_length;
            } else if (options.require_nul_terminated_names) {
                return Status::failure(ErrorCode::InvalidTagName, position,
                                       "AA_NAME is not NUL terminated");
            }
            if (name_length == 0) {
                return Status::failure(ErrorCode::InvalidTagName, tag_offset,
                                       "empty AA_NAME is not permitted");
            }
            const auto* begin =
                reinterpret_cast<const char*>(input.data() + position);
            pending_name.assign(begin, name_length);
            if (pending_name.find('\0') != std::string::npos) {
                return Status::failure(ErrorCode::InvalidTagName, position,
                                       "AA_NAME contains an embedded NUL");
            }
            pending_name_offset = tag_offset;
            has_pending_name = true;
            position += length;
            continue;
        }

        if ((tag == Tag::StructEnd || tag == Tag::ListEnd) && has_pending_name) {
            return Status::failure(ErrorCode::DanglingTagName, pending_name_offset,
                                   "AA_NAME cannot prefix an end tag");
        }

        UnpackedValue value;
        value.tag = tag;
        value.offset = tag_offset;
        if (has_pending_name) {
            value.name = pending_name;
            reset_pending_name();
        }

        switch (tag) {
        case Tag::U8: {
            if (!has_bytes(input.size(), position, 1)) {
                return Status::failure(ErrorCode::Truncated, position,
                                       "truncated AA_U8 payload");
            }
            value.scalar = input[position];
            position += 1;
            break;
        }
        case Tag::U16: {
            if (!has_bytes(input.size(), position, sizeof(std::uint16_t))) {
                return Status::failure(ErrorCode::Truncated, position,
                                       "truncated AA_U16 payload");
            }
            value.scalar = read_u16(input, position, options.endian);
            position += sizeof(std::uint16_t);
            break;
        }
        case Tag::U32: {
            if (!has_bytes(input.size(), position, sizeof(std::uint32_t))) {
                return Status::failure(ErrorCode::Truncated, position,
                                       "truncated AA_U32 payload");
            }
            value.scalar = read_u32(input, position, options.endian);
            position += sizeof(std::uint32_t);
            break;
        }
        case Tag::U64: {
            if (!has_bytes(input.size(), position, sizeof(std::uint64_t))) {
                return Status::failure(ErrorCode::Truncated, position,
                                       "truncated AA_U64 payload");
            }
            value.scalar = read_u64(input, position, options.endian);
            position += sizeof(std::uint64_t);
            break;
        }
        case Tag::String: {
            if (!has_bytes(input.size(), position, sizeof(std::uint16_t))) {
                return Status::failure(ErrorCode::Truncated, position,
                                       "truncated AA_STRING length");
            }
            const std::uint16_t length = read_u16(input, position, options.endian);
            position += sizeof(std::uint16_t);
            if (!has_bytes(input.size(), position, length)) {
                return Status::failure(ErrorCode::Truncated, position,
                                       "truncated AA_STRING payload");
            }
            if (static_cast<std::size_t>(length) > options.max_string_bytes) {
                return Status::failure(ErrorCode::PayloadTooLarge, position,
                                       "AA_STRING exceeds configured limit");
            }
            const auto* begin =
                reinterpret_cast<const char*>(input.data() + position);
            value.text.assign(begin, length);
            position += length;
            break;
        }
        case Tag::Blob: {
            if (!has_bytes(input.size(), position, sizeof(std::uint32_t))) {
                return Status::failure(ErrorCode::Truncated, position,
                                       "truncated AA_BLOB length");
            }
            const std::uint32_t length = read_u32(input, position, options.endian);
            position += sizeof(std::uint32_t);
            if (!has_bytes(input.size(), position, length)) {
                return Status::failure(ErrorCode::Truncated, position,
                                       "truncated AA_BLOB payload");
            }
            if (static_cast<std::size_t>(length) > options.max_blob_bytes) {
                return Status::failure(ErrorCode::PayloadTooLarge, position,
                                       "AA_BLOB exceeds configured limit");
            }
            const auto* begin = input.data() + position;
            value.blob.assign(begin, begin + length);
            position += length;
            break;
        }
        case Tag::Struct:
        case Tag::List: {
            const bool is_struct = tag == Tag::Struct;
            if (is_struct && stack.size() >= options.max_depth) {
                return Status::failure(ErrorCode::DepthLimitExceeded, tag_offset,
                                       "AA_STRUCT nesting exceeds configured depth");
            }
            if (!is_struct && stack.size() >= options.max_depth) {
                return Status::failure(ErrorCode::DepthLimitExceeded, tag_offset,
                                       "AA_LIST nesting exceeds configured depth");
            }
            current->push_back(std::move(value));
            UnpackedValue& inserted = current->back();
            stack.push_back(Frame{&inserted,
                                  is_struct ? Tag::StructEnd : Tag::ListEnd});
            current = &inserted.children;
            break;
        }
        case Tag::StructEnd:
        case Tag::ListEnd: {
            if (stack.empty()) {
                return Status::failure(ErrorCode::UnmatchedEndTag, tag_offset,
                                       "end tag without a matching container");
            }
            const Tag expected = stack.back().end_tag;
            if (tag != expected) {
                return Status::failure(ErrorCode::UnmatchedEndTag, tag_offset,
                                       "container end tag does not match its opener");
            }
            stack.pop_back();
            if (stack.empty()) {
                current = &document.values;
            } else {
                current = &stack.back().value->children;
            }
            break;
        }
        case Tag::Name:
            break;
        }

        if (tag != Tag::Struct && tag != Tag::List && tag != Tag::StructEnd &&
            tag != Tag::ListEnd) {
            current->push_back(std::move(value));
        }
    }

    if (!stack.empty()) {
        return Status::failure(ErrorCode::Truncated, input.size(),
                               "tag stream ended before all containers were closed");
    }
    if (has_pending_name) {
        return Status::failure(ErrorCode::DanglingTagName, pending_name_offset,
                               "AA_NAME at end of stream has no value");
    }

    document.consumed = position;
    return Status::success();
}

void UnpackWriter::put_tag(Tag tag) {
    bytes_.push_back(static_cast<std::uint8_t>(tag));
}

void UnpackWriter::put_u16(std::uint16_t value) {
    if (endian_ == Endian::Big) {
        bytes_.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
        bytes_.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    } else {
        bytes_.push_back(static_cast<std::uint8_t>(value & 0xFFU));
        bytes_.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    }
}

void UnpackWriter::put_u32(std::uint32_t value) {
    if (endian_ == Endian::Big) {
        for (int shift = 24; shift >= 0; shift -= 8) {
            bytes_.push_back(
                static_cast<std::uint8_t>((value >> static_cast<unsigned>(shift)) & 0xFFU));
        }
    } else {
        for (unsigned shift = 0; shift < 32U; shift += 8U) {
            bytes_.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
        }
    }
}

void UnpackWriter::put_u64(std::uint64_t value) {
    if (endian_ == Endian::Big) {
        for (int shift = 56; shift >= 0; shift -= 8) {
            bytes_.push_back(
                static_cast<std::uint8_t>((value >> static_cast<unsigned>(shift)) & 0xFFU));
        }
    } else {
        for (unsigned shift = 0; shift < 64U; shift += 8U) {
            bytes_.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
        }
    }
}

void UnpackWriter::put_bytes(ByteView value) {
    if (value.empty()) {
        return;
    }
    bytes_.insert(bytes_.end(), value.data(), value.data() + value.size());
}

void UnpackWriter::put_name_if_present(std::string_view value) {
    if (!value.empty()) {
        name(value);
    }
}

UnpackWriter& UnpackWriter::name(std::string_view value) {
    if (value.size() >= std::numeric_limits<std::uint16_t>::max()) {
        throw std::length_error("AA_NAME exceeds 16-bit length");
    }
    if (value.find('\0') != std::string_view::npos) {
        throw std::invalid_argument("AA_NAME cannot contain NUL");
    }
    put_tag(Tag::Name);
    put_u16(static_cast<std::uint16_t>(value.size() + 1U));
    put_bytes(ByteView(value));
    bytes_.push_back(0U);
    return *this;
}

UnpackWriter& UnpackWriter::u8(std::string_view name_value, std::uint8_t value) {
    put_name_if_present(name_value);
    put_tag(Tag::U8);
    bytes_.push_back(value);
    return *this;
}

UnpackWriter& UnpackWriter::u16(std::string_view name_value, std::uint16_t value) {
    put_name_if_present(name_value);
    put_tag(Tag::U16);
    put_u16(value);
    return *this;
}

UnpackWriter& UnpackWriter::u32(std::string_view name_value, std::uint32_t value) {
    put_name_if_present(name_value);
    put_tag(Tag::U32);
    put_u32(value);
    return *this;
}

UnpackWriter& UnpackWriter::u64(std::string_view name_value, std::uint64_t value) {
    put_name_if_present(name_value);
    put_tag(Tag::U64);
    put_u64(value);
    return *this;
}

UnpackWriter& UnpackWriter::string(std::string_view name_value,
                                   std::string_view value) {
    if (value.size() > std::numeric_limits<std::uint16_t>::max()) {
        throw std::length_error("AA_STRING exceeds 16-bit length");
    }
    put_name_if_present(name_value);
    put_tag(Tag::String);
    put_u16(static_cast<std::uint16_t>(value.size()));
    put_bytes(ByteView(value));
    return *this;
}

UnpackWriter& UnpackWriter::blob(std::string_view name_value, ByteView value) {
    if (value.size() > std::numeric_limits<std::uint32_t>::max()) {
        throw std::length_error("AA_BLOB exceeds 32-bit length");
    }
    put_name_if_present(name_value);
    put_tag(Tag::Blob);
    put_u32(static_cast<std::uint32_t>(value.size()));
    put_bytes(value);
    return *this;
}

UnpackWriter& UnpackWriter::begin_struct(std::string_view name_value) {
    put_name_if_present(name_value);
    put_tag(Tag::Struct);
    open_tags_.push_back(Tag::Struct);
    return *this;
}

UnpackWriter& UnpackWriter::end_struct() {
    if (open_tags_.empty() || open_tags_.back() != Tag::Struct) {
        throw std::logic_error("end_struct without matching begin_struct");
    }
    open_tags_.pop_back();
    put_tag(Tag::StructEnd);
    return *this;
}

UnpackWriter& UnpackWriter::begin_list(std::string_view name_value) {
    put_name_if_present(name_value);
    put_tag(Tag::List);
    open_tags_.push_back(Tag::List);
    return *this;
}

UnpackWriter& UnpackWriter::end_list() {
    if (open_tags_.empty() || open_tags_.back() != Tag::List) {
        throw std::logic_error("end_list without matching begin_list");
    }
    open_tags_.pop_back();
    put_tag(Tag::ListEnd);
    return *this;
}

std::vector<const UnpackedValue*> collect_blobs(const UnpackedDocument& document) {
    std::vector<const UnpackedValue*> result;
    collect_blobs_recursive(document.values, result);
    return result;
}

}  // namespace aaudit
