#include "ctfcheck/ctf_check.h"

#include <algorithm>
#include <limits>

namespace ctfcheck {
namespace {

constexpr std::uint16_t kMagic = 0xcff1;
constexpr std::uint64_t kHeaderSize = 36;
constexpr std::uint64_t kLabelEntrySize = 8;
constexpr std::uint64_t kArrayV2Size = 8;
constexpr std::uint64_t kArrayV3Size = 12;
constexpr std::uint64_t kMemberV2Size = 8;
constexpr std::uint64_t kLMemberV2Size = 16;
constexpr std::uint64_t kMemberV3Size = 12;
constexpr std::uint64_t kLMemberV3Size = 16;
constexpr std::uint64_t kEnumSize = 8;
constexpr std::uint64_t kLStructThresholdV2 = 8192;
constexpr std::uint64_t kLStructThresholdV3 = 536870912;

enum TypeKind : std::uint32_t {
    Integer = 1,
    Float = 2,
    Pointer = 3,
    Array = 4,
    Function = 5,
    Struct = 6,
    Union = 7,
    Enum = 8,
    Forward = 9,
    Typedef = 10,
    Volatile = 11,
    Const = 12,
    Restrict = 13
};

struct View {
    const std::uint8_t* data = nullptr;
    std::uint64_t size = 0;

    bool has(std::uint64_t offset, std::uint64_t length) const noexcept {
        return offset <= size && length <= size - offset;
    }

    std::uint8_t u8(std::uint64_t offset, bool big_endian) const {
        (void)big_endian;
        return data[offset];
    }

    std::uint16_t u16(std::uint64_t offset, bool big_endian) const {
        std::uint16_t value = 0;
        if (big_endian) {
            value = static_cast<std::uint16_t>(
                static_cast<std::uint16_t>(data[offset]) << 8U |
                static_cast<std::uint16_t>(data[offset + 1]));
        } else {
            value = static_cast<std::uint16_t>(
                static_cast<std::uint16_t>(data[offset]) |
                static_cast<std::uint16_t>(data[offset + 1]) << 8U);
        }
        return value;
    }

    std::uint32_t u32(std::uint64_t offset, bool big_endian) const {
        std::uint32_t value = 0;
        if (big_endian) {
            value = static_cast<std::uint32_t>(data[offset]) << 24U |
                    static_cast<std::uint32_t>(data[offset + 1]) << 16U |
                    static_cast<std::uint32_t>(data[offset + 2]) << 8U |
                    static_cast<std::uint32_t>(data[offset + 3]);
        } else {
            value = static_cast<std::uint32_t>(data[offset]) |
                    static_cast<std::uint32_t>(data[offset + 1]) << 8U |
                    static_cast<std::uint32_t>(data[offset + 2]) << 16U |
                    static_cast<std::uint32_t>(data[offset + 3]) << 24U;
        }
        return value;
    }
};

struct Header {
    std::uint8_t version = 0;
    std::uint8_t flags = 0;
    bool little_endian = true;
    std::uint32_t parlabel = 0;
    std::uint32_t parname = 0;
    std::uint32_t lbloff = 0;
    std::uint32_t objtoff = 0;
    std::uint32_t funcoff = 0;
    std::uint32_t typeoff = 0;
    std::uint32_t stroff = 0;
    std::uint32_t strlen = 0;
};

struct StringReference {
    std::uint32_t source_type = 0;
    std::uint64_t offset = 0;
    std::uint32_t string_offset = 0;
};

struct TypeReference {
    std::uint32_t source_type = 0;
    std::uint32_t target = 0;
    std::uint64_t offset = 0;
    bool allow_zero = false;
    bool strong = false;
};

struct TypeNode {
    std::uint32_t id = 0;
    std::uint32_t kind = 0;
    std::uint32_t vlen = 0;
    bool isroot = false;
    std::uint64_t size = 0;
    std::uint64_t header_offset = 0;
};

struct ParseContext {
    View view;
    Header header;
    std::uint64_t type_begin = 0;
    std::uint64_t type_end = 0;
    std::uint64_t string_begin = 0;
    std::uint64_t string_end = 0;
    std::vector<TypeNode> types;
    std::vector<TypeReference> references;
    std::vector<StringReference> strings;
    Report* report = nullptr;

