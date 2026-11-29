#include "btf_audit.h"

#include <algorithm>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace btf_audit {
namespace {

constexpr std::uint32_t kMagic = 0xEB9Fu;
constexpr std::uint32_t kHeaderSize = 24U;
constexpr std::uint32_t kTypeHeaderSize = 12U;
constexpr std::uint64_t kPointerBits = 64U;

constexpr std::uint8_t kInt = 1U;
constexpr std::uint8_t kPtr = 2U;
constexpr std::uint8_t kArray = 3U;
constexpr std::uint8_t kStruct = 4U;
constexpr std::uint8_t kUnion = 5U;
constexpr std::uint8_t kEnum = 6U;
constexpr std::uint8_t kFwd = 7U;
constexpr std::uint8_t kTypedef = 8U;
constexpr std::uint8_t kVolatile = 9U;
constexpr std::uint8_t kConst = 10U;
constexpr std::uint8_t kRestrict = 11U;
constexpr std::uint8_t kFunc = 12U;
constexpr std::uint8_t kFuncProto = 13U;
constexpr std::uint8_t kVar = 14U;
constexpr std::uint8_t kDatasec = 15U;
constexpr std::uint8_t kFloat = 16U;
constexpr std::uint8_t kDeclTag = 17U;
constexpr std::uint8_t kTypeTag = 18U;
constexpr std::uint8_t kEnum64 = 19U;

std::uint16_t read_u16(const std::uint8_t* data) noexcept
{
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(data[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[1]) << 8U));
}

std::uint32_t read_u32(const std::uint8_t* data) noexcept
{
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8U) |
           (static_cast<std::uint32_t>(data[2]) << 16U) |
           (static_cast<std::uint32_t>(data[3]) << 24U);
}

bool kind_allows_kflag(std::uint8_t kind) noexcept
{
    return kind == kStruct || kind == kUnion || kind == kEnum ||
           kind == kEnum64;
}

std::uint64_t type_payload_size(std::uint8_t kind, std::uint32_t vlen) noexcept
{
    switch (kind) {
    case kInt:
        return 4U;
    case kArray:
        return 12U;
    case kStruct:
    case kUnion:
        return static_cast<std::uint64_t>(vlen) * 12U;
    case kEnum:
        return static_cast<std::uint64_t>(vlen) * 8U;
    case kFuncProto:
        return static_cast<std::uint64_t>(vlen) * 8U;
    case kDatasec:
        return static_cast<std::uint64_t>(vlen) * 12U;
    case kDeclTag:
        return 4U;
    case kEnum64:
        return static_cast<std::uint64_t>(vlen) * 12U;
    case kPtr:
    case kFwd:
    case kTypedef:
    case kVolatile:
    case kConst:
    case kRestrict:
    case kFunc:
    case kVar:
    case kFloat:
    case kTypeTag:
        return 0U;
    default:
        return 0U;
    }
}

struct TypeRecord {
    std::uint32_t name_off = 0;
    std::uint32_t size_or_type = 0;
    std::uint32_t raw_off = 0;
    std::uint32_t vlen = 0;
    std::uint8_t kind = 0;
    bool kflag = false;
};

struct SizeInfo {
    bool known = false;
    std::uint64_t bits = 0;
};

struct Interval {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
};

class Validator {
public:
    Validator(const std::uint8_t* image, std::size_t image_size) noexcept
        : image_(image), image_size_(static_cast<std::uint64_t>(image_size))
    {
    }

    AuditResult run()
    {
        if (!validate_header() || !parse_types() ||
            !validate_type_references() || !detect_value_cycles() ||
            !compute_sizes() || !validate_layouts()) {
            return result_;
        }
        result_.type_count = type_count();
        return result_;
    }

private:
    bool fail(Status status, std::uint64_t offset, const char* message)
    {
        if (result_.status == Status::Ok) {
            const std::uint64_t max_size =
                static_cast<std::uint64_t>(
                    std::numeric_limits<std::size_t>::max());
            result_.status = status;
            result_.error_offset =
                offset > max_size ? std::numeric_limits<std::size_t>::max()
                                  : static_cast<std::size_t>(offset);
            result_.message = message;
        }
        return false;
    }

