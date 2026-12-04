#include "rpc_audit_internal.hpp"

#include <algorithm>
#include <sstream>
#include <utility>

namespace gsb::rpc {

Field NdrSchema::field(std::string name, const Type* type) {
    return Field{std::move(name), type};
}

UnionArm NdrSchema::arm(std::int64_t discriminant, const Type* type, std::string label) {
    return UnionArm{discriminant, std::move(label), type};
}

Type* NdrSchema::store(std::unique_ptr<Type> type) {
    Type* raw = type.get();
    owned_.push_back(std::move(type));
    return raw;
}

namespace {

const Type* scalar(NdrSchema& schema, TypeKind kind, std::string name,
                   std::uint32_t width, std::uint32_t alignment) {
    auto type = std::make_unique<Type>();
    type->kind = kind;
    type->name = std::move(name);
    type->wire_size = width;
    type->alignment = alignment;
    return schema.store(std::move(type));
}

}  // namespace

const Type* NdrSchema::boolean(std::string name) {
    return scalar(*this, TypeKind::Bool, std::move(name), 1, 1);
}
const Type* NdrSchema::int8(std::string name) {
    return scalar(*this, TypeKind::Int8, std::move(name), 1, 1);
}
const Type* NdrSchema::uint8(std::string name) {
    return scalar(*this, TypeKind::UInt8, std::move(name), 1, 1);
}
const Type* NdrSchema::int16(std::string name) {
    return scalar(*this, TypeKind::Int16, std::move(name), 2, 2);
}
const Type* NdrSchema::uint16(std::string name) {
    return scalar(*this, TypeKind::UInt16, std::move(name), 2, 2);
}
const Type* NdrSchema::wchar(std::string name) {
    return scalar(*this, TypeKind::WChar, std::move(name), 2, 2);
}
const Type* NdrSchema::int32(std::string name) {
    return scalar(*this, TypeKind::Int32, std::move(name), 4, 4);
}
const Type* NdrSchema::uint32(std::string name) {
    return scalar(*this, TypeKind::UInt32, std::move(name), 4, 4);
}
const Type* NdrSchema::int64(std::string name) {
    return scalar(*this, TypeKind::Int64, std::move(name), 8, 8);
}
const Type* NdrSchema::uint64(std::string name) {
    return scalar(*this, TypeKind::UInt64, std::move(name), 8, 8);
}
const Type* NdrSchema::float32(std::string name) {
    return scalar(*this, TypeKind::Float32, std::move(name), 4, 4);
}
const Type* NdrSchema::float64(std::string name) {
    return scalar(*this, TypeKind::Float64, std::move(name), 8, 8);
}

const Type* NdrSchema::string8(std::string name) {
    auto type = std::make_unique<Type>();
    type->kind = TypeKind::String;
    type->name = std::move(name);
    type->wide_string = false;
    type->wire_size = 1;
    type->alignment = 1;
    return store(std::move(type));
}

const Type* NdrSchema::string16(std::string name) {
    auto type = std::make_unique<Type>();
    type->kind = TypeKind::String;
    type->name = std::move(name);
    type->wide_string = true;
    type->wire_size = 2;
    type->alignment = 2;
    return store(std::move(type));
}

const Type* NdrSchema::enumeration(std::string name,
                                  std::vector<std::int64_t> values,
                                  std::uint32_t width) {
    auto type = std::make_unique<Type>();
    type->kind = TypeKind::Enum;
    type->name = std::move(name);
    type->enum_values = std::move(values);
    type->wire_size = width;
    type->alignment = width;
    return store(std::move(type));
}

const Type* NdrSchema::structure(std::string name, std::vector<Field> fields) {
    auto type = std::make_unique<Type>();
    type->kind = TypeKind::Struct;
    type->name = std::move(name);
    type->fields = std::move(fields);
    return store(std::move(type));
}

const Type* NdrSchema::fixed_array(const Type* element, std::uint64_t count,
                                   std::string name) {
    auto type = std::make_unique<Type>();
    type->kind = TypeKind::Array;
    type->name = std::move(name);
    type->array_kind = ArrayKind::Fixed;
    type->element = element;
    type->fixed_count = count;
    return store(std::move(type));
}

const Type* NdrSchema::conformant_array(const Type* element, std::string name) {
    auto type = std::make_unique<Type>();
    type->kind = TypeKind::Array;
    type->name = std::move(name);
    type->array_kind = ArrayKind::Conformant;
    type->element = element;
    return store(std::move(type));
}

const Type* NdrSchema::varying_array(const Type* element, std::uint64_t capacity,
                                     std::string name) {
    auto type = std::make_unique<Type>();
    type->kind = TypeKind::Array;
    type->name = std::move(name);
    type->array_kind = ArrayKind::Varying;
    type->element = element;
    type->capacity = capacity;
    return store(std::move(type));
}

const Type* NdrSchema::conformant_varying_array(const Type* element,
                                                std::string name) {
    auto type = std::make_unique<Type>();
    type->kind = TypeKind::Array;
    type->name = std::move(name);
    type->array_kind = ArrayKind::ConformantVarying;
    type->element = element;
    return store(std::move(type));
}

const Type* NdrSchema::unique_pointer(const Type* pointee, std::string name) {
    auto type = std::make_unique<Type>();
    type->kind = TypeKind::UniquePointer;
    type->name = std::move(name);
    type->pointee = pointee;
    return store(std::move(type));
}

const Type* NdrSchema::full_pointer(const Type* pointee, std::string name) {
    auto type = std::make_unique<Type>();
    type->kind = TypeKind::FullPointer;
    type->name = std::move(name);
    type->pointee = pointee;
    return store(std::move(type));
}

const Type* NdrSchema::context_handle(std::string name) {
    auto type = std::make_unique<Type>();
    type->kind = TypeKind::ContextHandle;
    type->name = std::move(name);
    type->wire_size = 20;
    type->alignment = 4;  // leading Attributes u32
    return store(std::move(type));
}

const Type* NdrSchema::union_type(std::string name, std::vector<UnionArm> arms,
                                 std::uint32_t discriminant_width,
                                 std::int64_t default_discriminant,
                                 bool has_default) {
    auto type = std::make_unique<Type>();
    type->kind = TypeKind::Union;
    type->name = std::move(name);
    type->arms = std::move(arms);
    type->discriminant_width = discriminant_width;
    type->has_default_arm = has_default;
    type->default_discriminant = default_discriminant;
    return store(std::move(type));
}

}  // namespace gsb::rpc

