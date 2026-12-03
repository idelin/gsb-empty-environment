#include "fb_verify/fb_verify.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>

namespace fb_verify {

const char* fb_error_code_name(FbErrorCode code) noexcept {
    switch (code) {
    case FbErrorCode::None:
        return "None";
    case FbErrorCode::InvalidArgument:
        return "InvalidArgument";
    case FbErrorCode::InvalidSchema:
        return "InvalidSchema";
    case FbErrorCode::BufferTooSmall:
        return "BufferTooSmall";
    case FbErrorCode::FileIdentifierMismatch:
        return "FileIdentifierMismatch";
    case FbErrorCode::RootOffsetOutOfRange:
        return "RootOffsetOutOfRange";
    case FbErrorCode::RootOffsetMisaligned:
        return "RootOffsetMisaligned";
    case FbErrorCode::TableOutOfRange:
        return "TableOutOfRange";
    case FbErrorCode::TableMisaligned:
        return "TableMisaligned";
    case FbErrorCode::VtableOffsetUnderflow:
        return "VtableOffsetUnderflow";
    case FbErrorCode::VtableMisaligned:
        return "VtableMisaligned";
    case FbErrorCode::VtableOutOfRange:
        return "VtableOutOfRange";
    case FbErrorCode::InvalidVtableSize:
        return "InvalidVtableSize";
    case FbErrorCode::InvalidTableInlineSize:
        return "InvalidTableInlineSize";
    case FbErrorCode::FieldOffsetOutOfRange:
        return "FieldOffsetOutOfRange";
    case FbErrorCode::FieldOutOfRange:
        return "FieldOutOfRange";
    case FbErrorCode::FieldMisaligned:
        return "FieldMisaligned";
    case FbErrorCode::ReferenceOutOfRange:
        return "ReferenceOutOfRange";
    case FbErrorCode::ReferenceMisaligned:
        return "ReferenceMisaligned";
    case FbErrorCode::StringOutOfRange:
        return "StringOutOfRange";
    case FbErrorCode::StringMisaligned:
        return "StringMisaligned";
    case FbErrorCode::StringMissingTerminator:
        return "StringMissingTerminator";
    case FbErrorCode::VectorOutOfRange:
        return "VectorOutOfRange";
    case FbErrorCode::VectorMisaligned:
        return "VectorMisaligned";
    case FbErrorCode::VectorSizeOverflow:
        return "VectorSizeOverflow";
    case FbErrorCode::CyclicReference:
        return "CyclicReference";
    case FbErrorCode::DepthLimitExceeded:
        return "DepthLimitExceeded";
    case FbErrorCode::NodeBudgetExceeded:
        return "NodeBudgetExceeded";
    case FbErrorCode::ByteBudgetExceeded:
        return "ByteBudgetExceeded";
    case FbErrorCode::UnionMismatch:
        return "UnionMismatch";
    case FbErrorCode::UnionTypeOutOfRange:
        return "UnionTypeOutOfRange";
    }
    return "Unknown";
}

namespace {

using u64 = std::uint64_t;

bool checked_add(u64 lhs, u64 rhs, u64& out) noexcept {
    if (rhs > std::numeric_limits<u64>::max() - lhs) {
        return false;
    }
    out = lhs + rhs;
    return true;
}

bool checked_mul(u64 lhs, u64 rhs, u64& out) noexcept {
    if (lhs != 0 && rhs > std::numeric_limits<u64>::max() / lhs) {
        return false;
    }
    out = lhs * rhs;
    return true;
}

bool is_power_of_two(u64 value) noexcept {
    return value != 0 && (value & (value - 1)) == 0;
}

struct Layout {
    u64 size = 0;
    u64 alignment = 1;
};

bool scalar_layout(FbScalarType scalar, Layout& layout) noexcept {
    switch (scalar) {
    case FbScalarType::Int8:
    case FbScalarType::UInt8:
    case FbScalarType::Bool:
        layout = Layout{1, 1};
        return true;
    case FbScalarType::Int16:
    case FbScalarType::UInt16:
        layout = Layout{2, 2};
        return true;
    case FbScalarType::Int32:
    case FbScalarType::UInt32:
    case FbScalarType::Float32:
        layout = Layout{4, 4};
        return true;
    case FbScalarType::Int64:
    case FbScalarType::UInt64:
    case FbScalarType::Float64:
        layout = Layout{8, 8};
        return true;
    }
    return false;
}

class Verifier {
public:
    Verifier(const std::uint8_t* data, std::size_t size, const FbSchema& schema,
             const FbVerifyPolicy& policy)
        : data_(data), size_(static_cast<u64>(size)), schema_(schema), policy_(policy) {}