    std::uint32_t type_count() const noexcept
    {
        return static_cast<std::uint32_t>(types_.size() - 1U);
    }

    std::uint64_t type_abs(const TypeRecord& type) const noexcept
    {
        return type_start_ + static_cast<std::uint64_t>(type.raw_off);
    }

    std::uint64_t payload_abs(const TypeRecord& type) const noexcept
    {
        return type_abs(type) + kTypeHeaderSize;
    }

    bool validate_header()
    {
        if (image_ == nullptr) {
            return fail(Status::InvalidArgument, 0U, "null image");
        }
        if (image_size_ < kHeaderSize) {
            return fail(Status::ImageTooSmall, 0U, "image is smaller than 24 bytes");
        }
        if (read_u16(image_) != kMagic) {
            return fail(Status::BadMagic, 0U, "invalid BTF magic");
        }
        if (image_[2] != 1U) {
            return fail(Status::UnsupportedVersion, 2U, "unsupported BTF version");
        }
        if (image_[3] != 0U) {
            return fail(Status::NonZeroFlags, 3U, "BTF flags must be zero");
        }

        hdr_len_ = read_u32(image_ + 4U);
        type_off_ = read_u32(image_ + 8U);
        type_len_ = read_u32(image_ + 12U);
        str_off_ = read_u32(image_ + 16U);
        str_len_ = read_u32(image_ + 20U);

        if (hdr_len_ < kHeaderSize) {
            return fail(Status::InvalidHeaderLength, 4U,
                        "hdr_len must be at least 24");
        }
        if (static_cast<std::uint64_t>(hdr_len_) > image_size_) {
            return fail(Status::SectionOutOfBounds, 4U,
                        "header extends beyond the image");
        }
        if ((type_off_ & 3U) != 0U) {
            return fail(Status::MisalignedSection, 8U,
                        "type_off is not 4-byte aligned");
        }
        if ((str_off_ & 3U) != 0U) {
            return fail(Status::MisalignedSection, 16U,
                        "str_off is not 4-byte aligned");
        }

        type_start_ = static_cast<std::uint64_t>(hdr_len_) +
                      static_cast<std::uint64_t>(type_off_);
        type_end_ = type_start_ + static_cast<std::uint64_t>(type_len_);
        str_start_ = static_cast<std::uint64_t>(hdr_len_) +
                     static_cast<std::uint64_t>(str_off_);
        str_end_ = str_start_ + static_cast<std::uint64_t>(str_len_);

        if (type_end_ > image_size_) {
            return fail(Status::SectionOutOfBounds, type_start_,
                        "type section extends beyond the image");
        }
        if (str_end_ > image_size_) {
            return fail(Status::SectionOutOfBounds, str_start_,
                        "string section extends beyond the image");
        }
        if (type_len_ != 0U && str_len_ != 0U && type_start_ < str_end_ &&
            str_start_ < type_end_) {
            return fail(Status::SectionOverlap, std::max(type_start_, str_start_),
                        "type and string sections overlap");
        }
        if (str_len_ == 0U) {
            return fail(Status::EmptyStringTable, str_start_,
                        "string table is empty");
        }

        const std::uint8_t* strings =
            image_ + static_cast<std::size_t>(str_start_);
        if (strings[0] != 0U ||
            strings[static_cast<std::size_t>(str_len_ - 1U)] != 0U) {
            return fail(Status::MissingStringTerminator, str_start_,
                        "string table must start and end with NUL");
        }
        return true;
    }

    bool validate_type_name(std::uint32_t name_off, std::uint64_t offset)
    {
        if (name_off >= str_len_) {
            return fail(Status::InvalidStringOffset, offset,
                        "name_off is outside the string table");
        }
        return true;
    }

    bool validate_vlen(std::uint8_t kind, std::uint32_t vlen,
                       std::uint64_t offset)
    {
        bool must_be_zero = false;
        switch (kind) {
        case kInt:
        case kPtr:
        case kArray:
        case kFwd:
        case kTypedef:
        case kVolatile:
        case kConst:
        case kRestrict:
        case kDeclTag:
        case kTypeTag:
        case kFloat:
            must_be_zero = true;
            break;
        case kFunc:
        case kVar:
            if (vlen > 2U) {
                return fail(Status::InvalidTypePayload, offset,
                            "linkage value is outside the BTF ABI range");
            }
            break;
        case kStruct:
        case kUnion:
        case kEnum:
        case kFuncProto:
        case kDatasec:
        case kEnum64:
            break;
        default:
            return fail(Status::UnsupportedTypeKind, offset,
                        "unsupported BTF kind");
        }

        if (must_be_zero && vlen != 0U) {
            return fail(Status::InvalidTypePayload, offset,
                        "vlen must be zero for this BTF kind");
        }
        return true;
    }

