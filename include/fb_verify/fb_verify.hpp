#ifndef FB_VERIFY_FB_VERIFY_HPP
#define FB_VERIFY_FB_VERIFY_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace fb_verify {

enum class FbErrorCode : std::uint8_t {
    None = 0,
    InvalidArgument,
    InvalidSchema,
    BufferTooSmall,
    FileIdentifierMismatch,
    RootOffsetOutOfRange,
    RootOffsetMisaligned,
    TableOutOfRange,
    TableMisaligned,
    VtableOffsetUnderflow,
    VtableMisaligned,
    VtableOutOfRange,
    InvalidVtableSize,
    InvalidTableInlineSize,
    FieldOffsetOutOfRange,
    FieldOutOfRange,
    FieldMisaligned,
    ReferenceOutOfRange,
    ReferenceMisaligned,
    StringOutOfRange,
    StringMisaligned,
    StringMissingTerminator,
    VectorOutOfRange,
    VectorMisaligned,
    VectorSizeOverflow,
    CyclicReference,
    DepthLimitExceeded,
    NodeBudgetExceeded,
    ByteBudgetExceeded,
    UnionMismatch,
    UnionTypeOutOfRange,
};

const char* fb_error_code_name(FbErrorCode code) noexcept;

enum class FbScalarType : std::uint8_t {
    Int8,
    UInt8,
    Int16,
    UInt16,
    Int32,
    UInt32,
    Int64,
    UInt64,
    Float32,
    Float64,
    Bool,
};

enum class FbTypeKind : std::uint8_t {
    Scalar,
    Struct,
    String,
    Table,
    Vector,
};

struct FbStruct {
    std::string_view name{};
    std::uint32_t size = 0;
    std::uint16_t alignment = 1;
};

struct FbVectorType {
    FbTypeKind element_kind = FbTypeKind::Scalar;
    FbScalarType element_scalar = FbScalarType::Int32;
    std::uint16_t element_index = 0;
    std::string_view element_name{};
};

struct FbType {
    FbTypeKind kind = FbTypeKind::Scalar;
    FbScalarType scalar = FbScalarType::Int32;
    std::uint16_t index = 0;
    FbVectorType vector{};
};

struct FbField {
    std::string_view name{};
    std::uint16_t slot = 0;
    FbType type{};
};

struct FbUnionVariant {
    std::uint8_t tag = 0;
    std::uint16_t table_index = 0;
};

struct FbUnion {
    std::string_view name{};
    std::uint16_t type_slot = 0;
    std::uint16_t value_slot = 0;
    std::vector<FbUnionVariant> variants{};
};

struct FbTable {
    std::string_view name{};
    std::vector<FbField> fields{};
    std::vector<FbUnion> unions{};
};

struct FbSchema {
    std::string_view name{};
    bool has_file_identifier = false;
    std::array<char, 4> file_identifier{{0, 0, 0, 0}};
    std::uint16_t root_table = 0;
    std::vector<FbTable> tables{};
    std::vector<FbStruct> structs{};
};

struct FbVerifyPolicy {
    // Zero disables the corresponding budget. Defaults are deliberately finite.
    std::uint64_t max_nodes = 100000;
    std::uint64_t max_verified_bytes = 16ULL * 1024ULL * 1024ULL;
    std::uint32_t max_depth = 128;
};

struct FbFinding {
    FbErrorCode code = FbErrorCode::None;
    std::uint64_t offset = 0;
    std::string message{};
};

struct FbVerifyStats {
    std::uint64_t node_visits = 0;
    std::uint64_t bytes_verified = 0;
    std::uint32_t max_depth = 0;
};

class FbVerificationResult {
public:
    std::vector<FbFinding> findings{};
    FbVerifyStats stats{};

    bool ok() const noexcept { return findings.empty(); }
    explicit operator bool() const noexcept { return ok(); }
    bool empty() const noexcept { return findings.empty(); }
    std::size_t size() const noexcept { return findings.size(); }
    const FbFinding* primary_finding() const noexcept {
        return findings.empty() ? nullptr : &findings.front();
    }

    std::vector<FbFinding>::const_iterator begin() const noexcept { return findings.begin(); }
    std::vector<FbFinding>::const_iterator end() const noexcept { return findings.end(); }
};

inline FbType make_scalar(FbScalarType scalar) noexcept {
    FbType type;
    type.kind = FbTypeKind::Scalar;
    type.scalar = scalar;
    return type;
}

inline FbType make_struct(std::uint16_t struct_index) noexcept {
    FbType type;
    type.kind = FbTypeKind::Struct;
    type.index = struct_index;
    return type;
}

inline FbType make_string() noexcept {
    FbType type;
    type.kind = FbTypeKind::String;
    return type;
}

inline FbType make_table(std::uint16_t table_index) noexcept {
    FbType type;
    type.kind = FbTypeKind::Table;
    type.index = table_index;
    return type;
}

inline FbType make_vector(FbVectorType element) noexcept {
    FbType type;
    type.kind = FbTypeKind::Vector;
    type.vector = element;
    return type;
}

inline FbType make_vector_of_scalar(FbScalarType scalar) noexcept {
    FbVectorType element;
    element.element_kind = FbTypeKind::Scalar;
    element.element_scalar = scalar;
    return make_vector(element);
}

inline FbType make_vector_of_struct(std::uint16_t struct_index) noexcept {
    FbVectorType element;
    element.element_kind = FbTypeKind::Struct;
    element.element_index = struct_index;
    return make_vector(element);
}

inline FbType make_vector_of_string() noexcept {
    FbVectorType element;
    element.element_kind = FbTypeKind::String;
    return make_vector(element);
}

inline FbType make_vector_of_table(std::uint16_t table_index) noexcept {
    FbVectorType element;
    element.element_kind = FbTypeKind::Table;
    element.element_index = table_index;
    return make_vector(element);
}

FbVerificationResult verify_flatbuffer(
    const std::uint8_t* data,
    std::size_t size,
    const FbSchema& schema,
    const FbVerifyPolicy& policy = FbVerifyPolicy{});

} // namespace fb_verify

#endif // FB_VERIFY_FB_VERIFY_HPP