    FbVerificationResult run() {
        if (data_ == nullptr) {
            fail(FbErrorCode::InvalidArgument, 0, "buffer pointer is null");
            return std::move(result_);
        }
        if (!validate_schema()) {
            return std::move(result_);
        }
        if (size_ < 8) {
            fail(FbErrorCode::BufferTooSmall, size_,
                 "buffer must contain a root offset and a four-byte table header");
            return std::move(result_);
        }
        if (schema_.has_file_identifier) {
            for (u64 index = 0; index < 4; ++index) {
                if (data_[4 + index] != schema_.file_identifier[index]) {
                    fail(FbErrorCode::FileIdentifierMismatch, 4,
                         "file identifier does not match the schema");
                    return std::move(result_);
                }
            }
        }

        std::uint32_t root_offset = 0;
        if (!read_u32(0, root_offset)) {
            fail(FbErrorCode::RootOffsetOutOfRange, 0, "cannot read root offset");
            return std::move(result_);
        }
        const u64 root = static_cast<u64>(root_offset);
        if (root < 4 || root > size_ - 4) {
            fail(FbErrorCode::RootOffsetOutOfRange, 0,
                 "root offset is outside [4, buffer_size - 4]");
            return std::move(result_);
        }
        if ((root & 3U) != 0) {
            fail(FbErrorCode::RootOffsetMisaligned, 0,
                 "root table offset is not four-byte aligned");
            return std::move(result_);
        }
        if (!verify_table(root, schema_.root_table, 0)) {
            return std::move(result_);
        }
        return std::move(result_);
    }

private:
    bool fail(FbErrorCode code, u64 offset, std::string detail) {
        if (!failed_) {
            FbFinding finding;
            finding.code = code;
            finding.offset = offset;
            finding.message = std::move(detail);
            result_.findings.push_back(std::move(finding));
            failed_ = true;
        }
        return false;
    }

    bool read_u16(u64 offset, std::uint16_t& value) const noexcept {
        if (offset > size_ || size_ - offset < 2) {
            return false;
        }
        const u64 p = static_cast<u64>(offset);
        value = static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(data_[p]) |
            static_cast<std::uint16_t>(static_cast<std::uint16_t>(data_[p + 1]) << 8));
        return true;
    }

    bool read_u32(u64 offset, std::uint32_t& value) const noexcept {
        if (offset > size_ || size_ - offset < 4) {
            return false;
        }
        const u64 p = offset;
        value = static_cast<std::uint32_t>(data_[p]) |
                (static_cast<std::uint32_t>(data_[p + 1]) << 8U) |
                (static_cast<std::uint32_t>(data_[p + 2]) << 16U) |
                (static_cast<std::uint32_t>(data_[p + 3]) << 24U);
        return true;
    }

    bool read_soffset(u64 offset, std::int64_t& value) const noexcept {
        std::uint32_t raw = 0;
        if (!read_u32(offset, raw)) {
            return false;
        }
        if (raw <= 0x7fffffffU) {
            value = static_cast<std::int64_t>(raw);
        } else {
            value = static_cast<std::int64_t>(raw) - 0x100000000LL;
        }
        return true;
    }

    bool enter_node(u64 offset, std::uint32_t depth) {
        if (policy_.max_depth != 0 && depth > policy_.max_depth) {
            return fail(FbErrorCode::DepthLimitExceeded, offset,
                        "recursive verification exceeded the depth limit");
        }
        if (policy_.max_nodes != 0 && result_.stats.node_visits >= policy_.max_nodes) {
            return fail(FbErrorCode::NodeBudgetExceeded, offset,
                        "verification exceeded the node visit budget");
        }
        ++result_.stats.node_visits;
        if (depth > result_.stats.max_depth) {
            result_.stats.max_depth = depth;
        }
        return true;
    }