    bool parse_types()
    {
        types_.clear();
        types_.push_back(TypeRecord{});

        const std::uint64_t type_section_len =
            static_cast<std::uint64_t>(type_len_);
        std::uint64_t position = 0U;
        while (position < type_section_len) {
            const std::uint64_t remaining = type_section_len - position;
            const std::uint64_t absolute = type_start_ + position;
            if (remaining < kTypeHeaderSize) {
                return fail(Status::TruncatedType, absolute,
                            "incomplete btf_type header");
            }

            const std::uint8_t* header =
                image_ + static_cast<std::size_t>(absolute);
            const std::uint32_t name_off = read_u32(header);
            const std::uint32_t info = read_u32(header + 4U);
            const std::uint32_t size_or_type = read_u32(header + 8U);
            const std::uint32_t kind_bits = (info >> 24U) & 0x1FU;
            const std::uint8_t kind = static_cast<std::uint8_t>(kind_bits);
            const std::uint32_t vlen = info & 0xFFFFU;
            const bool kflag = (info & 0x80000000U) != 0U;

            if (kind == 0U || kind > kEnum64) {
                return fail(Status::UnsupportedTypeKind, absolute,
                            "unsupported BTF kind");
            }
            if ((info & 0x60FF0000U) != 0U) {
                return fail(Status::ReservedInfoBits, absolute,
                            "reserved info bits must be zero");
            }
            if (kflag && !kind_allows_kflag(kind)) {
                return fail(Status::ReservedInfoBits, absolute,
                            "kflag is not valid for this BTF kind");
            }
            if (!validate_type_name(name_off, absolute) ||
                !validate_vlen(kind, vlen, absolute)) {
                return false;
            }

            const std::uint64_t payload_len =
                type_payload_size(kind, vlen);
            if (payload_len > remaining - kTypeHeaderSize) {
                return fail(Status::TruncatedTypePayload, absolute,
                            "type payload is truncated");
            }

            TypeRecord record;
            record.name_off = name_off;
            record.size_or_type = size_or_type;
            record.raw_off = static_cast<std::uint32_t>(position);
            record.vlen = vlen;
            record.kind = kind;
            record.kflag = kflag;
            types_.push_back(record);

            position += kTypeHeaderSize + payload_len;
        }
        return true;
    }

    bool check_reference(std::uint32_t type_id, bool allow_void,
                         std::uint64_t offset)
    {
        if (type_id > type_count()) {
            return fail(Status::InvalidTypeReference, offset,
                        "type_id is outside [0, N]");
        }
        if (type_id == 0U && !allow_void) {
            return fail(Status::VoidTypeReference, offset,
                        "void is not valid for this type reference");
        }
        return true;
    }