    bool is_v3() const noexcept { return header.version == 3; }

    void reject(ErrorCode code, std::uint32_t type_id, std::uint64_t offset,
                const std::string& message) {
        report->findings.push_back(Finding{code, type_id, offset, message});
    }
};

bool checked_mul(std::uint64_t a, std::uint64_t b, std::uint64_t* product) {
    if (a != 0 && b > std::numeric_limits<std::uint64_t>::max() / a) {
        return false;
    }
    *product = a * b;
    return true;
}

std::uint32_t type_info_kind(std::uint32_t info, bool v3) {
    return v3 ? ((info >> 26U) & 0x3fU) : ((info & 0xf800U) >> 11U);
}

bool type_info_isroot(std::uint32_t info, bool v3) {
    return v3 ? ((info & 0x02000000U) != 0) : ((info & 0x0400U) != 0);
}

std::uint32_t type_info_vlen(std::uint32_t info, bool v3) {
    return v3 ? (info & 0x01ffffffU) : (info & 0x03ffU);
}

bool read_header(ParseContext& context) {
    const View& view = context.view;
    Report* report = context.report;

    if (view.size < 4) {
        context.reject(ErrorCode::TruncatedInput, 0, view.size,
                       "CTF preamble is truncated");
        return false;
    }

    const std::uint16_t little_magic = view.u16(0, false);
    const std::uint16_t big_magic = view.u16(0, true);
    if (little_magic == kMagic) {
        context.header.little_endian = true;
    } else if (big_magic == kMagic) {
        context.header.little_endian = false;
    } else {
        context.reject(ErrorCode::InvalidMagic, 0, 0,
                       "CTF magic 0xCFF1 was not found");
        return false;
    }

    context.header.version = view.u8(2, context.header.little_endian);
    context.header.flags = view.u8(3, context.header.little_endian);
    report->version = context.header.version;
    report->little_endian = context.header.little_endian;
    report->flags = context.header.flags;

    if (context.header.version != 2 && context.header.version != 3) {
        context.reject(ErrorCode::UnsupportedVersion, 0, 2,
                       "only CTF v2 and v3 are supported");
        return false;
    }

    if (view.size < kHeaderSize) {
        context.reject(ErrorCode::HeaderTruncated, 0, view.size,
                       "CTF header is shorter than 36 bytes");
        return false;
    }
    report->header_size = kHeaderSize;

    const bool be = !context.header.little_endian;
    context.header.parlabel = view.u32(4, be);
    context.header.parname = view.u32(8, be);
    context.header.lbloff = view.u32(12, be);
    context.header.objtoff = view.u32(16, be);
    context.header.funcoff = view.u32(20, be);
    context.header.typeoff = view.u32(24, be);
    context.header.stroff = view.u32(28, be);
    context.header.strlen = view.u32(32, be);

    if (context.header.lbloff > context.header.objtoff ||
        context.header.objtoff > context.header.funcoff ||
        context.header.funcoff > context.header.typeoff ||
        context.header.typeoff > context.header.stroff) {
        context.reject(ErrorCode::SectionOrder, 0, 12,
                       "section offsets are not monotonically increasing");
        return false;
    }

    const std::uint32_t object_alignment =
        context.header.version == 3 ? 4U : 2U;
    if ((context.header.lbloff % 4U) != 0U ||
        (context.header.objtoff % object_alignment) != 0U ||
        (context.header.funcoff % object_alignment) != 0U ||
        (context.header.typeoff % 4U) != 0U) {
        context.reject(ErrorCode::SectionAlignment, 0, 12,
                       "section offset violates its alignment requirement");
        return false;
    }

    if (context.header.stroff >
        std::numeric_limits<std::uint32_t>::max() - context.header.strlen) {
        context.reject(ErrorCode::SegmentOverflow, 0, 28,
                       "stroff + strlen overflows 32 bits");
        return false;
    }
    const std::uint64_t section_end =
        static_cast<std::uint64_t>(context.header.stroff) +
        static_cast<std::uint64_t>(context.header.strlen);
    if (section_end > view.size - kHeaderSize) {
        context.reject(ErrorCode::SectionOutOfBounds, 0, 28,
                       "string section extends past the container");
        return false;
    }

    context.type_begin = kHeaderSize + context.header.typeoff;
    context.type_end = kHeaderSize + context.header.stroff;
    context.string_begin = kHeaderSize + context.header.stroff;
    context.string_end = context.string_begin + context.header.strlen;
    return true;
}

void add_name_reference(ParseContext& context, std::uint32_t source_type,
                        std::uint64_t field_offset, std::uint32_t string_offset) {
    context.strings.push_back(
        StringReference{source_type, field_offset, string_offset});
}

void add_type_reference(ParseContext& context, std::uint32_t source_type,
                        std::uint32_t target, std::uint64_t field_offset,
                        bool allow_zero, bool strong) {
    context.references.push_back(
        TypeReference{source_type, target, field_offset, allow_zero, strong});
}

bool parse_type_section(ParseContext& context) {
    const bool v3 = context.is_v3();
    const bool be = !context.header.little_endian;
    const std::uint64_t short_header_size = v3 ? 12 : 8;
    const std::uint64_t long_header_size = v3 ? 20 : 16;
    const std::uint32_t lsize_sentinel = v3 ? 0xffffffffU : 0xffffU;
    const std::uint64_t array_size = v3 ? kArrayV3Size : kArrayV2Size;
    const std::uint64_t member_size = v3 ? kMemberV3Size : kMemberV2Size;
    const std::uint64_t lmember_size = v3 ? kLMemberV3Size : kLMemberV2Size;
    const std::uint64_t argument_size = v3 ? 4 : 2;
    const std::uint64_t lstruct_threshold =
        v3 ? kLStructThresholdV3 : kLStructThresholdV2;

    std::uint64_t position = context.type_begin;
    std::uint32_t next_id = 1;

    while (position < context.type_end) {
        if (context.type_end - position < short_header_size) {
            context.reject(ErrorCode::ResidualBytes, next_id, position,
                           "type section ends with residual bytes");
            return false;
        }
        if (!context.view.has(position, short_header_size) ||
            position + short_header_size > context.type_end) {
            context.reject(ErrorCode::TypeHeaderTruncated, next_id, position,
                           "type header crosses the type section boundary");
            return false;
        }

        const std::uint32_t name_offset = context.view.u32(position, be);
        const std::uint32_t raw_info = v3
            ? context.view.u32(position + 4, be)
            : static_cast<std::uint32_t>(context.view.u16(position + 4, be));
        const std::uint32_t raw_size = v3
            ? context.view.u32(position + 8, be)
            : static_cast<std::uint32_t>(context.view.u16(position + 6, be));

        const std::uint32_t kind = type_info_kind(raw_info, v3);
        const bool isroot = type_info_isroot(raw_info, v3);
        const std::uint32_t vlen = type_info_vlen(raw_info, v3);

        if (kind < Integer || kind > Restrict) {
            context.reject(ErrorCode::InvalidTypeKind, next_id, position + 4,
                           "undefined CTF type kind " +
                               std::to_string(kind));
            return false;
        }

        const bool large = raw_size == lsize_sentinel;
        const std::uint64_t header_size =
            large ? long_header_size : short_header_size;
        if (!context.view.has(position, header_size) ||
            position + header_size > context.type_end) {
            context.reject(ErrorCode::TypeHeaderTruncated, next_id, position,
                           "large type header crosses the section boundary");
            return false;
        }

        std::uint64_t type_size = raw_size;
        if (large) {
            const std::uint64_t lsize_offset = position + (v3 ? 12 : 8);
            const std::uint32_t high = context.view.u32(lsize_offset, be);
            const std::uint32_t low = context.view.u32(lsize_offset + 4, be);
            type_size = static_cast<std::uint64_t>(high) << 32U |
                        static_cast<std::uint64_t>(low);
        }

        const std::uint32_t id = next_id++;
        context.types.push_back(TypeNode{id, kind, vlen, isroot, type_size,
                                         position});
        add_name_reference(context, id, position, name_offset);

        const std::uint64_t tail_begin = position + header_size;
        std::uint64_t tail_length = 0;

        switch (kind) {
        case Integer:
        case Float:
            tail_length = 4;
            break;
        case Pointer:
            add_type_reference(context, id,
                               v3 ? context.view.u32(position + 8, be)
                                  : context.view.u16(position + 6, be),
                               position + (v3 ? 8 : 6), true, false);
            break;
        case Array:
            tail_length = array_size;
            break;
        case Function:
            if (!checked_mul(vlen, argument_size, &tail_length)) {
                context.reject(ErrorCode::VlenArithmeticOverflow, id,
                               position + 4,
                               "function vlen multiplication overflows 64 bits");
                return false;
            }
            break;
        case Struct:
        case Union: {
            const std::uint64_t record_size =
                type_size >= lstruct_threshold ? lmember_size : member_size;
            if (!checked_mul(vlen, record_size, &tail_length)) {
                context.reject(ErrorCode::VlenArithmeticOverflow, id,
                               position + 4,
                               "vlen multiplication overflows 64 bits");
                return false;
            }
            break;
        }
        case Enum:
            if (!checked_mul(vlen, kEnumSize, &tail_length)) {
                context.reject(ErrorCode::VlenArithmeticOverflow, id,
                               position + 4,
                               "enum vlen multiplication overflows 64 bits");
                return false;
            }
            break;
        case Forward: {
            const std::uint32_t forward_kind = raw_size;
            if (forward_kind < Integer || forward_kind > Restrict) {
                context.reject(ErrorCode::InvalidTypeKind, id, position + 6,
                               "forward declaration names an invalid kind " +
                                   std::to_string(forward_kind));
                return false;
            }
            break;
        }
        case Typedef:
        case Volatile:
        case Const:
        case Restrict:
            add_type_reference(context, id,
                               v3 ? context.view.u32(position + 8, be)
                                  : context.view.u16(position + 6, be),
                               position + (v3 ? 8 : 6), false, true);
            break;
        default:
            break;
        }

        if (tail_length > context.type_end - tail_begin) {
            context.reject(ErrorCode::TypeDataOutOfBounds, id, tail_begin,
                           "type variable data crosses the type section boundary");
            return false;
        }

        std::uint64_t tail_end = tail_begin + tail_length;
        if (!v3 && kind == Function && (tail_end % 4U) == 2U) {
            if (tail_end + 2U > context.type_end) {
                context.reject(ErrorCode::TypeDataOutOfBounds, id, tail_end,
                               "missing v2 function alignment padding");
                return false;
            }
            if (context.view.u16(tail_end, be) != 0U) {
                context.reject(ErrorCode::InvalidTypePadding, id, tail_end,
                               "v2 function alignment padding is not zero");
                return false;
            }
            tail_end += 2U;
        }

        if (kind == Array) {
            if (v3) {
                const std::uint32_t contents = context.view.u32(tail_begin, be);
                const std::uint32_t index = context.view.u32(tail_begin + 4, be);
                add_type_reference(context, id, contents, tail_begin, false, true);
                add_type_reference(context, id, index, tail_begin + 4, true, false);
            } else {
                const std::uint32_t contents =
                    context.view.u16(tail_begin, be);
                const std::uint32_t index =
                    context.view.u16(tail_begin + 2, be);
                add_type_reference(context, id, contents, tail_begin, false, true);
                add_type_reference(context, id, index, tail_begin + 2, true, false);
            }
        } else if (kind == Function) {
            const std::uint32_t return_type =
                v3 ? context.view.u32(position + 8, be)
                   : context.view.u16(position + 6, be);
            add_type_reference(context, id, return_type,
                               position + (v3 ? 8 : 6), true, false);

            for (std::uint32_t i = 0; i < vlen; ++i) {
                const std::uint64_t field_offset =
                    tail_begin + static_cast<std::uint64_t>(i) * argument_size;
                const std::uint32_t argument =
                    v3 ? context.view.u32(field_offset, be)
                       : context.view.u16(field_offset, be);
                const bool allow_zero = (i + 1U == vlen);
                add_type_reference(context, id, argument, field_offset,
                                   allow_zero, false);
            }
        } else if (kind == Struct || kind == Union) {
            const bool long_members = type_size >= lstruct_threshold;
            for (std::uint32_t i = 0; i < vlen; ++i) {
                std::uint64_t record = 0;
                if (v3) {
                    const std::uint64_t record_size =
                        long_members ? lmember_size : member_size;
                    record = tail_begin +
                             static_cast<std::uint64_t>(i) * record_size;
                    const std::uint32_t member_name =
                        context.view.u32(record, be);
                    const std::uint32_t member_type =
                        context.view.u32(record + 4, be);
                    add_name_reference(context, id, record, member_name);
                    add_type_reference(context, id, member_type, record + 4,
                                       false, true);
                } else {
                    record = tail_begin +
                             static_cast<std::uint64_t>(i) *
                                 (long_members ? lmember_size : member_size);
                    const std::uint32_t member_name =
                        context.view.u32(record, be);
                    const std::uint32_t member_type =
                        context.view.u16(record + 4, be);
                    add_name_reference(context, id, record, member_name);
                    add_type_reference(context, id, member_type, record + 4,
                                       false, true);
                }
            }
        } else if (kind == Enum) {
            for (std::uint32_t i = 0; i < vlen; ++i) {
                const std::uint64_t record =
                    tail_begin + static_cast<std::uint64_t>(i) * kEnumSize;
                const std::uint32_t enum_name = context.view.u32(record, be);
                add_name_reference(context, id, record, enum_name);
            }
        }

        position = tail_end;
    }

    if (position != context.type_end) {
        context.reject(ErrorCode::ResidualBytes,
                       context.types.empty() ? 0 : context.types.back().id,
                       position, "type section contains residual bytes");
        return false;
    }

    context.report->type_count = context.types.size();
    return true;
}

bool validate_sections_and_ids(ParseContext& context) {
    const bool v3 = context.is_v3();
    const bool be = !context.header.little_endian;
    const std::uint64_t type_count = context.types.size();

    const std::uint64_t label_size =
        context.header.objtoff - context.header.lbloff;
    if (label_size % kLabelEntrySize != 0U) {
        context.reject(ErrorCode::InvalidSectionLength, 0,
                       kHeaderSize + context.header.lbloff,
                       "label section is not a multiple of 8 bytes");
    } else {
        const std::uint64_t label_begin = kHeaderSize + context.header.lbloff;
        for (std::uint64_t offset = label_begin;
             offset < kHeaderSize + context.header.objtoff;
             offset += kLabelEntrySize) {
            const std::uint32_t label_name = context.view.u32(offset, be);
            const std::uint32_t label_type = context.view.u32(offset + 4, be);
            add_name_reference(context, 0, offset, label_name);
            if (label_type != 0U && label_type > type_count) {
                context.reject(ErrorCode::TypeIdOutOfRange, 0, offset + 4,
                               "label type ID " + std::to_string(label_type) +
                                   " is outside 1.." + std::to_string(type_count));
            }
        }
    }

    const std::uint64_t entry_size = v3 ? 4 : 2;
    const std::uint64_t object_size =
        context.header.funcoff - context.header.objtoff;
    if (object_size % entry_size != 0U) {
        context.reject(ErrorCode::InvalidSectionLength, 0,
                       kHeaderSize + context.header.objtoff,
                       "object section has a partial type ID entry");
    } else {
        const std::uint64_t object_begin = kHeaderSize + context.header.objtoff;
        for (std::uint64_t offset = object_begin;
             offset < kHeaderSize + context.header.funcoff;
             offset += entry_size) {
            const std::uint32_t object_type =
                v3 ? context.view.u32(offset, be)
                   : context.view.u16(offset, be);
            if (object_type != 0U && object_type > type_count) {
                context.reject(ErrorCode::TypeIdOutOfRange, 0, offset,
                               "object type ID " + std::to_string(object_type) +
                                   " is outside 1.." + std::to_string(type_count));
            }
        }
    }

    const std::uint64_t function_size =
        context.header.typeoff - context.header.funcoff;
    if (function_size % entry_size != 0U) {
        context.reject(ErrorCode::InvalidSectionLength, 0,
                       kHeaderSize + context.header.funcoff,
                       "function section has a partial type ID entry");
    } else {
        const std::uint64_t function_begin = kHeaderSize + context.header.funcoff;
        for (std::uint64_t offset = function_begin;
             offset < kHeaderSize + context.header.typeoff;
             offset += entry_size) {
            const std::uint32_t function_type =
                v3 ? context.view.u32(offset, be)
                   : context.view.u16(offset, be);
            if (function_type != 0U && function_type > type_count) {
                context.reject(ErrorCode::TypeIdOutOfRange, 0, offset,
                               "function type ID " + std::to_string(function_type) +
                                   " is outside 1.." + std::to_string(type_count));
            }
        }
    }

    for (const TypeReference& reference : context.references) {
        if (reference.target == 0U) {
            if (!reference.allow_zero) {
                context.reject(ErrorCode::TypeIdOutOfRange,
                               reference.source_type, reference.offset,
                               "type reference uses reserved ID 0");
            }
            continue;
        }
        if (reference.target > type_count) {
            context.reject(ErrorCode::TypeIdOutOfRange,
                           reference.source_type, reference.offset,
                           "type ID " + std::to_string(reference.target) +
                               " is outside 1.." + std::to_string(type_count));
        }
    }

    return context.report->accepted();
}

bool validate_strings(ParseContext& context) {
    const std::uint64_t string_length = context.header.strlen;
    const std::uint64_t string_begin = context.string_begin;

    if (string_length == 0U ||
        context.view.data[string_begin + string_length - 1U] != 0U) {
        const std::uint32_t context_type =
            context.types.empty() ? 0U : context.types.back().id;
        context.reject(ErrorCode::StringTableMissingTerminator, context_type,
                       string_length == 0U
                           ? string_begin
                           : string_begin + string_length - 1U,
                       "string table does not end with a NUL byte");
    }

    if (context.header.parlabel != 0U) {
        add_name_reference(context, 0, 4, context.header.parlabel);
    }
    if (context.header.parname != 0U) {
        add_name_reference(context, 0, 8, context.header.parname);
    }

    for (const StringReference& reference : context.strings) {
        if (reference.string_offset >= string_length) {
            context.reject(ErrorCode::StringOffsetOutOfRange,
                           reference.source_type, reference.offset,
                           "string offset " +
                               std::to_string(reference.string_offset) +
                               " is outside [0, " +
                               std::to_string(string_length) + ")");
            continue;
        }
        bool terminated = false;
        for (std::uint64_t index = reference.string_offset;
             index < string_length; ++index) {
            if (context.view.data[string_begin + index] == 0U) {
                terminated = true;
                break;
            }
        }
        if (!terminated) {
            context.reject(ErrorCode::StringMissingTerminator,
                           reference.source_type,
                           string_begin + reference.string_offset,
                           "string at offset " +
                               std::to_string(reference.string_offset) +
                               " is not NUL-terminated inside the table");
        }
    }

    return context.report->accepted();
}

void find_cycles(ParseContext& context) {
    const std::uint32_t node_count =
        static_cast<std::uint32_t>(context.types.size());
    std::vector<std::vector<const TypeReference*>> adjacency(node_count + 1U);
    for (const TypeReference& reference : context.references) {
        if (!reference.strong || reference.target == 0U ||
            reference.target > node_count) {
            continue;
        }
        adjacency[reference.source_type].push_back(&reference);
    }

    std::vector<std::uint8_t> color(node_count + 1U, 0U);
    struct Frame {
        std::uint32_t node;
        std::size_t next;
    };
    std::vector<Frame> stack;
    stack.reserve(node_count);

    for (std::uint32_t root = 1U; root <= node_count; ++root) {
        if (color[root] != 0U) {
            continue;
        }
        color[root] = 1U;
        stack.push_back(Frame{root, 0U});

        while (!stack.empty()) {
            Frame& frame = stack.back();
            const std::vector<const TypeReference*>& edges =
                adjacency[frame.node];
            if (frame.next < edges.size()) {
                const TypeReference* edge = edges[frame.next++];
                const std::uint32_t target = edge->target;
                if (color[target] == 0U) {
                    color[target] = 1U;
                    stack.push_back(Frame{target, 0U});
                } else if (color[target] == 1U) {
                    context.reject(ErrorCode::TypeCycle, edge->source_type,
                                   edge->offset,
                                   "high-risk type cycle reaches type ID " +
                                       std::to_string(target));
                }
            } else {
                color[frame.node] = 2U;
                stack.pop_back();
            }
        }
    }
}

} // namespace

bool Report::has(ErrorCode code) const noexcept {
    return std::any_of(findings.begin(), findings.end(),
                       [code](const Finding& finding) {
                           return finding.code == code;
                       });
}

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::TruncatedInput:
        return "TruncatedInput";
    case ErrorCode::InvalidMagic:
        return "InvalidMagic";
    case ErrorCode::UnsupportedVersion:
        return "UnsupportedVersion";
    case ErrorCode::HeaderTruncated:
        return "HeaderTruncated";
    case ErrorCode::SectionOrder:
        return "SectionOrder";
    case ErrorCode::SectionAlignment:
        return "SectionAlignment";
    case ErrorCode::SectionOutOfBounds:
        return "SectionOutOfBounds";
    case ErrorCode::SegmentOverflow:
        return "SegmentOverflow";
    case ErrorCode::InvalidSectionLength:
        return "InvalidSectionLength";
    case ErrorCode::TypeHeaderTruncated:
        return "TypeHeaderTruncated";
    case ErrorCode::InvalidTypeKind:
        return "InvalidTypeKind";
    case ErrorCode::VlenArithmeticOverflow:
        return "VlenArithmeticOverflow";
    case ErrorCode::TypeDataOutOfBounds:
        return "TypeDataOutOfBounds";
    case ErrorCode::InvalidTypePadding:
        return "InvalidTypePadding";
    case ErrorCode::ResidualBytes:
        return "ResidualBytes";
    case ErrorCode::TypeIdOutOfRange:
        return "TypeIdOutOfRange";
    case ErrorCode::TypeCycle:
        return "TypeCycle";
    case ErrorCode::StringOffsetOutOfRange:
        return "StringOffsetOutOfRange";
    case ErrorCode::StringMissingTerminator:
        return "StringMissingTerminator";
    case ErrorCode::StringTableMissingTerminator:
        return "StringTableMissingTerminator";
    }
    return "Unknown";
}

Report check(const void* data, std::size_t size) {
    Report report;
    if (data == nullptr && size != 0U) {
        report.findings.push_back(
            Finding{ErrorCode::TruncatedInput, 0, 0,
                    "input pointer is null while size is nonzero"});
        return report;
    }

    ParseContext context;
    context.view.data = static_cast<const std::uint8_t*>(data);
    context.view.size = size;
    context.report = &report;

    if (!read_header(context)) {
        return report;
    }
    if (!parse_type_section(context)) {
        return report;
    }
    if (!validate_sections_and_ids(context)) {
        return report;
    }
    if (!validate_strings(context)) {
        return report;
    }
    find_cycles(context);
    return report;
}

Report check(const std::vector<std::uint8_t>& data) {
    return check(data.data(), data.size());
}

} // namespace ctfcheck