    bool charge_bytes(u64 amount, u64 offset) {
        if (policy_.max_verified_bytes != 0) {
            if (amount > policy_.max_verified_bytes ||
                result_.stats.bytes_verified >
                    policy_.max_verified_bytes - amount) {
                return fail(FbErrorCode::ByteBudgetExceeded, offset,
                            "verification exceeded the verified-byte budget");
            }
        }
        u64 next = 0;
        if (!checked_add(result_.stats.bytes_verified, amount, next)) {
            return fail(FbErrorCode::ByteBudgetExceeded, offset,
                        "verified-byte counter overflowed");
        }
        result_.stats.bytes_verified = next;
        return true;
    }

    bool validate_schema() {
        if (schema_.root_table >= schema_.tables.size()) {
            return fail(FbErrorCode::InvalidSchema, 0,
                        "root table index is outside the schema");
        }
        for (std::size_t index = 0; index < schema_.structs.size(); ++index) {
            const FbStruct& type = schema_.structs[index];
            if (type.size == 0 || !is_power_of_two(type.alignment) ||
                (type.size % type.alignment) != 0) {
                return fail(FbErrorCode::InvalidSchema, index,
                            "struct has an invalid size or alignment");
            }
        }
        for (std::size_t table_index = 0; table_index < schema_.tables.size();
             ++table_index) {
            const FbTable& table = schema_.tables[table_index];
            for (std::size_t field_index = 0; field_index < table.fields.size();
                 ++field_index) {
                const FbField& field = table.fields[field_index];
                Layout layout;
                if (!type_layout(field.type, layout)) {
                    return fail(FbErrorCode::InvalidSchema, field.slot,
                                "table field refers to an invalid schema type");
                }
            }
            for (std::size_t union_index = 0; union_index < table.unions.size();
                 ++union_index) {
                const FbUnion& union_type = table.unions[union_index];
                if (union_type.type_slot == union_type.value_slot) {
                    return fail(FbErrorCode::InvalidSchema, table_index,
                                "union type and value fields share one slot");
                }
                for (std::size_t variant_index = 0;
                     variant_index < union_type.variants.size(); ++variant_index) {
                    const FbUnionVariant& variant = union_type.variants[variant_index];
                    if (variant.tag == 0 || variant.table_index >= schema_.tables.size()) {
                        return fail(FbErrorCode::InvalidSchema, table_index,
                                    "union has an invalid tag or table index");
                    }
                    for (std::size_t other_index = 0; other_index < variant_index;
                         ++other_index) {
                        if (union_type.variants[other_index].tag == variant.tag) {
                            return fail(FbErrorCode::InvalidSchema, table_index,
                                        "union variant tags must be unique");
                        }
                    }
                }
            }
        }
        return true;
    }

    bool type_layout(const FbType& type, Layout& layout) const {
        switch (type.kind) {
        case FbTypeKind::Scalar:
            return scalar_layout(type.scalar, layout);
        case FbTypeKind::Struct:
            if (type.index >= schema_.structs.size()) {
                return false;
            }
            layout.size = schema_.structs[type.index].size;
            layout.alignment = schema_.structs[type.index].alignment;
            return layout.size != 0 && is_power_of_two(layout.alignment);
        case FbTypeKind::String:
            layout = Layout{4, 4};
            return true;
        case FbTypeKind::Table:
            if (type.index >= schema_.tables.size()) {
                return false;
            }
            layout = Layout{4, 4};
            return true;
        case FbTypeKind::Vector:
            layout = Layout{4, 4};
            return vector_element_layout(type.vector, layout);
        }
        return false;
    }