    bool validate_type_references()
    {
        for (std::uint32_t id = 1U; id <= type_count(); ++id) {
            const TypeRecord& type = types_[id];
            const std::uint64_t base = payload_abs(type);

            switch (type.kind) {
            case kInt: {
                const std::uint32_t int_data = read_u32(
                    image_ + static_cast<std::size_t>(base));
                const std::uint32_t nr_bits = int_data & 0xFFU;
                const std::uint32_t bits_offset = (int_data >> 16U) & 0xFFU;
                const std::uint64_t storage_bits =
                    static_cast<std::uint64_t>(type.size_or_type) * 8U;
                if (nr_bits == 0U || nr_bits > 128U) {
                    return fail(Status::InvalidIntBits, base,
                                "INT nr_bits must be in [1, 128]");
                }
                if (static_cast<std::uint64_t>(bits_offset) +
                        static_cast<std::uint64_t>(nr_bits) >
                    storage_bits) {
                    return fail(Status::IntegerBitOverflow, base,
                                "INT bit range exceeds its storage size");
                }
                break;
            }
            case kPtr:
                if (!check_reference(type.size_or_type, true,
                                     type_abs(type))) {
                    return false;
                }
                break;
            case kArray:
                if (!check_reference(
                        read_u32(image_ + static_cast<std::size_t>(base)),
                        false, base) ||
                    !check_reference(
                        read_u32(image_ + static_cast<std::size_t>(base + 4U)),
                        false, base + 4U)) {
                    return false;
                }
                break;
            case kStruct:
            case kUnion:
                for (std::uint32_t index = 0U; index < type.vlen; ++index) {
                    const std::uint64_t member =
                        base + static_cast<std::uint64_t>(index) * 12U;
                    if (!validate_type_name(
                            read_u32(image_ + static_cast<std::size_t>(member)),
                            member)) {
                        return false;
                    }
                    if (!check_reference(
                            read_u32(image_ +
                                     static_cast<std::size_t>(member + 4U)),
                            false, member + 4U)) {
                        return false;
                    }
                }
                break;
            case kEnum:
                for (std::uint32_t index = 0U; index < type.vlen; ++index) {
                    const std::uint64_t member =
                        base + static_cast<std::uint64_t>(index) * 8U;
                    if (!validate_type_name(
                            read_u32(image_ + static_cast<std::size_t>(member)),
                            member)) {
                        return false;
                    }
                }
                break;
            case kFwd:
                break;
            case kTypedef:
            case kVolatile:
            case kConst:
            case kRestrict:
            case kDeclTag:
            case kTypeTag:
                if (!check_reference(type.size_or_type, false,
                                     type_abs(type))) {
                    return false;
                }
                break;
            case kFunc:
                if (!check_reference(type.size_or_type, false,
                                     type_abs(type))) {
                    return false;
                }
                break;
            case kFuncProto:
                if (!check_reference(type.size_or_type, true,
                                     type_abs(type))) {
                    return false;
                }
                for (std::uint32_t index = 0U; index < type.vlen; ++index) {
                    const std::uint64_t parameter =
                        base + static_cast<std::uint64_t>(index) * 8U;
                    if (!validate_type_name(
                            read_u32(
                                image_ +
                                static_cast<std::size_t>(parameter)),
                            parameter)) {
                        return false;
                    }
                    if (!check_reference(
                            read_u32(image_ + static_cast<std::size_t>(
                                                   parameter + 4U)),
                            false, parameter + 4U)) {
                        return false;
                    }
                }
                break;
            case kVar:
                if (!check_reference(type.size_or_type, false,
                                     type_abs(type))) {
                    return false;
                }
                break;
            case kDatasec:
                for (std::uint32_t index = 0U; index < type.vlen; ++index) {
                    const std::uint64_t secinfo =
                        base + static_cast<std::uint64_t>(index) * 12U;
                    if (!check_reference(
                            read_u32(
                                image_ + static_cast<std::size_t>(secinfo)),
                            false, secinfo)) {
                        return false;
                    }
                }
                break;
            case kFloat:
                break;
            case kEnum64:
                for (std::uint32_t index = 0U; index < type.vlen; ++index) {
                    const std::uint64_t member =
                        base + static_cast<std::uint64_t>(index) * 12U;
                    if (!validate_type_name(
                            read_u32(image_ + static_cast<std::size_t>(member)),
                            member)) {
                        return false;
                    }
                }
                break;
            default:
                return fail(Status::UnsupportedTypeKind, type_abs(type),
                            "unsupported BTF kind");
            }
        }
        return true;
    }

    std::uint32_t value_edge_count(const TypeRecord& type) const noexcept
    {
        switch (type.kind) {
        case kArray:
            return 2U;
        case kStruct:
        case kUnion:
        case kDatasec:
            return type.vlen;
        case kTypedef:
        case kVolatile:
        case kConst:
        case kRestrict:
        case kDeclTag:
        case kTypeTag:
        case kFunc:
        case kVar:
            return 1U;
        case kFuncProto:
            return 1U + type.vlen;
        default:
            return 0U;
        }
    }

