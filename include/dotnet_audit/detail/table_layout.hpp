#pragma once

#include "dotnet_audit/detail/table_schema.hpp"

namespace dotnet_audit {
namespace detail {

// Full ECMA-335 II.22 schemas for tables 0x00..0x2C.
// Column order matches the on-disk row layout exactly.

#define DA_CI(token) \
    ColumnSpec{ColumnKind::CodedIndex, static_cast<uint8_t>(CodedToken::token)}
#define DA_SIMPLE(target) \
    ColumnSpec{ColumnKind::SimpleIndex, static_cast<uint8_t>(SimpleTarget::target)}
#define DA_K(kind) ColumnSpec{ColumnKind::kind, 0}
#define DA_STR() DA_K(StringIndex)
#define DA_GUID() DA_K(GuidIndex)
#define DA_BLOB() DA_K(BlobIndex)

inline constexpr ColumnSpec kModuleCols[] = {
    DA_K(U16), DA_STR(), DA_GUID(), DA_GUID(), DA_GUID()};
inline constexpr ColumnSpec kTypeRefCols[] = {
    DA_CI(ResolutionScope), DA_STR(), DA_STR()};
inline constexpr ColumnSpec kTypeDefCols[] = {
    DA_K(U32), DA_STR(), DA_STR(), DA_CI(TypeDefOrRef),
    DA_SIMPLE(Field), DA_SIMPLE(MethodDef)};
inline constexpr ColumnSpec kFieldPtrCols[] = {DA_SIMPLE(Field)};
inline constexpr ColumnSpec kFieldCols[] = {
    DA_K(U16), DA_STR(), DA_BLOB()};
inline constexpr ColumnSpec kMethodPtrCols[] = {DA_SIMPLE(MethodDef)};
inline constexpr ColumnSpec kMethodDefCols[] = {
    DA_K(U32), DA_K(U16), DA_K(U16), DA_STR(), DA_BLOB(),
    DA_SIMPLE(Param)};
inline constexpr ColumnSpec kParamPtrCols[] = {DA_SIMPLE(Param)};
inline constexpr ColumnSpec kParamCols[] = {
    DA_K(U16), DA_K(U16), DA_STR()};
inline constexpr ColumnSpec kInterfaceImplCols[] = {
    DA_SIMPLE(TypeDef), DA_CI(TypeDefOrRef)};
inline constexpr ColumnSpec kMemberRefCols[] = {
    DA_CI(MemberRefParent), DA_STR(), DA_BLOB()};
inline constexpr ColumnSpec kConstantCols[] = {
    DA_K(U16), DA_CI(HasConstant), DA_BLOB()};
inline constexpr ColumnSpec kCustomAttributeCols[] = {
    DA_CI(HasCustomAttribute), DA_CI(CustomAttributeType), DA_BLOB()};
inline constexpr ColumnSpec kFieldMarshalCols[] = {
    DA_CI(HasFieldMarshal), DA_BLOB()};
inline constexpr ColumnSpec kDeclSecurityCols[] = {
    DA_K(U16), DA_CI(HasDeclSecurity), DA_BLOB()};
inline constexpr ColumnSpec kClassLayoutCols[] = {
    DA_K(U16), DA_K(U32), DA_SIMPLE(TypeDef)};
inline constexpr ColumnSpec kFieldLayoutCols[] = {
    DA_K(U32), DA_SIMPLE(Field)};
inline constexpr ColumnSpec kStandaloneSigCols[] = {DA_K(BlobIndex)};
inline constexpr ColumnSpec kEventMapCols[] = {
    DA_SIMPLE(TypeDef), DA_SIMPLE(Event)};
inline constexpr ColumnSpec kEventPtrCols[] = {DA_SIMPLE(Event)};
inline constexpr ColumnSpec kEventCols[] = {
    DA_K(U16), DA_STR(), DA_CI(TypeDefOrRef)};
inline constexpr ColumnSpec kPropertyMapCols[] = {
    DA_SIMPLE(TypeDef), DA_SIMPLE(Property)};
inline constexpr ColumnSpec kPropertyPtrCols[] = {DA_SIMPLE(Property)};
inline constexpr ColumnSpec kPropertyCols[] = {
    DA_K(U16), DA_STR(), DA_BLOB()};
inline constexpr ColumnSpec kMethodSemanticsCols[] = {
    DA_K(U16), DA_SIMPLE(MethodDef), DA_CI(HasSemantics)};
inline constexpr ColumnSpec kMethodImplCols[] = {
    DA_SIMPLE(TypeDef), DA_CI(MethodDefOrRef), DA_CI(MethodDefOrRef)};
inline constexpr ColumnSpec kModuleRefCols[] = {DA_STR()};
inline constexpr ColumnSpec kTypeSpecCols[] = {DA_BLOB()};
inline constexpr ColumnSpec kImplMapCols[] = {
    DA_K(U16), DA_CI(MemberForwarded), DA_STR(),
    DA_SIMPLE(ModuleRef)};
inline constexpr ColumnSpec kFieldRvaCols[] = {
    DA_K(U32), DA_SIMPLE(Field)};
inline constexpr ColumnSpec kEncLogCols[] = {DA_K(U32), DA_K(U32)};
inline constexpr ColumnSpec kEncMapCols[] = {DA_K(U32)};
inline constexpr ColumnSpec kAssemblyCols[] = {
    DA_K(U32), DA_K(U16), DA_K(U16), DA_K(U16), DA_K(U16), DA_K(U32),
    DA_BLOB(), DA_STR(), DA_STR()};
inline constexpr ColumnSpec kAssemblyProcessorCols[] = {DA_K(U32)};
inline constexpr ColumnSpec kAssemblyOsCols[] = {
    DA_K(U32), DA_K(U32), DA_K(U32)};
inline constexpr ColumnSpec kAssemblyRefCols[] = {
    DA_K(U16), DA_K(U16), DA_K(U16), DA_K(U16), DA_K(U32),
    DA_BLOB(), DA_STR(), DA_STR(), DA_BLOB()};
inline constexpr ColumnSpec kAssemblyRefProcessorCols[] = {DA_K(U32)};
inline constexpr ColumnSpec kAssemblyRefOsCols[] = {
    DA_K(U32), DA_K(U32), DA_K(U32)};
inline constexpr ColumnSpec kFileCols[] = {
    DA_K(U32), DA_STR(), DA_BLOB()};
inline constexpr ColumnSpec kExportedTypeCols[] = {
    DA_K(U32), DA_K(U32), DA_STR(), DA_STR(), DA_CI(Implementation)};
inline constexpr ColumnSpec kManifestResourceCols[] = {
    DA_K(U32), DA_K(U32), DA_STR(), DA_CI(Implementation)};
inline constexpr ColumnSpec kNestedClassCols[] = {
    DA_SIMPLE(TypeDef), DA_SIMPLE(TypeDef)};
inline constexpr ColumnSpec kGenericParamCols[] = {
    DA_K(U16), DA_K(U16), DA_CI(TypeOrMethodDef), DA_STR()};
inline constexpr ColumnSpec kMethodSpecCols[] = {
    DA_CI(MethodDefOrRef), DA_BLOB()};
inline constexpr ColumnSpec kGenericParamConstraintCols[] = {
    DA_SIMPLE(GenericParam), DA_CI(TypeDefOrRef)};

inline const TableSpec kTableSpecs[kTableCount] = {
    {0x00, kModuleCols, 5},
    {0x01, kTypeRefCols, 3},
    {0x02, kTypeDefCols, 6},
    {0x03, kFieldPtrCols, 1},
    {0x04, kFieldCols, 3},
    {0x05, kMethodPtrCols, 1},
    {0x06, kMethodDefCols, 6},
    {0x07, kParamPtrCols, 1},
    {0x08, kParamCols, 3},
    {0x09, kInterfaceImplCols, 2},
    {0x0A, kMemberRefCols, 3},
    {0x0B, kConstantCols, 3},
    {0x0C, kCustomAttributeCols, 3},
    {0x0D, kFieldMarshalCols, 2},
    {0x0E, kDeclSecurityCols, 3},
    {0x0F, kClassLayoutCols, 3},
    {0x10, kFieldLayoutCols, 2},
    {0x11, kStandaloneSigCols, 1},
    {0x12, kEventMapCols, 2},
    {0x13, kEventPtrCols, 1},
    {0x14, kEventCols, 3},
    {0x15, kPropertyMapCols, 2},
    {0x16, kPropertyPtrCols, 1},
    {0x17, kPropertyCols, 3},
    {0x18, kMethodSemanticsCols, 3},
    {0x19, kMethodImplCols, 3},
    {0x1A, kModuleRefCols, 1},
    {0x1B, kTypeSpecCols, 1},
    {0x1C, kImplMapCols, 4},
    {0x1D, kFieldRvaCols, 2},
    {0x1E, kEncLogCols, 2},
    {0x1F, kEncMapCols, 1},
    {0x20, kAssemblyCols, 9},
    {0x21, kAssemblyProcessorCols, 1},
    {0x22, kAssemblyOsCols, 3},
    {0x23, kAssemblyRefCols, 9},
    {0x24, kAssemblyRefProcessorCols, 1},
    {0x25, kAssemblyRefOsCols, 3},
    {0x26, kFileCols, 3},
    {0x27, kExportedTypeCols, 5},
    {0x28, kManifestResourceCols, 4},
    {0x29, kNestedClassCols, 2},
    {0x2A, kGenericParamCols, 4},
    {0x2B, kMethodSpecCols, 2},
    {0x2C, kGenericParamConstraintCols, 2}};

#undef DA_CI
#undef DA_SIMPLE
#undef DA_K
#undef DA_STR
#undef DA_GUID
#undef DA_BLOB

}  // namespace detail
}  // namespace dotnet_audit