    bool vector_element_layout(const FbVectorType& element, Layout& layout) const {
        switch (element.element_kind) {
        case FbTypeKind::Scalar:
            return scalar_layout(element.element_scalar, layout);
        case FbTypeKind::Struct:
            if (element.element_index >= schema_.structs.size()) {
                return false;
            }
            layout.size = schema_.structs[element.element_index].size;
            layout.alignment = schema_.structs[element.element_index].alignment;
            return layout.size != 0 && is_power_of_two(layout.alignment);
        case FbTypeKind::String:
            layout = Layout{4, 4};
            return true;
        case FbTypeKind::Table:
            if (element.element_index >= schema_.tables.size()) {
                return false;
            }
            layout = Layout{4, 4};
            return true;
        case FbTypeKind::Vector:
            return false;
        }
        return false;
    }

    bool read_slot_offset(u64 vtable_pos, std::uint16_t vtable_size, std::uint16_t slot,
                          std::uint16_t& field_offset, bool& present, u64 table_pos) {
        field_offset = 0;
        present = false;
        const u64 entry_count = (static_cast<u64>(vtable_size) - 4) / 2;
        if (static_cast<u64>(slot) >= entry_count) {
            return true;
        }
        u64 entry = 0;
        if (!checked_add(vtable_pos, 4 + static_cast<u64>(slot) * 2, entry) ||
            entry > size_ || size_ - entry < 2) {
            return fail(FbErrorCode::VtableOutOfRange, table_pos,
                        "vtable slot entry is outside the buffer");
        }
        if (!read_u16(entry, field_offset)) {
            return fail(FbErrorCode::VtableOutOfRange, entry,
                        "cannot read vtable slot entry");
        }
        present = field_offset != 0;
        return true;
    }

    bool validate_known_field(u64 table_pos, std::uint16_t table_inline_size,
                              std::uint16_t field_offset, const Layout& layout,
                              u64& field_pos) {
        if (field_offset < 4) {
            return fail(FbErrorCode::FieldOffsetOutOfRange, table_pos + field_offset,
                        "non-zero field offset is smaller than the table header");
        }
        u64 field_end = 0;
        if (!checked_add(field_offset, layout.size, field_end) ||
            field_end > table_inline_size) {
            return fail(FbErrorCode::FieldOutOfRange, table_pos + field_offset,
                        "field extends beyond table_inline_size");
        }
        if (!checked_add(table_pos, field_offset, field_pos) || field_pos >= size_) {
            return fail(FbErrorCode::FieldOutOfRange, table_pos,
                        "field position is outside the buffer");
        }
        if (layout.alignment == 0 || !is_power_of_two(layout.alignment) ||
            (field_pos % layout.alignment) != 0) {
            return fail(FbErrorCode::FieldMisaligned, field_pos,
                        "field position does not satisfy natural alignment");
        }
        return true;
    }

    bool validate_field(u64 table_pos, std::uint16_t table_inline_size,
                        std::uint16_t vtable_size, u64 vtable_pos,
                        std::uint16_t slot, const Layout& layout, u64& field_pos,
                        bool& present) {
        std::uint16_t field_offset = 0;
        if (!read_slot_offset(vtable_pos, vtable_size, slot, field_offset, present,
                              table_pos)) {
            return false;
        }
        if (!present) {
            field_pos = 0;
            return true;
        }
        return validate_known_field(table_pos, table_inline_size, field_offset, layout,
                                    field_pos);
    }

    bool resolve_reference(u64 field_pos, u64& target) {
        std::uint32_t relative = 0;
        if (!read_u32(field_pos, relative)) {
            return fail(FbErrorCode::ReferenceOutOfRange, field_pos,
                        "cannot read a relative reference");
        }
        if (relative < 4) {
            return fail(FbErrorCode::ReferenceOutOfRange, field_pos,
                        "relative reference does not point past its offset field");
        }
        u64 resolved = 0;
        if (!checked_add(field_pos, static_cast<u64>(relative), resolved) ||
            resolved >= size_) {
            return fail(FbErrorCode::ReferenceOutOfRange, field_pos,
                        "relative reference resolves outside the buffer");
        }
        if ((resolved & 3U) != 0) {
            return fail(FbErrorCode::ReferenceMisaligned, field_pos,
                        "relative reference target is not four-byte aligned");
        }
        target = resolved;
        return true;
    }