    std::uint32_t value_edge_at(const TypeRecord& type,
                                std::uint32_t index) const noexcept
    {
        const std::uint64_t base = payload_abs(type);
        switch (type.kind) {
        case kArray:
            return read_u32(image_ + static_cast<std::size_t>(
                                         base + static_cast<std::uint64_t>(
                                                    index) * 4U));
        case kStruct:
        case kUnion:
            return read_u32(image_ + static_cast<std::size_t>(
                                         base + static_cast<std::uint64_t>(
                                                    index) * 12U +
                                         4U));
        case kDatasec:
            return read_u32(image_ + static_cast<std::size_t>(
                                         base + static_cast<std::uint64_t>(
                                                    index) * 12U));
        case kFuncProto:
            if (index == 0U) {
                return type.size_or_type;
            }
            return read_u32(image_ + static_cast<std::size_t>(
                                         base +
                                         static_cast<std::uint64_t>(index - 1U) *
                                             8U +
                                         4U));
        case kTypedef:
        case kVolatile:
        case kConst:
        case kRestrict:
        case kDeclTag:
        case kTypeTag:
        case kFunc:
        case kVar:
            return type.size_or_type;
        default:
            return 0U;
        }
    }

    bool detect_value_cycles()
    {
        struct Frame {
            std::uint32_t type_id = 0;
            std::uint32_t next_edge = 0;
        };

        const std::uint32_t count = type_count();
        std::vector<std::uint8_t> color(
            static_cast<std::size_t>(count) + 1U, 0U);
        std::vector<std::uint32_t> postorder;
        postorder.reserve(count);
        std::vector<Frame> stack;

        for (std::uint32_t start = 1U; start <= count; ++start) {
            if (color[start] != 0U) {
                continue;
            }

            color[start] = 1U;
            stack.push_back(Frame{start, 0U});
            while (!stack.empty()) {
                Frame& frame = stack.back();
                const TypeRecord& type = types_[frame.type_id];
                const std::uint32_t edge_count = value_edge_count(type);

                if (frame.next_edge < edge_count) {
                    const std::uint32_t edge_index = frame.next_edge;
                    ++frame.next_edge;
                    const std::uint32_t child =
                        value_edge_at(type, edge_index);
                    if (child == 0U) {
                        continue;
                    }
                    if (child > count) {
                        return fail(Status::InvalidTypeReference,
                                    type_abs(type),
                                    "type_id is outside [0, N]");
                    }
                    if (color[child] == 1U) {
                        return fail(Status::ValueDependencyCycle,
                                    type_abs(type),
                                    "non-pointer value dependency cycle");
                    }
                    if (color[child] == 0U) {
                        color[child] = 1U;
                        stack.push_back(Frame{child, 0U});
                    }
                    continue;
                }

                color[frame.type_id] = 2U;
                postorder.push_back(frame.type_id);
                stack.pop_back();
            }
        }

        postorder_ = std::move(postorder);
        return true;
    }

    bool compute_sizes()
    {
        const std::uint32_t count = type_count();
        sizes_.assign(static_cast<std::size_t>(count) + 1U, SizeInfo{});
        sizes_[0] = SizeInfo{true, 0U};

        for (const std::uint32_t id : postorder_) {
            const TypeRecord& type = types_[id];
            const std::uint64_t base = payload_abs(type);
            SizeInfo info;

            switch (type.kind) {
            case kInt:
            case kStruct:
            case kUnion:
            case kEnum:
            case kDatasec:
            case kFloat:
            case kEnum64:
                info.known = true;
                info.bits =
                    static_cast<std::uint64_t>(type.size_or_type) * 8U;
                break;
            case kPtr:
                info.known = true;
                info.bits = kPointerBits;
                break;
            case kArray: {
                const std::uint32_t element_id =
                    read_u32(image_ + static_cast<std::size_t>(base));
                const std::uint32_t element_count =
                    read_u32(image_ + static_cast<std::size_t>(base + 8U));
                if (element_id == 0U || element_id > count) {
                    return fail(Status::InvalidTypeReference, base,
                                "array element type is invalid");
                }
                if (!sizes_[element_id].known) {
                    return fail(Status::UnsizedType, base,
                                "array element type has no known size");
                }
                const std::uint64_t element_bits = sizes_[element_id].bits;
                if (element_count != 0U &&
                    element_bits >
                        std::numeric_limits<std::uint64_t>::max() /
                            static_cast<std::uint64_t>(element_count)) {
                    return fail(Status::SizeOverflow, base + 8U,
                                "array nelems * element size overflows");
                }
                info.known = true;
                info.bits = element_bits *
                            static_cast<std::uint64_t>(element_count);
                break;
            }
            case kFwd:
            case kFunc:
            case kFuncProto:
            case kVar:
                break;
            case kTypedef:
            case kVolatile:
            case kConst:
            case kRestrict:
            case kDeclTag:
            case kTypeTag: {
                const std::uint32_t target = type.size_or_type;
                if (target <= count && sizes_[target].known) {
                    info = sizes_[target];
                }
                break;
            }
            default:
                return fail(Status::UnsupportedTypeKind, type_abs(type),
                            "unsupported BTF kind");
            }
            sizes_[id] = info;
        }
        return true;
    }