namespace gsb::rpc::internal {

std::uint32_t type_alignment(const Type* type, NdrSyntax syntax,
                             std::uint32_t depth) {
    if (type == nullptr || depth > 64) return 1;
    switch (type->kind) {
        case TypeKind::Bool:
        case TypeKind::Int8:
        case TypeKind::UInt8:
        case TypeKind::String:
            return 1;
        case TypeKind::Int16:
        case TypeKind::UInt16:
        case TypeKind::WChar:
            return 2;
        case TypeKind::Int32:
        case TypeKind::UInt32:
        case TypeKind::Enum:
        case TypeKind::Float32:
            return type->alignment >= 4 ? type->alignment : 4;
        case TypeKind::Int64:
        case TypeKind::UInt64:
        case TypeKind::Float64:
            return 8;
        case TypeKind::ContextHandle:
            return 4;
        case TypeKind::UniquePointer:
        case TypeKind::FullPointer:
            return syntax == NdrSyntax::Ndr64 ? 8u : 4u;
        case TypeKind::Struct: {
            std::uint32_t align = 1;
            for (const Field& field : type->fields) {
                align = std::max(align, type_alignment(field.type, syntax, depth + 1));
            }
            return align;
        }
        case TypeKind::Array:
            return type_alignment(type->element, syntax, depth + 1);
        case TypeKind::Union: {
            std::uint32_t align = type->discriminant_width;
            for (const UnionArm& arm : type->arms) {
                align = std::max(align, type_alignment(arm.type, syntax, depth + 1));
            }
            return align;
        }
    }
    return 1;
}

bool static_stride(const Type* type, NdrSyntax syntax, std::uint64_t& stride,
                   std::uint32_t depth) {
    if (type == nullptr || depth > 64) return false;
    switch (type->kind) {
        case TypeKind::Bool:
        case TypeKind::Int8:
        case TypeKind::UInt8:
        case TypeKind::Int16:
        case TypeKind::UInt16:
        case TypeKind::WChar:
        case TypeKind::Int32:
        case TypeKind::UInt32:
        case TypeKind::Enum:
        case TypeKind::Float32:
        case TypeKind::Int64:
        case TypeKind::UInt64:
        case TypeKind::Float64:
        case TypeKind::ContextHandle:
            stride = type->wire_size;
            return true;
        case TypeKind::String:
            return false;  // conformant count prefix + variable units
        case TypeKind::UniquePointer:
        case TypeKind::FullPointer:
            // The inline slot is a referent id of flavor width; pointee
            // bytes are deferred and not part of the element stride.
            stride = syntax == NdrSyntax::Ndr64 ? 8ull : 4ull;
            return true;
        case TypeKind::Struct: {
            // Aligned linear layout with trailing alignment to the struct
            // alignment (matters when structs are array elements).
            std::uint64_t offset = 0;
            std::uint32_t align = 1;
            for (const Field& field : type->fields) {
                std::uint32_t fa = type_alignment(field.type, syntax, depth + 1);
                align = std::max(align, fa);
                offset = (offset + fa - 1) & ~static_cast<std::uint64_t>(fa - 1);
                std::uint64_t size = 0;
                if (!static_stride(field.type, syntax, size, depth + 1)) return false;
                offset += size;
            }
            offset = (offset + align - 1) & ~static_cast<std::uint64_t>(align - 1);
            stride = offset;
            return true;
        }
        case TypeKind::Array:
            // Nested arrays are variable unless Fixed of fixed elements.
            if (type->array_kind != ArrayKind::Fixed) return false;
            if (!static_stride(type->element, syntax, stride, depth + 1)) return false;
            if (type->fixed_count > UINT64_MAX / stride) return false;
            stride *= type->fixed_count;
            return true;
        case TypeKind::Union:
            return false;  // arm-dependent
    }
    return false;
}

std::string type_signature(const Type* type, std::uint32_t depth) {
    if (type == nullptr) return "<null>";
    if (depth > 32) return "<deep>";
    std::ostringstream out;
    out << static_cast<int>(type->kind) << ':' << type->name;
    switch (type->kind) {
        case TypeKind::Enum:
            out << '[';
            for (std::size_t i = 0; i < type->enum_values.size(); ++i) {
                if (i) out << ',';
                out << type->enum_values[i];
            }
            out << ']';
            break;
        case TypeKind::String:
            out << (type->wide_string ? "W" : "A");
            break;
        case TypeKind::Struct:
            out << '{';
            for (const Field& field : type->fields) {
                out << field.name << '=' << type_signature(field.type, depth + 1) << ';';
            }
            out << '}';
            break;
        case TypeKind::Array:
            out << '<' << static_cast<int>(type->array_kind) << ',' << type->fixed_count
                << '>' << type_signature(type->element, depth + 1);
            break;
        case TypeKind::Union:
            out << "(d" << type->discriminant_width << ')';
            for (const UnionArm& arm : type->arms) {
                out << arm.discriminant << ':' << type_signature(arm.type, depth + 1) << ';';
            }
            break;
        case TypeKind::UniquePointer:
        case TypeKind::FullPointer:
            out << '>' << type_signature(type->pointee, depth + 1);
            break;
        default:
            out << 'w' << type->wire_size;
            break;
    }
    return out.str();
}

}  // namespace gsb::rpc::internal