    bool verify_string(u64 position, std::uint32_t depth) {
        if (!enter_node(position, depth)) {
            return false;
        }
        if ((position & 3U) != 0) {
            return fail(FbErrorCode::StringMisaligned, position,
                        "string is not four-byte aligned");
        }
        if (position > size_ || size_ - position < 4) {
            return fail(FbErrorCode::StringOutOfRange, position,
                        "string header is outside the buffer");
        }
        std::uint32_t length = 0;
        if (!read_u32(position, length)) {
            return fail(FbErrorCode::StringOutOfRange, position,
                        "cannot read string length");
        }
        const u64 data_start = position + 4;
        const u64 remaining = size_ - data_start;
        if (static_cast<u64>(length) > remaining ||
            remaining - static_cast<u64>(length) < 1) {
            return fail(FbErrorCode::StringOutOfRange, position,
                        "string length or terminator is outside the buffer");
        }
        const u64 terminator = data_start + static_cast<u64>(length);
        if (data_[terminator] != 0) {
            return fail(FbErrorCode::StringMissingTerminator, terminator,
                        "string is not NUL-terminated");
        }
        u64 total = 0;
        if (!checked_add(4, static_cast<u64>(length), total) ||
            !checked_add(total, 1, total) || !charge_bytes(total, position)) {
            return false;
        }
        return true;
    }

    bool verify_vector(u64 position, std::uint32_t depth, const FbVectorType& element) {
        if (!enter_node(position, depth)) {
            return false;
        }
        if ((position & 3U) != 0) {
            return fail(FbErrorCode::VectorMisaligned, position,
                        "vector is not four-byte aligned");
        }
        if (position > size_ || size_ - position < 4) {
            return fail(FbErrorCode::VectorOutOfRange, position,
                        "vector header is outside the buffer");
        }
        std::uint32_t count = 0;
        if (!read_u32(position, count)) {
            return fail(FbErrorCode::VectorOutOfRange, position,
                        "cannot read vector length");
        }
        Layout layout;
        if (!vector_element_layout(element, layout) || layout.size == 0 ||
            !is_power_of_two(layout.alignment)) {
            return fail(FbErrorCode::InvalidSchema, position,
                        "vector element type is invalid");
        }
        u64 payload_size = 0;
        if (!checked_mul(static_cast<u64>(count), layout.size, payload_size)) {
            return fail(FbErrorCode::VectorSizeOverflow, position,
                        "vector length times element size overflowed 64 bits");
        }
        if (payload_size > 0xffffffffULL) {
            return fail(FbErrorCode::VectorSizeOverflow, position,
                        "vector payload exceeds the 32-bit FlatBuffers address space");
        }
        const u64 data_start = position + 4;
        if (payload_size > size_ - data_start) {
            return fail(FbErrorCode::VectorOutOfRange, position,
                        "vector payload extends beyond the buffer");
        }
        if ((data_start % layout.alignment) != 0) {
            return fail(FbErrorCode::VectorMisaligned, data_start,
                        "vector payload does not satisfy element alignment");
        }
        u64 charged = 0;
        if (!checked_add(4, payload_size, charged) ||
            !charge_bytes(charged, position)) {
            return false;
        }

        if (element.element_kind == FbTypeKind::String ||
            element.element_kind == FbTypeKind::Table) {
            for (u64 index = 0; index < static_cast<u64>(count); ++index) {
                const u64 element_pos = data_start + index * 4;
                if (!enter_node(element_pos, depth + 1)) {
                    return false;
                }
                std::uint32_t relative = 0;
                if (!read_u32(element_pos, relative)) {
                    return fail(FbErrorCode::ReferenceOutOfRange, element_pos,
                                "cannot read vector element reference");
                }
                if (relative == 0) {
                    continue;
                }
                if (relative < 4) {
                    return fail(FbErrorCode::ReferenceOutOfRange, element_pos,
                                "vector element reference is smaller than four");
                }
                u64 target = 0;
                if (!checked_add(element_pos, static_cast<u64>(relative), target) ||
                    target >= size_) {
                    return fail(FbErrorCode::ReferenceOutOfRange, element_pos,
                                "vector element reference is invalid");
                }
                if ((target & 3U) != 0) {
                    return fail(FbErrorCode::ReferenceMisaligned, element_pos,
                                "vector element reference is not four-byte aligned");
                }
                if (element.element_kind == FbTypeKind::String) {
                    if (!verify_string(target, depth + 1)) {
                        return false;
                    }
                } else if (!verify_table(target, element.element_index, depth + 1)) {
                    return false;
                }
            }
        }
        return true;
    }

