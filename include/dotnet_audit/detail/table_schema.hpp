#pragma once

#include <cstdint>

namespace dotnet_audit {
namespace detail {

// Column kinds used by the ECMA-335 II.22 table schemas.
enum class ColumnKind : uint8_t {
    U16,           // simple 16-bit constant (flags / type codes)
    U32,           // simple 32-bit constant (build/revision)
    StringIndex,   // index into the #Strings heap
    GuidIndex,     // 1-based index into the #GUID heap
    BlobIndex,     // index into the #Blob heap
    SimpleIndex,   // coded table index (width from target row count)
    CodedIndex     // tagged union index (tag bits encoded in low bits)
};

enum class CodedToken : uint8_t {
    TypeDefOrRef,
    HasConstant,
    HasCustomAttribute,
    HasFieldMarshal,
    HasDeclSecurity,
    MemberRefParent,
    HasSemantics,
    MethodDefOrRef,
    MemberForwarded,
    Implementation,
    CustomAttributeType,
    ResolutionScope,
    TypeOrMethodDef
};

enum class SimpleTarget : uint8_t {
    TypeDef,
    Field,
    MethodDef,
    Param,
    Event,
    Property,
    Module,
    ModuleRef,
    Assembly,
    AssemblyRef,
    GenericParam,
    GenericParamConstraint
};

struct ColumnSpec {
    ColumnKind kind;
    uint8_t token;  // CodedToken or SimpleTarget when applicable
};

struct TableSpec {
    uint8_t id;
    const ColumnSpec* columns;
    uint8_t column_count;
};

// ECMA-335 table identifiers.
constexpr uint8_t kTableModule = 0x00;
constexpr uint8_t kTableTypeRef = 0x01;
constexpr uint8_t kTableTypeDef = 0x02;
constexpr uint8_t kTableField = 0x04;
constexpr uint8_t kTableMethodDef = 0x06;
constexpr uint8_t kTableParam = 0x08;
constexpr uint8_t kTableMemberRef = 0x0A;
constexpr uint8_t kTableCustomAttribute = 0x0C;
constexpr uint8_t kTableDeclSecurity = 0x0E;
constexpr uint8_t kTableAssembly = 0x20;
constexpr uint8_t kTableAssemblyRef = 0x23;
constexpr uint8_t kTableMethodSpec = 0x2B;

constexpr uint8_t kTableCount = 0x2D;  // 45 tables, ids 0x00..0x2C

// Coded token tag information: tables in tag order and number of tag bits.
struct CodedTokenInfo {
    const uint8_t* tables;
    uint8_t table_count;
    uint8_t tag_bits;
};

const uint8_t kTypeDefOrRefTables[] = {0x02, 0x01, 0x1B};
const uint8_t kHasConstantTables[] = {0x04, 0x08, 0x02};
const uint8_t kHasCustomAttributeTables[] = {
    0x06, 0x04, 0x01, 0x02, 0x08, 0x09, 0x0A, 0x00, 0x0E, 0x17,
    0x14, 0x11, 0x1A, 0x15, 0x20, 0x23, 0x26, 0x27, 0x28, 0x2A,
    0x2C, 0x2B};
const uint8_t kHasFieldMarshalTables[] = {0x04, 0x08};
const uint8_t kHasDeclSecurityTables[] = {0x02, 0x06, 0x1A};
const uint8_t kMemberRefParentTables[] = {0x02, 0x01, 0x1A, 0x06, 0x1B};
const uint8_t kHasSemanticsTables[] = {0x14, 0x17};
const uint8_t kMethodDefOrRefTables[] = {0x06, 0x0A};
const uint8_t kMemberForwardedTables[] = {0x04, 0x06};
const uint8_t kImplementationTables[] = {0x26, 0x23, 0x27};
const uint8_t kCustomAttributeTypeTables[] = {0x06, 0x0A, 0x00, 0x00, 0x00};
const uint8_t kResolutionScopeTables[] = {0x00, 0x1A, 0x23, 0x01};
const uint8_t kTypeOrMethodDefTables[] = {0x02, 0x06};

inline const CodedTokenInfo& coded_token_info(CodedToken token) {
    static const CodedTokenInfo kInfo[] = {
        {kTypeDefOrRefTables, 3, 2},        // TypeDefOrRef
        {kHasConstantTables, 3, 2},         // HasConstant
        {kHasCustomAttributeTables, 22, 5}, // HasCustomAttribute
        {kHasFieldMarshalTables, 2, 1},     // HasFieldMarshal
        {kHasDeclSecurityTables, 3, 2},     // HasDeclSecurity
        {kMemberRefParentTables, 5, 3},     // MemberRefParent
        {kHasSemanticsTables, 2, 1},        // HasSemantics
        {kMethodDefOrRefTables, 2, 1},      // MethodDefOrRef
        {kMemberForwardedTables, 2, 1},     // MemberForwarded
        {kImplementationTables, 3, 2},      // Implementation
        {kCustomAttributeTypeTables, 5, 3}, // CustomAttributeType
        {kResolutionScopeTables, 4, 2},     // ResolutionScope
        {kTypeOrMethodDefTables, 2, 1}      // TypeOrMethodDef
    };
    return kInfo[static_cast<uint8_t>(token)];
}

inline uint8_t simple_target_table(SimpleTarget target) {
    static const uint8_t kTables[] = {
        0x02, // TypeDef
        0x04, // Field
        0x06, // MethodDef
        0x08, // Param
        0x14, // Event
        0x17, // Property
        0x00, // Module
        0x1A, // ModuleRef
        0x20, // Assembly
        0x23, // AssemblyRef
        0x2A, // GenericParam
        0x2C  // GenericParamConstraint
    };
    return kTables[static_cast<uint8_t>(target)];
}

}  // namespace detail
}  // namespace dotnet_audit