    bool validate_layouts()
    {
        for (std::uint32_t id = 1U; id <= type_count(); ++id) {
            const TypeRecord& type = types_[id];
            if (type.kind != kStruct && type.kind != kUnion) {
                continue;
            }

            const std::uint64_t storage_bits =
                static_cast<std::uint64_t>(type.size_or_type) * 8U;
            const std::uint64_t base = payload_abs(type);
            std::uint64_t previous_offset = 0U;
            std::uint64_t previous_end = 0U;

            for (std::uint32_t index = 0U; index < type.vlen; ++index) {
                const std::uint64_t member =
                    base + static_cast<std::uint64_t>(index) * 12U;
                const std::uint32_t member_type =
                    read_u32(image_ +
                             static_cast<std::size_t>(member + 4U));
                if (member_type == 0U || member_type > type_count()) {
                    return fail(Status::InvalidTypeReference, member + 4U,
                                "struct member type is invalid");
                }
                if (!sizes_[member_type].known) {
                    return fail(Status::UnsizedType, member + 4U,
                                "struct member type has no known size");
                }

                const std::uint32_t encoded_offset =
                    read_u32(image_ +
                             static_cast<std::size_t>(member + 8U));
                std::uint64_t bit_offset = 0U;
                std::uint32_t bitfield_size = 0U;
                if (type.kflag) {
                    bit_offset = static_cast<std::uint64_t>(
                        encoded_offset & 0x00FFFFFFU);
                    bitfield_size = encoded_offset >> 24U;
                } else {
                    bit_offset =
                        static_cast<std::uint64_t>(encoded_offset);
                }

                const std::uint64_t member_bits =
                    sizes_[member_type].bits;
                std::uint64_t effective_bits = member_bits;
                if (bitfield_size != 0U) {
                    if (static_cast<std::uint64_t>(bitfield_size) >
                        member_bits) {
                        return fail(Status::StructLayoutError, member + 8U,
                                    "bitfield is wider than its member type");
                    }
                    effective_bits =
                        static_cast<std::uint64_t>(bitfield_size);
                }

                const std::uint64_t member_end =
                    bit_offset + effective_bits;
                if (member_end < bit_offset || member_end > storage_bits) {
                    return fail(Status::StructLayoutError, member + 8U,
                                "struct member exceeds the structure size");
                }

                if (type.kind == kStruct) {
                    if (bit_offset < previous_offset ||
                        (index != 0U && bit_offset < previous_end)) {
                        return fail(
                            Status::StructLayoutError, member + 8U,
                            "struct members overlap or are not monotonic");
                    }
                }
                previous_offset = bit_offset;
                previous_end = member_end;
            }
        }

        for (std::uint32_t id = 1U; id <= type_count(); ++id) {
            const TypeRecord& type = types_[id];
            if (type.kind != kDatasec) {
                continue;
            }

            const std::uint64_t section_size =
                static_cast<std::uint64_t>(type.size_or_type);
            const std::uint64_t base = payload_abs(type);
            std::vector<Interval> intervals;
            intervals.reserve(type.vlen);

            for (std::uint32_t index = 0U; index < type.vlen; ++index) {
                const std::uint64_t secinfo =
                    base + static_cast<std::uint64_t>(index) * 12U;
                const std::uint64_t variable_offset =
                    static_cast<std::uint64_t>(read_u32(
                        image_ + static_cast<std::size_t>(secinfo + 4U)));
                const std::uint64_t variable_size =
                    static_cast<std::uint64_t>(read_u32(
                        image_ + static_cast<std::size_t>(secinfo + 8U)));
                const std::uint64_t variable_end =
                    variable_offset + variable_size;
                if (variable_end < variable_offset ||
                    variable_end > section_size) {
                    return fail(Status::DatasecBounds, secinfo,
                                "DATASEC variable is outside the section");
                }
                if (variable_offset != variable_end) {
                    intervals.push_back(
                        Interval{variable_offset, variable_end});
                }
            }

            std::sort(intervals.begin(), intervals.end(),
                      [](const Interval& left, const Interval& right) {
                          if (left.begin != right.begin) {
                              return left.begin < right.begin;
                          }
                          return left.end < right.end;
                      });
            for (std::size_t index = 1U; index < intervals.size(); ++index) {
                if (intervals[index].begin < intervals[index - 1U].end) {
                    return fail(Status::DatasecOverlap, base,
                                "DATASEC variable intervals overlap");
                }
            }
        }
        return true;
    }