    bool verify_union(const FbUnion& union_type, u64 table_pos,
                      std::uint16_t table_inline_size, std::uint16_t vtable_size,
                      u64 vtable_pos, std::uint32_t depth) {
        std::uint16_t type_offset = 0;
        bool type_present = false;
        if (!read_slot_offset(vtable_pos, vtable_size, union_type.type_slot, type_offset,
                              type_present, table_pos)) {
            return false;
        }
        u64 type_pos = 0;
        if (type_present &&
            !validate_known_field(table_pos, table_inline_size, type_offset, Layout{1, 1},
                                  type_pos)) {
            return false;
        }

        std::uint16_t value_offset = 0;
        bool value_present = false;
        if (!read_slot_offset(vtable_pos, vtable_size, union_type.value_slot, value_offset,
                              value_present, table_pos)) {
            return false;
        }
        u64 value_pos = 0;
        if (value_present &&
            !validate_known_field(table_pos, table_inline_size, value_offset, Layout{4, 4},
                                  value_pos)) {
            return false;
        }

        std::uint8_t tag = 0;
        if (type_present) {
            tag = data_[type_pos];
        }
        if (tag == 0) {
            if (value_present) {
                return fail(FbErrorCode::UnionMismatch, value_pos,
                            "union value is present while its type tag is NONE");
            }
            return true;
        }
        if (!value_present) {
            return fail(FbErrorCode::UnionMismatch, table_pos,
                        "union type tag is present but its value field is absent");
        }

        const FbUnionVariant* selected = nullptr;
        for (const FbUnionVariant& variant : union_type.variants) {
            if (variant.tag == tag) {
                selected = &variant;
                break;
            }
        }
        if (selected == nullptr) {
            return fail(FbErrorCode::UnionTypeOutOfRange, type_pos,
                        "union type tag has no schema variant");
        }
        u64 target = 0;
        if (!resolve_reference(value_pos, target)) {
            return false;
        }
        return verify_table(target, selected->table_index, depth + 1);
    }

    bool verify_table(u64 table_pos, std::uint16_t table_index, std::uint32_t depth) {
        if (table_index >= schema_.tables.size()) {
            return fail(FbErrorCode::InvalidSchema, table_pos,
                        "table reference uses an invalid schema index");
        }
        if (std::find(active_tables_.begin(), active_tables_.end(), table_pos) !=
            active_tables_.end()) {
            return fail(FbErrorCode::CyclicReference, table_pos,
                        "table reference points back to an active ancestor");
        }
        if (!enter_node(table_pos, depth)) {
            return false;
        }
        if ((table_pos & 3U) != 0) {
            return fail(FbErrorCode::TableMisaligned, table_pos,
                        "table is not four-byte aligned");
        }
        if (table_pos > size_ || size_ - table_pos < 4) {
            return fail(FbErrorCode::TableOutOfRange, table_pos,
                        "table header is outside the buffer");
        }

        active_tables_.push_back(table_pos);
        struct ActivePop {
            std::vector<u64>& active;
            ~ActivePop() { active.pop_back(); }
        } active_guard{active_tables_};

        std::int64_t soffset = 0;
        if (!read_soffset(table_pos, soffset)) {
            return fail(FbErrorCode::TableOutOfRange, table_pos,
                        "cannot read vtable offset");
        }
        u64 vtable_pos = 0;
        if (soffset >= 0) {
            const u64 magnitude = static_cast<u64>(soffset);
            if (magnitude > table_pos) {
                return fail(FbErrorCode::VtableOffsetUnderflow, table_pos,
                            "table minus vtable offset underflows below zero");
            }
            vtable_pos = table_pos - magnitude;
        } else {
            const u64 magnitude =
                static_cast<u64>(-(soffset + 1)) + static_cast<u64>(1);
            if (!checked_add(table_pos, magnitude, vtable_pos) || vtable_pos >= size_) {
                return fail(FbErrorCode::VtableOutOfRange, table_pos,
                            "negative soffset resolves the vtable outside the buffer");
            }
        }
        if ((vtable_pos & 1U) != 0) {
            return fail(FbErrorCode::VtableMisaligned, vtable_pos,
                        "vtable is not two-byte aligned");
        }
        u64 vtable_header_end = 0;
        if (!checked_add(vtable_pos, 4, vtable_header_end) ||
            vtable_header_end > size_) {
            return fail(FbErrorCode::VtableOutOfRange, vtable_pos,
                        "vtable header is outside the buffer");
        }

        std::uint16_t vtable_size = 0;
        std::uint16_t table_inline_size = 0;
        if (!read_u16(vtable_pos, vtable_size) ||
            !read_u16(vtable_pos + 2, table_inline_size)) {
            return fail(FbErrorCode::VtableOutOfRange, vtable_pos,
                        "cannot read vtable header");
        }
        if (vtable_size < 4 || (vtable_size & 1U) != 0) {
            return fail(FbErrorCode::InvalidVtableSize, vtable_pos,
                        "vtable_size must be at least four and even");
        }
        u64 vtable_end = 0;
        if (!checked_add(vtable_pos, vtable_size, vtable_end) || vtable_end > size_) {
            return fail(FbErrorCode::VtableOutOfRange, vtable_pos,
                        "vtable_size extends beyond the buffer");
        }
        if (table_inline_size < 4) {
            return fail(FbErrorCode::InvalidTableInlineSize, vtable_pos + 2,
                        "table_inline_size must be at least four");
        }
        u64 table_end = 0;
        if (!checked_add(table_pos, table_inline_size, table_end) || table_end > size_) {
            return fail(FbErrorCode::TableOutOfRange, table_pos,
                        "table_inline_size extends beyond the buffer");
        }
        u64 table_bytes = 0;
        if (!checked_add(vtable_size, table_inline_size, table_bytes) ||
            !charge_bytes(table_bytes, table_pos)) {
            return false;
        }

        const FbTable& table = schema_.tables[table_index];
        for (const FbField& field : table.fields) {
            Layout layout;
            if (!type_layout(field.type, layout)) {
                return fail(FbErrorCode::InvalidSchema, table_pos,
                            "field type is invalid");
            }
            u64 field_pos = 0;
            bool present = false;
            if (!validate_field(table_pos, table_inline_size, vtable_size, vtable_pos,
                                field.slot, layout, field_pos, present)) {
                return false;
            }
            if (!present) {
                continue;
            }
            switch (field.type.kind) {
            case FbTypeKind::Scalar:
            case FbTypeKind::Struct:
                break;
            case FbTypeKind::String: {
                u64 target = 0;
                if (!resolve_reference(field_pos, target) ||
                    !verify_string(target, depth + 1)) {
                    return false;
                }
                break;
            }
            case FbTypeKind::Table: {
                u64 target = 0;
                if (!resolve_reference(field_pos, target) ||
                    !verify_table(target, field.type.index, depth + 1)) {
                    return false;
                }
                break;
            }
            case FbTypeKind::Vector: {
                u64 target = 0;
                if (!resolve_reference(field_pos, target) ||
                    !verify_vector(target, depth + 1, field.type.vector)) {
                    return false;
                }
                break;
            }
            }
        }

        for (const FbUnion& union_type : table.unions) {
            if (!verify_union(union_type, table_pos, table_inline_size, vtable_size,
                              vtable_pos, depth)) {
                return false;
            }
        }
        return true;
    }

    const std::uint8_t* data_;
    u64 size_;
    const FbSchema& schema_;
    const FbVerifyPolicy& policy_;
    FbVerificationResult result_;
    std::vector<u64> active_tables_;
    bool failed_ = false;
};

} // namespace

FbVerificationResult verify_flatbuffer(const std::uint8_t* data, std::size_t size,
                                       const FbSchema& schema,
                                       const FbVerifyPolicy& policy) {
    Verifier verifier(data, size, schema, policy);
    return verifier.run();
}

} // namespace fb_verify