    const std::uint8_t* image_ = nullptr;
    std::uint64_t image_size_ = 0U;
    std::uint32_t hdr_len_ = 0U;
    std::uint32_t type_off_ = 0U;
    std::uint32_t type_len_ = 0U;
    std::uint32_t str_off_ = 0U;
    std::uint32_t str_len_ = 0U;
    std::uint64_t type_start_ = 0U;
    std::uint64_t type_end_ = 0U;
    std::uint64_t str_start_ = 0U;
    std::uint64_t str_end_ = 0U;
    std::vector<TypeRecord> types_;
    std::vector<std::uint32_t> postorder_;
    std::vector<SizeInfo> sizes_;
    AuditResult result_;
};

}  // namespace

const char* status_name(Status status) noexcept
{
    switch (status) {
    case Status::Ok:
        return "Ok";
    case Status::InvalidArgument:
        return "InvalidArgument";
    case Status::ImageTooSmall:
        return "ImageTooSmall";
    case Status::BadMagic:
        return "BadMagic";
    case Status::UnsupportedVersion:
        return "UnsupportedVersion";
    case Status::NonZeroFlags:
        return "NonZeroFlags";
    case Status::InvalidHeaderLength:
        return "InvalidHeaderLength";
    case Status::MisalignedSection:
        return "MisalignedSection";
    case Status::SectionOutOfBounds:
        return "SectionOutOfBounds";
    case Status::SectionOverlap:
        return "SectionOverlap";
    case Status::EmptyStringTable:
        return "EmptyStringTable";
    case Status::MissingStringTerminator:
        return "MissingStringTerminator";
    case Status::InvalidStringOffset:
        return "InvalidStringOffset";
    case Status::TruncatedType:
        return "TruncatedType";
    case Status::TruncatedTypePayload:
        return "TruncatedTypePayload";
    case Status::UnsupportedTypeKind:
        return "UnsupportedTypeKind";
    case Status::ReservedInfoBits:
        return "ReservedInfoBits";
    case Status::InvalidTypePayload:
        return "InvalidTypePayload";
    case Status::InvalidTypeReference:
        return "InvalidTypeReference";
    case Status::VoidTypeReference:
        return "VoidTypeReference";
    case Status::InvalidIntBits:
        return "InvalidIntBits";
    case Status::IntegerBitOverflow:
        return "IntegerBitOverflow";
    case Status::ValueDependencyCycle:
        return "ValueDependencyCycle";
    case Status::UnsizedType:
        return "UnsizedType";
    case Status::SizeOverflow:
        return "SizeOverflow";
    case Status::StructLayoutError:
        return "StructLayoutError";
    case Status::DatasecOverlap:
        return "DatasecOverlap";
    case Status::DatasecBounds:
        return "DatasecBounds";
    }
    return "Unknown";
}

AuditResult audit(const std::uint8_t* image, std::size_t image_size)
{
    if (image == nullptr && image_size != 0U) {
        AuditResult result;
        result.status = Status::InvalidArgument;
        result.message = "null image with non-zero size";
        return result;
    }
    Validator validator(image, image_size);
    return validator.run();
}

}  // namespace btf_audit
